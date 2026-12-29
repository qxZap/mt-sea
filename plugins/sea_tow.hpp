// Towing one boat with another by winch rope (23 Nov 2026, user: towing the container ship / tankers with the tug is
// unreliable; the rope "behaves like rubber": it bends, stretches and bounces).
//
// Why: the game's rope is one spring for every winch in the world -- mh.ropeSpringK / mh.ropeSpringD, capped at
// mh.ropeSpringMaxKg -- tuned for cars. Its stiffness and damping are absolute, so on a 475 t tug + 5750 t ship (a
// reduced mass of ~440 t along the rope) it rings slowly and hardly damps: rubber. The cvars are global, so stiffening
// them for ships would make every car rope explode.
//
// What: when a winch on a boat is attached to ANOTHER boat, this adds a second rope along the same line, sized for the
// two hulls: a tension-only spring-damper whose natural period ([Tow] PeriodSeconds, 2.5) and damping ([Tow] Damping,
// 1.0 = critical) are set for the pair's reduced mass, so a ship follows like on a towline (14 cm of stretch at a
// steady 40 t pull) instead of a bungee. Rest length = the winch's own rope length (Net_Length), so winching in still
// pulls. The damper fades in over the first [Tow] SlackRampM (0.25 m) of stretch, so a slack rope going taut is
// caught without a hammer blow; [Tow] MaxTonnes (300) caps the line. While the line is taut the undriven hull's yaw is
// damped a little more ([Tow] YawDamp, 0.5/s) so a towed ship stops fishtailing.
// The tug's push is left as it is: it is its own bollard pull (0.125 g x 475 t = 59 t), which tows the empty container
// ship at ~8.5 km/h after about a minute (offline sim: scratch tow/sim.py) -- slow and steady, like a real tug.
//
// Scope: boats on both ends only (a truck winching a boat, or a boat winching a car, is left to the game). Each body
// gets its push only on the machine that simulates it, the same rule sail() follows, so in multiplayer each owner pushes
// its own hull and nobody pushes someone else's.
// shortcut: point velocities include rotation, but the attach point's component scale is ignored (1 on every hull now).
// shortcut: forces once a frame on the game thread like the rest of this plugin; move to a physics callback if it rings.
//
// Included from boats.cpp inside namespace boats, after sail(): it uses that file's helpers and function handles.
namespace tow {

static bool ready, failed, on = true;
static double kPeriod = 2.5, kDampR = 1.0, kMaxT = 300, kYaw = 0.5, kRampM = 0.25, kGiveUpM = 40;
static uintptr_t cWinch, fRightC, fUpC;
static int oAtt = -1, oAttActor = -1, oAttComp = -1, oAttLoc = -1, oAttSpace = -1, oLen = -1;
struct Scan { double at = -1; std::vector<Ref> winches; };
static std::unordered_map<uintptr_t, Scan> scans;          // boat -> its winch components, looked up every 2 s
struct Link { double logAt = -1; bool said = false, game = false; };   // game: the game's rope alone (Real Rope is in)
static std::unordered_map<uintptr_t, Link> links;          // winch -> a live boat-to-boat tow

static double cvarF(const wchar_t* key) {
    static uintptr_t cdo = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    static uintptr_t fn = api->find_object("Function", "GetConsoleVariableFloatValue", "KismetSystemLibrary");
    if (!cdo || !fn) return -1;
    int at = off(fn, "VariableName"), ret = off(fn, "ReturnValue");
    if (at < 0 || ret < 0) return -1;
    struct { const wchar_t* data; int num, max; } in = {key, (int)wcslen(key) + 1, (int)wcslen(key) + 1};
    unsigned char p[0x40] = {0};
    memcpy(p + at, &in, sizeof in);
    api->process_event(cdo, fn, p);
    float out = -1;
    memcpy(&out, p + ret, 4);
    return out;
}

static bool init() {
    if (ready) return true;
    if (failed) return false;
    on = iniInt(INI, L"Tow", L"Enabled", 1) != 0;
    kPeriod = iniNum(INI, L"Tow", L"PeriodSeconds", 2.5);
    kDampR = iniNum(INI, L"Tow", L"Damping", 1.0);
    kMaxT = iniNum(INI, L"Tow", L"MaxTonnes", 300);
    kYaw = iniNum(INI, L"Tow", L"YawDamp", 0.5);
    kRampM = iniNum(INI, L"Tow", L"SlackRampM", 0.25);
    kGiveUpM = iniNum(INI, L"Tow", L"GiveUpM", 40);
    cWinch = api->find_object("Class", "MTWinchComponent", "/Script/MotorTown");
    fRightC = api->find_object("Function", "GetRightVector", "SceneComponent");
    fUpC = api->find_object("Function", "GetUpVector", "SceneComponent");
    if (cWinch) {
        oAtt = off(cWinch, "Net_bAttached"); oAttActor = off(cWinch, "Net_AttachedActor"); oAttComp = off(cWinch, "Net_AttachedComponent");
        oAttLoc = off(cWinch, "Net_AttachedLocation"); oAttSpace = off(cWinch, "Net_AttachTransformSpace"); oLen = off(cWinch, "Net_Length");
    }
    if (!on || !cWinch || oAtt < 0 || oAttActor < 0 || oAttLoc < 0 || oAttSpace < 0 || oLen < 0 || !fCompsByClass || !fCompLoc || !fCompFwd
        || !fRightC || !fUpC || !fImpulse || kPeriod <= 0) {
        MT_LOG("tow: off (%s): winch class %d, fields %d/%d/%d/%d/%d", on ? "something not found" : "[Tow] Enabled=0", !!cWinch, oAtt, oAttActor,
               oAttLoc, oAttSpace, oLen);
        failed = true;
        return false;
    }
    MT_LOG("tow: on -- period %.1f s, damping %.2f, max %.0f t, yaw damp %.2f/s; the game's rope: K %g, D %g, max %g kg, winch speed %g",
           kPeriod, kDampR, kMaxT, kYaw, cvarF(L"mh.ropeSpringK"), cvarF(L"mh.ropeSpringD"), cvarF(L"mh.ropeSpringMaxKg"), cvarF(L"mh.winchSpeed"));
    ready = true;
    return true;
}

// The Real Rope plugin (real_rope.cpp, 29 Dec 2026) makes the game's own rope right for every pair of bodies: a second one on top would
// jerk at 300 t. Asked when a rope is hooked on, so it does not matter which plugin loads first.
static bool realRope() {
    wchar_t n[64]; swprintf_s(n, L"Local\\BT_RealRope_%lu", GetCurrentProcessId());
    const HANDLE e = OpenEventW(SYNCHRONIZE, FALSE, n);
    if (e) CloseHandle(e);
    return e != nullptr;
}

static bool liveObj(uintptr_t o) { return o && api->object(get<int>(o + L().obj_index, -1)) == o; }

// where the rope ends on the towed hull, in the world
static Vec attachPoint(uintptr_t w, uintptr_t b) {
    Vec l = get<Vec>(w + oAttLoc);
    uint8_t space = get<uint8_t>(w + oAttSpace);   // ERelativeTransformSpace: 0 world, 1 actor, 2 component, 3 parent bone
    if (space == 0) return l;
    uintptr_t c = oAttComp >= 0 ? get<uintptr_t>(w + oAttComp) : 0;
    if (space == 1 || !liveObj(c)) return vec(b, fLoc) + vec(b, fFwd) * l.x + vec(b, fRight) * l.y + vec(b, fUp) * l.z;
    return vec(c, fCompLoc) + vec(c, fCompFwd) * l.x + vec(c, fRightC) * l.y + vec(c, fUpC) * l.z;
}

static Vec pointVel(uintptr_t v, uintptr_t root, Vec p) {
    Vec vel = vec(v, fVel);
    if (!fAngVel) return vel;
    unsigned char q[0x40] = {0};
    api->process_event(root, fAngVel, q);
    Vec om; memcpy(&om, q + 8, 24);
    Vec com = vec(v, fLoc);
    if (fGetCom && pComRet >= 0) {
        unsigned char c[0x40] = {0};
        api->process_event(root, fGetCom, c);
        Vec cm{}; memcpy(&cm, c + pComRet, 24);
        if (cm.x || cm.y || cm.z) com = cm;
    }
    Vec d = p + com * -1;
    return vel + Vec{om.y * d.z - om.z * d.y, om.z * d.x - om.x * d.z, om.x * d.y - om.y * d.x};
}

static uintptr_t physRoot(uintptr_t v, float& mass) {
    uintptr_t root = 0;
    api->process_event(v, fRoot, &root);
    if (!root || !api->is_a(classOf(root), cPrim)) return 0;
    unsigned char sim[0x20] = {0};
    api->process_event(root, fIsSim, sim);
    if (!sim[oSimRet]) return 0;
    struct { float ret; } m = {0};
    api->process_event(root, fMass, &m);
    mass = m.ret;
    return mass > 0 ? root : 0;
}

static bool driven(uintptr_t v) { return oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl); }

