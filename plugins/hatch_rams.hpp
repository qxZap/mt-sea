// Hatch rams (20 Dec 2026, the trawler's fish-hold lid; user: the lid must open on hydraulic rams joined at both ends).
// A door (MTVehicleDoorComponent) turns as one part, so a ram on it would stay rigid. Pairs of plain mesh components found
// by name keep the ram joined instead:
//   <Door>_RamCyl<k>  the cylinder, parented to Mesh, origin = its foot pin, body along its own +X
//   <Door>_RamRod<k>  the rod, parented to the door <Door>, origin = its eye pin on the door, rod along its own +X
// Every frame both are aimed at each other from the door's current relative transform: the cylinder points at the rod's
// pin, the rod points back at the foot. Written only when an angle moved by 0.2 deg (see animateParts: welded parts hum).
// Included by boats.cpp after oRelLoc; needs setRelRot, rd, objName, alive, Ref, fCompsByClass, cSceneComp.
#pragma once
// r4 (21 Dec 2026, user: the trawler's reverse light worked without a light): plain spot lights named QX_ReverseSpot* are
// shown while the boat is in reverse with the engine running and hidden otherwise (the game's own ReverseLight child actors
// only light their lens). Hidden at build time (bVisible 0), so a boat without this plugin just has no reverse beam.
// r6: QX_NavLight* (sidelight lens meshes) are shown while the engine runs, hidden with it off.
// r7e: QX_CabinLens* (cargo-bay lamp lenses) are shown while the interior light is on (interiorOn, boats.cpp).
static int gearDir(uintptr_t v);
struct RamPair { Ref cyl, rod, door; double cp = 1e9, cy = 1e9, rp = 1e9, ry = 1e9; };
struct RamSet { bool scanned = false; std::vector<RamPair> rams; std::vector<Ref> revs, navs, lens, tails; int revWas = -1, navWas = -1, lensWas = -1, tailWas = -1; double checkAt = 0, navOffAt = -1; };
static std::unordered_map<uintptr_t, RamSet> ramsOf;

// 23 Dec 2026 (user: the red/green flicker, rear lights on whenever): the switches below used to be written only when the
// wanted state changed, so anything else that flipped a part stayed: the game's ToggleLightComponents (lightsWithEngine,
// on every ignition change) shows EVERY light component, the QX_ReverseSpot* beams included, which then burned in forward
// gear until the next shift. Now the wanted state is also re-checked twice a second (IsVisible) and only a part that
// differs is written, and applySwitches (boats.cpp) forgets the last state after any switch press.
static void ramShow(std::vector<Ref>& list, int on, int& was, bool check, bool kids = false) {
    if (on == was && !check) return;
    const bool force = on != was;
    was = on;
    for (auto& r : list) {
        if (!alive(r)) continue;
        if (!force && fIsVis) { bool vis = on != 1; api->process_event(r.o, fIsVis, &vis); if (vis == (on == 1)) continue; }
        struct { bool vis, kids; } q = {on == 1, kids};
        api->process_event(r.o, fSetVis, &q);
    }
}

static void ramAxes(const double r[3], double X[3], double Y[3], double Z[3]) {   // FRotationMatrix(P, Y, R) columns
    const double d = 3.14159265358979 / 180, sp = sin(r[0] * d), cp = cos(r[0] * d), sy = sin(r[1] * d), cy = cos(r[1] * d),
                 sr = sin(r[2] * d), cr = cos(r[2] * d);
    X[0] = cp * cy; X[1] = cp * sy; X[2] = sp;
    Y[0] = sr * sp * cy - cr * sy; Y[1] = sr * sp * sy + cr * cy; Y[2] = -sr * cp;
    Z[0] = -(cr * sp * cy + sr * sy); Z[1] = cy * sr - cr * sp * sy; Z[2] = cr * cp;
}
static void ramAim(const double d[3], double& pitch, double& yaw) {
    yaw = atan2(d[1], d[0]) * 180 / 3.14159265358979;
    pitch = atan2(d[2], sqrt(d[0] * d[0] + d[1] * d[1])) * 180 / 3.14159265358979;
}

