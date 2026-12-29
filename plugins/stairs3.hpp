// The container ship's stairs as on the tug, in the game (26 Dec 2026). The motion is stairs3_core.hpp (tested offline by
// stairs3_test.cpp); this finds the parts and moves them. Blueprint: door Stair3<Side> (mesh SM_BT_Stair3_*Top) with the
// fold-out Stair3<Side>Main, its children ...Ext and ...Rungs (plain meshes), and the game's ladder component Stair3<Side>Ladder
// on the hull. Without this plugin the stairs still fold, only short (both sliders in). [Boats] Stairs3=0 = off.
// Included by boats.cpp after quay_gear.hpp (its door control, its trace, alive()).
#pragma once
#include "stairs3_core.hpp"
struct S3Side { Ref door, main, ext, rungs, ladder; double sy = 1, traceAt = 0, e1 = -1, e2 = -1; Vec home{}; bool away = false, posed = false, told = false; stairs3::Run run; };
struct S3Ship { bool scanned = false, any = false; int idx = -1; double scanAt = 0, last = 0; std::vector<S3Side> s; };
static std::unordered_map<uintptr_t, S3Ship> s3Of;
static void s3Move(uintptr_t c, const Vec& p) {
    static uintptr_t f = findFn("K2_SetRelativeLocation", "SceneComponent");
    static const int pN = f ? off(f, "NewLocation") : -1, pT = f ? off(f, "bTeleport") : -1;
    if (pN < 0) return;
    alignas(16) unsigned char q[0x300] = {0}; memcpy(q + pN, &p, 24); if (pT >= 0) q[pT] = 1;
    api->process_event(c, f, q);
}
static void stairs3Gear(uintptr_t v) {
    static const bool on = iniNum(INI, L"Boats", L"Stairs3", 1) > 0;
    static uintptr_t cDoor = api->find_object("Class", "MTVehicleDoorComponent", "/Script/MotorTown"), cSM = api->find_object("Class", "StaticMeshComponent", "/Script/Engine"),
                     fF = findFn("GetForwardVector", "SceneComponent"), fR = findFn("GetRightVector", "SceneComponent"), fU = findFn("GetUpVector", "SceneComponent");
    static const int oMesh = cSM ? off(cSM, "StaticMesh") : -1, oState = cDoor ? off(cDoor, "Net_DoorState") : -1, oAng = cDoor ? off(cDoor, "Net_CurrentAngle") : -1;
    if (!on || !cDoor || !fF || !fR || !fU || oMesh < 0 || oState < 0 || oAng < 0 || oRelLoc < 0 || oRelRot < 0 || !fCompsByClass || !cSceneComp || !fCompLoc) return;
    S3Ship& S = s3Of[v];
    const int ix = get<int>(v + L().obj_index, -1);
    if (S.scanned && S.idx != ix) S = S3Ship{};         // the address now holds another vehicle
    if (S.scanned && !S.any) return;
    for (auto& q : S.s) if (!alive(q.door) || !alive(q.main)) S.scanned = false;
    if (!S.scanned) {
        if (S.scanAt && now_s - S.scanAt < 2) return;
        S = S3Ship{}; S.scanned = true; S.scanAt = now_s; S.idx = ix;
        CompsParm p = {cSceneComp, 0, 0, 0}; api->process_event(v, fCompsByClass, &p);
        std::unordered_map<std::string, uintptr_t> by;
        for (int i = 0; p.data && i < p.num && i < 1024; i++) if (uintptr_t c = get<uintptr_t>(p.data + 8ull * i)) by[objName(c)] = c;
        auto ref = [&](const std::string& n) { auto it = by.find(n); return it == by.end() ? Ref{} : Ref{get<int>(it->second + L().obj_index, -1), it->second}; };
        for (int k = 0; k < 2; k++) {
            const std::string n = k ? "Stair3Port" : "Stair3Stbd"; S3Side q; q.door = ref(n); q.main = ref(n + "Main"); q.ext = ref(n + "Ext"); q.rungs = ref(n + "Rungs"); q.ladder = ref(n + "Ladder"); q.sy = k ? -1 : 1;
            if (!q.door.o || !q.main.o || !api->is_a(classOf(q.door.o), cDoor)) continue;
            if (q.ladder.o) rd(q.ladder.o + oRelLoc, &q.home, 24);
            S.s.push_back(q);
        }
        S.any = !S.s.empty();
        if (S.any) MT_LOG("boat %s: stairs like the tug's, %d side(s), climbable ladder %s", objName(classOf(v)).c_str(), (int)S.s.size(), S.s[0].ladder.o ? "there" : "MISSING");
        if (!S.any) return;
    }
    double dt = S.last ? now_s - S.last : 0; S.last = now_s; if (dt < 0) dt = 0; if (dt > 0.1) dt = 0.1;
    bool auth = true; if (fHasAuth) { auth = false; api->process_event(v, fHasAuth, &auth); }
    const DoorControlFn ctl = auth ? doorControl() : nullptr;
    const bool canTrace = sea::base && alive(ctxVeh) && lifeTraceReady();
    for (auto& q : S.s) {
        const int st = get<unsigned char>(q.door.o + oState); const double a = get<float>(q.door.o + oAng);
        const bool still = st != stairs3::Opening && st != stairs3::Closing && !q.run.goal && !q.run.lifting && q.run.init;
        const std::vector<uintptr_t> self = {v};
        auto touches = [&](double dz) {                 // the underside, its foot dz cm higher, against anything above the sea
            if (!canTrace) return false;
            Vec o{}, F{}, R{}, U{}; api->process_event(q.main.o, fCompLoc, &o); api->process_event(q.main.o, fF, &F); api->process_event(q.main.o, fR, &R); api->process_event(q.main.o, fU, &U);
            for (int k = 0; k < 2; k++) {
                const double x = k ? stairs3::kFootX : -stairs3::kFootX, y1 = (stairs3::kFoot[0] + stairs3::kDir[1] * q.run.e1) * q.sy, z1 = stairs3::kFoot[1] + stairs3::kDir[2] * q.run.e1, y0 = stairs3::kTop[0] * q.sy, z0 = stairs3::kTop[1];
                Vec s = o + F * x + R * y0 + U * z0, t = o + F * x + R * y1 + U * z1; t.z += dz;
                const double sz = sea::surface(t.x, t.y, sea::base) + 30;
                if (s.z <= sz) continue;
                if (t.z < sz) { const double f = (s.z - sz) / (s.z - t.z); t = Vec{s.x + (t.x - s.x) * f, s.y + (t.y - s.y) * f, sz}; }
                if (lifeHit(s, t, &self)) return true;
            }
            return false;
        };
        stairs3::slide(q.run, st, a, dt, touches);
        const Vec d{0, stairs3::kDir[1] * q.sy, stairs3::kDir[2]};
        if (q.ext.o && alive(q.ext) && fabs(q.run.e1 - q.e1) > 0.3) { s3Move(q.ext.o, d * q.run.e1); q.e1 = q.run.e1; q.e2 = -1; }
        if (q.rungs.o && alive(q.rungs) && (q.e2 < 0 || fabs(q.run.e2 - q.e2) > 0.3)) { s3Move(q.rungs.o, d * (q.run.e1 + q.run.e2)); q.e2 = q.run.e2; }
        // the game's fold-out poses the long part whenever the door moves; before the first move it may still sit at the blueprint's 0
        if (!q.posed && st == stairs3::Closed) {
            q.posed = true; double rot[3]; rd(q.main.o + oRelRot, rot, 24); const double want = -q.sy * stairs3::foldAt(0);
            MT_LOG("stairs %s: long part rolled %.1f deg at rest (%.1f wanted)", q.sy > 0 ? "right" : "left", rot[2], want);
            if (fabs(rot[0]) < 1 && fabs(rot[1]) < 1 && fabs(rot[2]) < 1) setRelRot(q.main.o, 0, 0, want);
        }
        // the climbable ladder is there only while the stairs hang: out of reach the rest of the time
        const bool away = st != stairs3::Closed;
        if (q.ladder.o && alive(q.ladder) && away != q.away) { q.away = away; Vec h = q.home; if (away) h.z -= 100000; s3Move(q.ladder.o, h); }
        if (!ctl || !canTrace) continue;
        if (still && st == stairs3::Closed) { q.run.cmd = 0; continue; }
        if (still) { if (now_s - q.traceAt < 0.5 && now_s >= q.traceAt) continue; q.traceAt = now_s; }
        const int was = q.run.goal, want = stairs3::drive(q.run, st, a, touches);
        const bool moving = st == stairs3::Opening || st == stairs3::Closing;
        if (want ? st != (want > 0 ? stairs3::Opening : stairs3::Closing) : moving) ctl(q.door.o, (float)want);
        q.run.cmd = want;
        if (q.run.goal != was) MT_LOG("stairs %s: %s at %.1f deg (slope %.1f), extension %.0f cm", q.sy > 0 ? "right" : "left", q.run.goal > 0 ? "lowering" : q.run.goal < 0 ? "stowing" : q.run.rest ? "resting" : "stowed", a, a - stairs3::kStow, q.run.e1);
    }
}