static void yawDamp(uintptr_t root) {
    if (!fAngVel || !fAngImp || kYaw <= 0) return;
    unsigned char p[0x40] = {0};
    api->process_event(root, fAngVel, p);
    Vec om; memcpy(&om, p + 8, 24);
    unsigned char q[0x40] = {0};
    Vec dv{0, 0, -om.z * kYaw * dt};
    memcpy(q, &dv, 24);
    q[32] = 1;   // bVelChange, as sail() does
    if (!nanguard::okD("tow yaw damping", &dv.x, 3)) return;
    api->process_event(root, fAngImp, q);
}

// one rope: winch w on boat a, hooked to boat b
static void pull(uintptr_t w, uintptr_t a, uintptr_t b, Link& lk) {
    float ma = 0, mb = 0;
    uintptr_t ra = physRoot(a, ma), rb = physRoot(b, mb);
    if (!ra || !rb) return;                        // one of them is held by the game (a dealer display, a crane)
    const bool hereA = simulatesHere(a), hereB = simulatesHere(b);
    if (!hereA && !hereB) return;
    Vec pa = vec(w, fCompLoc), pb = attachPoint(w, b);
    double len = get<float>(w + oLen);
    Vec d = pb + pa * -1;
    double gap = sqrt(dot(d, d));
    if (gap < 1 || len <= 0) return;
    Vec n = d * (1 / gap);
    double s = gap - len;                          // cm of stretch, < 0 slack
    double rate = dot(pointVel(b, rb, pb) + pointVel(a, ra, pa) * -1, n);   // cm/s, > 0 stretching
    const double mu = (double)ma * mb / ((double)ma + mb), om = 2 * 3.14159265358979 / kPeriod;
    double F = 0;
    if (!lk.said) lk.game = realRope();
    bool gaveUp = s > kGiveUpM * 100;              // a jump (teleport, respawn, a desynced hull): not ours to yank
    if (s > 0 && !gaveUp && !lk.game) {
        double ramp = kRampM > 0 ? s / (kRampM * 100) : 1;
        F = mu * om * om * s + 2 * kDampR * om * mu * (ramp < 1 ? ramp : 1) * rate;
        F = F < 0 ? 0 : F > kMaxT * 1000 * 980 ? kMaxT * 1000 * 980 : F;
    }
    if (F > 0) {
        if (hereA) impulse(ra, n * F, pa);
        if (hereB) impulse(rb, n * -F, pb);
    }
    if (s > -200 && !gaveUp) {                     // taut or nearly: the towed hull (nobody at its helm) is steadied
        if (hereB && !driven(b)) yawDamp(rb);
        if (hereA && !driven(a)) yawDamp(ra);
    }
    if (!lk.said) {
        lk.said = true;
        uintptr_t c = oAttComp >= 0 ? get<uintptr_t>(w + oAttComp) : 0;
        MT_LOG("tow: %s's %s hooked to %s (%s, space %d): rope %.1f m, gap %.1f m, %.0f t + %.0f t (reduced %.0f t), stiffness %.0f t/m%s",
               objName(classOf(a)).c_str(), objName(w).c_str(), objName(classOf(b)).c_str(), liveObj(c) ? objName(c).c_str() : "-",
               (int)get<uint8_t>(w + oAttSpace), len / 100, gap / 100, ma / 1000, mb / 1000, mu / 1000, mu * om * om * 100 / 980 / 1000, lk.game ? " -- Real Rope pulls, only the yaw is steadied here" : "");
    }
    if (lk.game) return;                           // it logs its own pull
    if (now_s - lk.logAt >= 1 || now_s < lk.logAt) {
        lk.logAt = now_s;
        Vec va = vec(a, fVel), vb = vec(b, fVel);
        MT_LOG("tow: rope %.1f m, gap %.1f m, stretch %+.2f m, %+.2f m/s, tension %.1f t%s; %s %.1f km/h, %s %.1f km/h%s%s",
               len / 100, gap / 100, s / 100, rate / 100, F / 980 / 1000, F >= kMaxT * 1000 * 980 ? " (at the cap)" : "",
               objName(classOf(a)).c_str(), sqrt(dot(va, va)) * 0.036, objName(classOf(b)).c_str(), sqrt(dot(vb, vb)) * 0.036,
               hereA && hereB ? "" : hereA ? " [only the winch end is ours]" : " [only the hooked end is ours]",
               gaveUp ? " -- over GiveUpM, left to the game" : "");
    }
}