static void hatchRams(uintptr_t v) {
    if (!fSetRelRot || oRelRot < 0 || oRelLoc < 0 || pRotIn < 0 || !fCompsByClass || !cSceneComp) return;
    RamSet& S = ramsOf[v];
    bool stale = !S.scanned;
    for (auto& p : S.rams) if (!alive(p.cyl) || !alive(p.rod) || !alive(p.door)) stale = true;
    for (auto& r : S.revs) if (!alive(r)) stale = true;
    for (auto& r : S.navs) if (!alive(r)) stale = true;
    for (auto& r : S.lens) if (!alive(r)) stale = true;
    for (auto& r : S.tails) if (!alive(r)) stale = true;
    if (stale) {
        S = RamSet{}; S.scanned = true;
        std::vector<std::pair<std::string, Ref>> comps;
        CompsParm p = {cSceneComp, 0, 0, 0};
        api->process_event(v, fCompsByClass, &p);
        for (int i = 0; p.data && i < p.num && i < 512; i++) {
            uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
            if (c) comps.push_back({objName(c), Ref{get<int>(c + L().obj_index, -1), c}});
        }
        auto find = [&](const std::string& n) -> Ref {
            for (auto& c : comps) if (c.first == n || c.first == n + "_GEN_VARIABLE") return c.second;
            return Ref{-1, 0};
        };
        for (auto& c : comps) if (c.first.rfind("QX_ReverseSpot", 0) == 0) S.revs.push_back(c.second);
        for (auto& c : comps) if (c.first.rfind("QX_NavLight", 0) == 0) S.navs.push_back(c.second);
        for (auto& c : comps) if (c.first.rfind("QX_CabinLens", 0) == 0) S.lens.push_back(c.second);
        for (auto& c : comps) if (c.first.rfind("TaliLight", 0) == 0 || c.first.rfind("TailLight", 0) == 0) S.tails.push_back(c.second);
        for (auto& c : comps) {
            size_t at = c.first.find("_RamCyl");
            if (at == std::string::npos) continue;
            std::string door = c.first.substr(0, at), tail = c.first.substr(at + 7);
            size_t g = tail.find("_GEN_VARIABLE"); if (g != std::string::npos) tail = tail.substr(0, g);
            RamPair r; r.cyl = c.second; r.rod = find(door + "_RamRod" + tail); r.door = find(door);
            if (r.rod.o && r.door.o) S.rams.push_back(r);
        }
        if (!S.rams.empty() || !S.revs.empty() || !S.navs.empty() || !S.lens.empty() || !S.tails.empty())
            MT_LOG("boat %s: %d hatch ram(s), %d reverse spot(s), %d nav light(s), %d lamp lens(es), %d tail light(s)%s", objName(classOf(v)).c_str(), (int)S.rams.size(),
                   (int)S.revs.size(), (int)S.navs.size(), (int)S.lens.size(), (int)S.tails.size(),
                   S.tails.empty() ? "" : classNum(classOf(v), L"TailLights", 0) > 0 ? " (the game's)" : " (hidden: a boat's stern shows only its reverse lights)");
    }
    for (auto& r : S.rams) {
        double drot[3], dloc[3], a[3], pl[3], X[3], Y[3], Z[3];
        rd(r.door.o + oRelRot, drot, 24); rd(r.door.o + oRelLoc, dloc, 24);
        rd(r.cyl.o + oRelLoc, a, 24); rd(r.rod.o + oRelLoc, pl, 24);
        ramAxes(drot, X, Y, Z);
        double P[3], d[3], back[3], dl[3];
        for (int i = 0; i < 3; i++) P[i] = dloc[i] + pl[0] * X[i] + pl[1] * Y[i] + pl[2] * Z[i];   // the rod's pin, hull frame
        for (int i = 0; i < 3; i++) { d[i] = P[i] - a[i]; back[i] = -d[i]; }
        dl[0] = back[0] * X[0] + back[1] * X[1] + back[2] * X[2];                                  // foot direction in the door frame
        dl[1] = back[0] * Y[0] + back[1] * Y[1] + back[2] * Y[2];
        dl[2] = back[0] * Z[0] + back[1] * Z[1] + back[2] * Z[2];
        double cp, cy, rp, ry;
        ramAim(d, cp, cy); ramAim(dl, rp, ry);
        if (fabs(cp - r.cp) > 0.2 || fabs(cy - r.cy) > 0.2) { setRelRot(r.cyl.o, cp, cy, 0); r.cp = cp; r.cy = cy; }
        if (fabs(rp - r.rp) > 0.2 || fabs(ry - r.ry) > 0.2) { setRelRot(r.rod.o, rp, ry, 0); r.rp = rp; r.ry = ry; }
    }
    const bool check = now_s - S.checkAt > 0.5 || now_s < S.checkAt;
    if (check) S.checkAt = now_s;
    if (!S.revs.empty() && fSetVis) ramShow(S.revs, engineRunning(v) && gearDir(v) < 0 ? 1 : 0, S.revWas, check);
    // 23 Dec 2026 (user: "some rear lights are just on whenever; I expect them on only when reversing"): the Kuda's tail
    // lamps (TaliLight_01/02, sic) that the tug, the big ships, tender, fishing boat, speedboat and sub kept glow with the
    // headlights, which come on with the engine; the newer boats dropped them at build time. Hidden here, with what hangs
    // off them; the game's ReverseLight_01/02 beside them still light in reverse. [Boats.<class>] TailLights=1: the game's.
    if (!S.tails.empty() && fSetVis && classNum(classOf(v), L"TailLights", 0) <= 0) ramShow(S.tails, 0, S.tailWas, check, true);
    // r6 (user: the red/green presence lights were missing): QX_NavLight* lenses steady while the engine runs; once lit they
    // stay lit through an ignition blip under 1 s (a stall the plugin restarts in the same frame: 21:03:55 log)
    if (!S.navs.empty() && fSetVis) {
        const bool run = engineRunning(v);
        if (run) S.navOffAt = -1;
        else if (S.navOffAt < 0) S.navOffAt = now_s;
        const bool hold = !run && S.navWas == 1 && now_s - S.navOffAt < 1.0 && now_s >= S.navOffAt;
        ramShow(S.navs, run || hold ? 1 : 0, S.navWas, check);
    }
    // r7e (user: the cargo-bay lamps glowed all the time): QX_CabinLens* lenses lit only while the interior light is on
    // 23 Dec 2026 (user: the lamps read black when off): the lens material has a LampOn scalar (grey glass at 0), so the
    // lens stays visible and only its glow switches; without that parameter/function the old hide/show is used.
    if (!S.lens.empty() && fSetVis) {
        int on = interiorOn(v) > 0 ? 1 : 0;
        if (on != S.lensWas) {
            S.lensWas = on;
            static uintptr_t fOnMats = api->find_object("Function", "SetScalarParameterValueOnMaterials", "MeshComponent");
            uint32_t lampOn = (uint32_t)api->name_index("LampOn");
            for (auto& r : S.lens) {
                if (fOnMats && lampOn) {
                    struct { bool vis, kids; } q = {true, false}; api->process_event(r.o, fSetVis, &q);
                    struct { uint32_t name, number; float v; } p{lampOn, 0, (float)on}; api->process_event(r.o, fOnMats, &p);
                } else { struct { bool vis, kids; } q = {on == 1, false}; api->process_event(r.o, fSetVis, &q); }
            }
        }
    }
}
