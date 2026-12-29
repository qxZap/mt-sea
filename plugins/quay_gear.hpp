// The big ships' folding stairs and the container ship's side ramp rest on what they touch (26 Dec 2026, the user: "why the
// stairs on multiple ships don't have collision against other meshes"). They are the game's own vehicle doors with a
// fold-out (meshes SM_BT_Gear_Stair* / SM_BT_Gear_Ramp, dc_work/boats_1226/large/gear.py). They IGNORE WorldStatic: a part that
// blocked it would make the game refuse the summon beside a quay, or shove the ship. So the authority looks along the
// lower part with two line traces instead and works the door through the game's own control function (replicated):
//   lowering and about to touch  -> stop there (resting)
//   down, but 20 cm or more INSIDE something (summoned at a quay, or the ship sank with cargo) -> up until clear, or right up
//   resting, but the thing under it is now more than 40 cm lower -> down until it touches again
// Under the sea's surface nothing counts. [Boats] GearTouch=0 = off. Included by boats.cpp after lifeHit.
#pragma once
struct QuayDoor { Ref door, lower; bool ramp = false, rest = false, lifting = false; double sy = 1, at = 0; };
struct QuaySet { bool scanned = false; double scanAt = 0; int idx = -1; std::vector<QuayDoor> d; };
static std::unordered_map<uintptr_t, QuaySet> quayOf;
typedef void (*DoorControlFn)(uintptr_t door, float control);   // > 0 opens, < 0 closes, 0 stops; the authority only
static DoorControlFn doorControl() {
    static uintptr_t fn = findCode("the vehicle door control", {0x6214250},
        {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xD9, 0x0F, 0x29, 0x74, 0x24, 0x20, 0x48, 0x8B, 0x89, 0xE0, 0x00, 0x00, 0x00, 0x0F, 0x28, 0xF1,
         0xE8, -1, -1, -1, -1, 0x84, 0xC0, 0x0F, 0x84, -1, -1, -1, -1, 0x80, 0xBB, -1, -1, 0x00, 0x00, 0x00, 0x0F, 0x85});
    return (DoorControlFn)fn;
}
static void quayGear(uintptr_t v) {
    static const bool on = iniNum(INI, L"Boats", L"GearTouch", 1) > 0;
    static uintptr_t cDoor = api->find_object("Class", "MTVehicleDoorComponent", "/Script/MotorTown"), cSM = api->find_object("Class", "StaticMeshComponent", "/Script/Engine"),
                     fF = findFn("GetForwardVector", "SceneComponent"), fR = findFn("GetRightVector", "SceneComponent"), fU = findFn("GetUpVector", "SceneComponent");
    static const int oMesh = cSM ? off(cSM, "StaticMesh") : -1, oState = cDoor ? off(cDoor, "Net_DoorState") : -1, oAng = cDoor ? off(cDoor, "Net_CurrentAngle") : -1;
    if (!on || !cDoor || !fF || !fR || !fU || oMesh < 0 || oState < 0 || oAng < 0 || !fCompsByClass || !cSceneComp || !fCompLoc || !sea::base) return;
    QuaySet& S = quayOf[v];
    const int ix = get<int>(v + L().obj_index, -1);
    if (S.scanned && S.idx != ix) S = QuaySet{};        // the address now holds another vehicle
    for (auto& q : S.d) if (!alive(q.door) || !alive(q.lower)) S.scanned = false;
    if (!S.scanned) {
        if (S.scanAt && now_s - S.scanAt < 2) return;
        S = QuaySet{}; S.scanned = true; S.scanAt = now_s; S.idx = ix;
        CompsParm p = {cSceneComp, 0, 0, 0}; api->process_event(v, fCompsByClass, &p);
        std::vector<std::pair<std::string, uintptr_t>> comps;
        for (int i = 0; p.data && i < p.num && i < 1024; i++) if (uintptr_t c = get<uintptr_t>(p.data + 8ull * i)) comps.push_back({objName(c), c});
        for (auto& c : comps) {
            if (!api->is_a(classOf(c.second), cDoor)) continue;
            const uintptr_t m = get<uintptr_t>(c.second + oMesh); const std::string mn = m ? objName(m) : "";
            if (mn.rfind("SM_BT_Gear_", 0) != 0) continue;
            for (auto& l : comps) if (l.first == c.first + "Lower") {
                QuayDoor q; q.door = Ref{get<int>(c.second + L().obj_index, -1), c.second}; q.lower = Ref{get<int>(l.second + L().obj_index, -1), l.second};
                q.ramp = mn.find("Ramp") != std::string::npos; q.sy = mn.find("Port") != std::string::npos ? -1 : 1; S.d.push_back(q);
            }
        }
        if (!S.d.empty()) MT_LOG("boat %s: %d quay door(s) followed (stairs, ramp)", objName(classOf(v)).c_str(), (int)S.d.size());
    }
    if (S.d.empty()) return;
    if (fHasAuth) { bool auth = false; api->process_event(v, fHasAuth, &auth); if (!auth) return; }
    const DoorControlFn ctl = doorControl();
    if (!ctl || !alive(ctxVeh) || !lifeTraceReady()) return;
    const std::vector<uintptr_t> self = {v};
    for (auto& q : S.d) {
        const int st = get<unsigned char>(q.door.o + oState); const double a = get<float>(q.door.o + oAng);     // 0 closed, 1 opening, 2 opened, 3 closing, 4 stopped
        const float down = q.ramp ? 1.f : -1.f; const bool lowering = st == (q.ramp ? 1 : 3), raising = st == (q.ramp ? 3 : 1), moving = st == 1 || st == 3;
        const bool flat = q.ramp ? a > 135 : a < 50;     // the two halves are in line: only then is there a tip to rest (gear.py's fold ranges)
        if (!flat) { q.rest = q.lifting = false; continue; }     // past that a lift goes on until it is folded
        if (raising && !q.lifting) { q.rest = false; continue; }     // somebody raises it
        if (!moving) { if (now_s - q.at < 0.5 && now_s >= q.at) continue; q.at = now_s; }
        Vec o{}, F{}, R{}, U{}; api->process_event(q.lower.o, fCompLoc, &o); api->process_event(q.lower.o, fF, &F); api->process_event(q.lower.o, fR, &R); api->process_event(q.lower.o, fU, &U);
        // does the underside, its tip `dz` cm higher, run into anything above the sea?
        auto touches = [&](double dz) {
            for (int k = 0; k < 2; k++) {
                const double x = q.ramp ? (k ? 200 : -200) : (k ? 121 : 11), y = q.ramp ? 897 : 1137.6 * q.sy, z = q.ramp ? 14 : -949.3;
                Vec s{o.x + F.x * x, o.y + F.y * x, o.z + F.z * x}, t{s.x + R.x * y + U.x * z, s.y + R.y * y + U.y * z, s.z + R.z * y + U.z * z + dz};
                const double sz = sea::surface(t.x, t.y, sea::base) + 30;
                if (s.z <= sz) continue;
                if (t.z < sz) { const double f = (s.z - sz) / (s.z - t.z); t = Vec{s.x + (t.x - s.x) * f, s.y + (t.y - s.y) * f, sz}; }
                if (lifeHit(s, t, &self)) return true;
            }
            return false;
        };
        if (lowering) { if (touches(-6)) { ctl(q.door.o, 0); q.rest = true; MT_LOG("quay door %s: rests at %.1f deg", objName(q.door.o).c_str(), a); } }
        else if (q.lifting) { if (!touches(5)) { ctl(q.door.o, 0); q.lifting = false; q.rest = true; MT_LOG("quay door %s: lifted clear, %.1f deg", objName(q.door.o).c_str(), a); } }
        else if (touches(20)) { q.lifting = true; ctl(q.door.o, -down); }
        else if (q.rest && !touches(-40)) ctl(q.door.o, down);
    }
}