// Every frame after the boats have sailed.
static void frame() {
    if (dt <= 0 || !init()) return;
    std::vector<uintptr_t> boatsNow;
    for (auto& r : listed) if (alive(r)) boatsNow.push_back(r.o);
    for (auto& m : marked) if (alive({m.second, m.first})) boatsNow.push_back(m.first);
    auto isBoat = [&](uintptr_t o) { return std::find(boatsNow.begin(), boatsNow.end(), o) != boatsNow.end(); };
    std::set<uintptr_t> seen;
    for (uintptr_t a : boatsNow) {
        Scan& sc = scans[a];
        if (sc.at < 0 || now_s - sc.at > 2 || now_s < sc.at) {
            sc.at = now_s;
            sc.winches.clear();
            struct { uintptr_t cls; uintptr_t data; int num, max; } p = {cWinch, 0, 0, 0};
            api->process_event(a, fCompsByClass, &p);
            for (int i = 0; p.data && i < p.num && i < 16; i++)
                if (uintptr_t c = get<uintptr_t>(p.data + 8ull * i)) sc.winches.push_back(refOf(c));
        }
        for (auto& wr : sc.winches) {
            if (!alive(wr) || !get<uint8_t>(wr.o + oAtt)) continue;
            uintptr_t b = get<uintptr_t>(wr.o + oAttActor);
            if (!b || b == a || !isBoat(b)) continue;   // a car, a cargo, a buoy: the game's rope alone
            seen.insert(wr.o);
            pull(wr.o, a, b, links[wr.o]);
        }
    }
    for (auto it = links.begin(); it != links.end();) {
        if (seen.count(it->first)) { ++it; continue; }
        MT_LOG("tow: rope released");
        it = links.erase(it);
    }
    for (auto it = scans.begin(); it != scans.end();) it = isBoat(it->first) ? std::next(it) : scans.erase(it);
}

}  // namespace tow
