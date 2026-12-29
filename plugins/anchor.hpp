// ---- the ship's anchor (23 Dec 2026; plan and asset list: dc_work/anchor/ANCHOR_PLAN.md) ----
// The user: "attachment, anchor, put it in, big ass rope, let's get it done". Worked the way the net crane now is (fishing.hpp,
// Slide's mechanism): the authority adds one invisible, replicated MTVehicleDoorComponent to the boat (socket name BTANC_A,
// on its root at the helm), and the plugin's on-screen deck controls (deck_ui.hpp) list "Anchor: drop" (+1) and "Anchor:
// raise" (-1) for it. The lever's replicated Net_DoorProgress is the anchor's state on every machine.
//   sizes    23 Dec c: three attachments, BP_BT_AnchorS / M / L (small boats / workboats and yachts / ships), each its own
//            windlass and anchor (SM_BT_Anchor<S|M|L>, /Game/DC/BoaterTown/DeckGear) and rope width (x0.5 / x1 / x1.6).
//   mass     23 Dec c (user: "a 200 kg anchor on a 100 kg boat drags it down and sinks it"): the anchor weighs MassS/M/L
//            (25 / 300 / 4000 kg). While it hangs off the bottom (no bed in reach, or winding in after breaking out) its
//            weight in water (x0.87, steel) pulls the hawse down; the boat's own buoyancy decides whether it copes or the
//            bow goes under. On the bottom it holds at most HoldS/M/L x its own weight (30 for the small Danforth-type,
//            10 for the stockless ones) and never more than MaxPullG of the boat's weight; a harder pull DRAGS it toward
//            the boat at DragSpeed (logged), so a small anchor cannot hold a ship.
//   drop     the bottom is traced straight down from the hawse (the anchor attachment's "Hawse" socket, else the attachment
//            actor, else the hull's bow top); the anchor falls at DropSpeed; on the bottom the rope out is the depth plus
//            slack (max(SlackMin, Scope x depth)). No bottom within MaxRope: it hangs on its full rope and holds nothing.
//   hold     a tension-only spring from the hawse to the anchor point (period PeriodS of the boat's whole mass, damping Damp,
//            at most MaxPullG of its weight), applied AT the hawse: the boat swings round the anchor with the wave drift and
//            lies bow to it. Applied in boats.cpp sail(), right after the drag, on the machine that simulates the boat.
//   raise    the windlass winds in at HaulSpeed; the boat is pulled up to its anchor until the rope is near vertical, the
//            anchor breaks out and comes up to the hawse.
//   look     a thick CableComponent (RopeWidth cm, the vanilla rope material) from the hawse to the anchor, local on every
//            machine, its length the rope out (slack sags); the anchor mesh (AnchorMesh) at the end once it is built.
// r2 (24 Dec 2026, the user's design; dc_work/anchor/ANCHOR_PLAN.md "r2"):
//   chain    drawn section by section (one CableComponent, 12 / 20 / 28 segments by size) and ONLY while a player is within
//            DrawRange of the hawse or the anchor; otherwise nothing is drawn and the anchor is only simulated. Chain weight
//            ChainS/M/L kg per metre out: the hanging part loads the bow, the part lying on the bed adds to the hold.
//   dig in   on the bed the anchor lies along the rope, crown down, sunk DigS/M/L x "set" into the floor (its mesh never
//            collides). It lands unset (25 % of its hold); a pull drags it SetS/M/L metres and it is fully set. Pulled harder
//            than its hold, it drags (DRAGGING).
//   raise    the windlass pulls at most WinchS/M/L kN and slows with the load: far off, hauling drags the boat toward the
//            anchor slowly; the anchor breaks out only once the hawse is nearly over it (BreakR, BreakFrac x depth), then
//            comes up, slower under its own and the chain's weight.
//   weight   every fitted attachment weighs its [AttachMass] kg (longest class-name key wins), applied as its weight AT the
//            attachment on the simulating machine, so the hull's own lift answers it: sinkage and trim, a heavy anchor on a
//            tender puts its bow down. The stowed anchor weighs on the hawse, in the water only its wet weight and the hanging
//            chain. Not fed into the body mass on purpose: boats.cpp lifts from the hull's own weight (ownWeight = the
//            lightest mass seen), so a heavier body would raise its own lift and cancel the sinkage.
// r3 (26 Dec 2026, the user on the Big Trawler: "too small for the ship", "still creeps away slowly", "raising: nothing happens for
// a long time, then the rope teleports"). Motion, hold and size are anchor_math.hpp now (dc_work/anchor/anchor_test.cpp runs it):
//   size     by the boat it is fitted to (fitAnchor), anchor, chain and windlass; FitToBoat=0 = the meshes' own sizes
//   hold     in g of the boat's weight (HoldG x 0.8 / 1 / 1.25), from the first metre, not only once the slack is gone; the
//            anchor moves only by what a pull stretches past that, so swell and drift never walk it, strong engine does
//   raise    the windlass always wins chain (RaiseSpeed on the bed, LiftSpeed hanging), the anchor hangs from the hawse on
//            the way up and swings in, instead of being left behind in the world
// Settings: boats.ini [Anchor] Enabled (1), Class (BP_BT_Anchor), AnyBoatTest (0: 1 gives every boat the levers), Scope, SlackMin,
// MaxRope, SoftPeriodS, SoftDamp, ChainPeriodS, HoldG, HaulG, MaxPullG, DropSpeed, RaiseSpeed, LiftSpeed, FitToBoat, LeastS/M/L (kg),
// HoldS/M/L, ChainS/M/L, DigS/M/L, SetS/M/L, RopeWidth (the medium anchor's), DrawRange. PeriodS, Damp, HaulSpeed, BreakR,
// BreakFrac, DragSpeed, HoldMinG, WinchS/M/L and MassS/M/L of older ini files are no longer read. Lever helpers and the deck
// controls list are fishing.hpp's (same build).
// shortcut: each machine traces its own bottom point when it sees the lever flip (they agree to the trace's ~40 cm); the
// lever is a runtime component, so a boat the game respawns (cold state) comes back with its anchor up.

namespace deckui { static void tick(); }   // deck_ui.hpp, included at the end of this file
// 25 Dec 2026: storage boxes weigh themselves and what is in them (Attachment Tweaks' header; its std headers and
// mt_plugin.hpp are already in boats.cpp, so including it here, inside namespace boats, adds only namespace attbox)
#include "attachment_box.hpp"

namespace anchor {

#include "anchor_math.hpp"
static bool kRead = false, kOn = true, kAnyBoat = false, kFitBoat = true;
static std::wstring kClass = L"BP_BT_Anchor";
static Hold kH;
static double kScope = 0.5, kSlackMin = 1500, kWidth = 9, kDrawM = 300,
              kMass[3] = {25, 150, 900},         // kg at least, whatever the boat
              kHold[3] = {30, 10, 10},           // x its weight: what lets a big anchor hold a small boat harder than HoldG
              kChain[3] = {1.5, 8, 60},          // kg per metre out (S mostly rope), at the mesh's own size
              kDig[3] = {20, 45, 90},            // cm a fully set anchor sinks into the floor
              kSetM[3] = {1, 2, 4},              // m of drag to set it
              kLen[3] = {60, 120, 220};          // cm, ring to crown (deck_models.py ANCHOR_K)
static const double kSizeF[3] = {0.8, 1, 1.25}, kMeshKg[3] = {25, 300, 4000};
static const int kChainN = 10;  // crane7: the chain's drawn pieces (deck -> rail, 8 along the hanging curve, 1 along the bed)
static const int kBezN = 8;
// [AttachMass] class-name key -> kg once fitted (the item carried is light: fish_items.py). Longest key contained in the
// attachment's class name wins; Default for any other attachment (0: vanilla lights and bars weigh nothing extra).
static std::vector<std::pair<std::string, double>> kGearKg = {
    {"BP_BT_AnchorS", 15}, {"BP_BT_AnchorM", 180}, {"BP_BT_AnchorL", 2500},   // the windlass + chain locker; the anchor is MassS/M/L
    {"BP_BT_NetCraneBig", 2500}, {"BP_BT_NetCrane", 600}, {"BP_BT_RollNet", 250},
    {"BP_BT_DiveCompressor", 120}, {"BP_BT_DeckControl", 25}, {"BP_BT_Radar", 3.5}, {"BP_BT_WeatherRadar", 14}};
static double kGearDefault = 0;
static int sizeIdx(char z) { return z == 'S' ? 0 : z == 'L' ? 2 : 1; }
static const char* kPhase[] = {"up", "dropping", "holding", "winding in", "hanging (no bottom in reach)"};
struct A : Motion {
    Ref veh{}, att{}; uintptr_t sockComp = 0, lever = 0; char size = 'M';   // S / M / L: the attachment's class suffix
    bool seen = false;
    Gear1 g{25, 1.5, 1, 60, 20, 100};
    double raiseAt = 0, m = 0, tension = 0, saidAt = -1e9, drift = 0, grip = 0, dragAt = -1e9;   // m: the boat's body mass (every machine reads it)
    double yaw = 1e9, drawnScale = -1;  // the drawn anchor's heading, eased; the scale its mesh actor has
    Ref mesh{}, chain{}; uintptr_t seg[kChainN] = {}; bool segOn[kChainN] = {};
};
static std::vector<A> as;
struct Gear { uintptr_t veh = 0; std::vector<std::pair<Ref, double>> parts; double kg = 0; };   // fitted attachments and their kg
static std::vector<Gear> gear;
static double lastScan = -1e9;

static void readIni() {
    if (kRead) return;
    kRead = true;
    const wchar_t* S = L"Anchor";
    kOn = iniNum(INI, S, L"Enabled", 1) != 0;
    kAnyBoat = iniNum(INI, S, L"AnyBoatTest", 0) != 0;
    if (auto w = iniGet(INI, S, L"Class"); !w.empty()) kClass = w;
    kScope = (std::max)(0.0, iniNum(INI, S, L"Scope", kScope));
    kSlackMin = (std::max)(0.0, iniNum(INI, S, L"SlackMin", kSlackMin));
    auto num = [&](const wchar_t* k, double& v, double lo) { v = (std::max)(lo, iniNum(INI, S, k, v)); };
    num(L"MaxRope", kH.maxRope, 500); num(L"SoftPeriodS", kH.softPeriod, 2); num(L"SoftDamp", kH.softDamp, 0); num(L"ChainPeriodS", kH.chainPeriod, 10);
    num(L"HoldG", kH.holdG, 0); num(L"HaulG", kH.haulG, 0.001); num(L"MaxPullG", kH.maxG, 0.01);
    num(L"DropSpeed", kH.dropV, 10); num(L"RaiseSpeed", kH.raiseV, 5); num(L"LiftSpeed", kH.liftV, 5);
    kFitBoat = iniNum(INI, S, L"FitToBoat", 1) != 0;
    kWidth = (std::max)(1.0, iniNum(INI, S, L"RopeWidth", kWidth));
    kDrawM = (std::max)(20.0, iniNum(INI, S, L"DrawRange", kDrawM));
    const wchar_t* sz[3] = {L"S", L"M", L"L"};
    auto per = [&](const wchar_t* k, double* v, double lo) {
        for (int i = 0; i < 3; i++) v[i] = (std::max)(lo, iniNum(INI, S, (std::wstring(k) + sz[i]).c_str(), v[i]));
    };
    per(L"Least", kMass, 1); per(L"Hold", kHold, 0.5); per(L"Chain", kChain, 0); per(L"Dig", kDig, 0); per(L"Set", kSetM, 0.1);
    for (auto& [k, kg] : kGearKg) kg = (std::max)(0.0, iniNum(INI, L"AttachMass", std::wstring(k.begin(), k.end()).c_str(), kg));
    kGearDefault = (std::max)(0.0, iniNum(INI, L"AttachMass", L"Default", kGearDefault));
    MT_LOG("anchor: %s -- attachment %ls%s, chain depth + max(%.0f m, %.0f%% of it), at most %.0f m, holds %.3f g (x0.8 / 1 / 1.25), spring %.0f s, "
           "sized by the boat: %s, winds in %.1f / %.1f m/s, drawn within %.0f m",
           kOn ? "on" : "OFF ([Anchor] Enabled=0)", kClass.c_str(), kAnyBoat ? " (AnyBoatTest=1: every boat has the levers)" : "",
           kSlackMin / 100, kScope * 100, kH.maxRope / 100, kH.holdG, kH.softPeriod, kFitBoat ? "yes" : "no", kH.raiseV / 100, kH.liftV / 100, kDrawM);
}
static A* find(uintptr_t v) { for (A& a : as) if (a.veh.o == v) return &a; return nullptr; }
static Gear* findGear(uintptr_t v) { for (Gear& g : gear) if (g.veh == v) return &g; return nullptr; }
static double gearKg(const std::string& cls) {
    size_t best = 0; double kg = kGearDefault;
    for (const auto& [k, w] : kGearKg) if (k.size() > best && cls.find(k) != std::string::npos) { best = k.size(); kg = w; }
    return kg;
}

// the point the rope leaves the boat from
static Vec hawseDeck(const A& a, Vec loc, Vec f, Vec r, Vec u) {
    static uintptr_t fSock = findFn("GetSocketLocation", "SceneComponent");
    if (alive(a.att)) {
        if (a.sockComp && fSock) {
            alignas(16) unsigned char q[0x40] = {0};
            const uint64_t nm = fishing::nameOf("Hawse"); memcpy(q + off(fSock, "InSocketName"), &nm, 8);
            api->process_event(a.sockComp, fSock, q);
            Vec w; memcpy(&w, q + off(fSock, "ReturnValue"), 24);
            if (w.x || w.y || w.z) return w;
        }
        return vec(a.att.o, fLoc);
    }
    const Tune T = tuneFor(classOf(a.veh.o));
    if (!T.hull) return loc;
    return loc + f * T.hi.x + r * (0.5 * (T.lo.y + T.hi.y)) + u * T.hi.z;   // the bow, deck height, centreline
}
// crane7b (user: "dropping it shows no anchor and no rope going down"): the windlass's Hawse socket is its pipe's mouth ON
// THE DECK, so the anchor fell straight down through the hull and hung inside it, under water -- never seen. The chain now
// leaves the boat over the nearest side (or the bow) of the hull box, clear of the anchor's own thickness, at the same height: the anchor hangs
// and drops in open water, and the chain runs deck -> rail -> down (draw).
static Vec hawse(const A& a, Vec loc, Vec f, Vec r, Vec u) {
    const Vec w = hawseDeck(a, loc, f, r, u);
    const Tune T = tuneFor(classOf(a.veh.o));
    if (!T.hull || !alive(a.att)) return w;                 // no attachment: hawseDeck is already the bow
    const Vec d = w + loc * -1;
    Vec l{dot(d, f), dot(d, r), dot(d, u)};
    const double dp = T.hi.y - l.y, dn = l.y - T.lo.y, db = T.hi.x - l.x;
    const double out = 10 + 0.32 * a.g.len;
    if (db <= dp && db <= dn) l.x = T.hi.x + out; else if (dp <= dn) l.y = T.hi.y + out; else l.y = T.lo.y - out;
    return loc + f * l.x + r * l.y + u * l.z;
}
static Vec hawseNow(const A& a) { const uintptr_t v = a.veh.o; return hawse(a, vec(v, fLoc), vec(v, fFwd), vec(v, fRight), vec(v, fUp)); }
static Vec hawseDeckNow(const A& a) { const uintptr_t v = a.veh.o; return hawseDeck(a, vec(v, fLoc), vec(v, fFwd), vec(v, fRight), vec(v, fUp)); }

// the bottom under a point: halving a hit-only trace, the boat and its attachment ignored
static bool bottom(const A& a, const Vec& at, double& z) {
    if (!lifeTraceReady()) return false;
    std::vector<uintptr_t> ign = {a.veh.o};
    if (alive(a.att)) ign.push_back(a.att.o);
    const Vec from{at.x, at.y, (std::min)(at.z, (sea::base ? sea::base : at.z) - 200)};
    if (!lifeHit(from, from + Vec{0, 0, -kH.maxRope}, &ign)) return false;
    double lo = 0, hi = kH.maxRope;
    while (hi - lo > 40) { const double mid = (lo + hi) / 2; if (lifeHit(from, from + Vec{0, 0, -mid}, &ign)) hi = mid; else lo = mid; }
    z = from.z - hi;
    return true;
}

// ---- the lever and its two controls in the deck controls list (fishing.hpp addLever / panelSet) ----
static void panelControls(uintptr_t veh, uintptr_t lever, bool auth) {
    std::vector<fishing::PanelCtl> v;
    if (lever) v = {{"Anchor: drop", lever, 1.f}, {"Anchor: raise", lever, -1.f}};
    fishing::panelSet(veh, "anchor", v, auth);
}
static Vec hawseNow(const A& a);
static void gatherLever(A& a, bool want, bool auth) {
    using namespace fishing;
    const uintptr_t v = a.veh.o;
    a.lever = 0;
    uintptr_t stray = 0;
    CompsParm q = {cDoor, 0, 0, 0};
    api->process_event(v, fCompsByClass, &q);
    for (int i = 0; q.data && i < q.num && i < 256; i++) {
        const uintptr_t d = get<uintptr_t>(q.data + 8ull * i);
        if (!d || sockOf(d) != "BTANC_A") continue;
        if (want && !a.lever) { a.lever = d; dressLever(d); } else stray = d;
    }
    if (auth && stray) {   // the anchor was taken off the boat (or a second lever): out of the list, then gone
        panelControls(v, a.lever, auth);
        killComp(stray);
        MT_LOG("anchor: lever of %s removed (no anchor fitted)", objName(classOf(v)).c_str());
    }
    if (auth && want && !a.lever) {
        a.lever = addLever(v, hawseNow(a), "BTANC_A");
        if (!a.lever) { MT_LOG("anchor: could not add the anchor lever to %s", objName(classOf(v)).c_str()); return; }
        MT_LOG("anchor: lever BTANC_A added to %s", objName(classOf(v)).c_str());
    }
    panelControls(v, a.lever, auth);
}

// ---- the rope and the anchor, drawn on every machine ----
static void unrig(A& a) {
    fishing::drop(a.mesh); a.drawnScale = -1; fishing::drop(a.chain); memset(a.seg, 0, sizeof a.seg); memset(a.segOn, 0, sizeof a.segOn);
}
// the anchor mesh at its ring: hanging straight down (pitch 0), or on the bed lying along the rope, crown away from the boat
// and a little down (pitch 78: its -Z shank turns to the yaw's +X), so one fluke digs into the floor
static void anchorXf(uintptr_t act, const Vec& at, double pitch, double yaw) {
    static uintptr_t fLR = findFn("K2_SetActorLocationAndRotation", "Actor");
    if (!act || !fLR) return;
    alignas(16) unsigned char q[0x200] = {0};
    const double rot[3] = {pitch, yaw, 0};
    memcpy(q + off(fLR, "NewLocation"), &at, 24); memcpy(q + off(fLR, "NewRotation"), rot, 24);
    if (off(fLR, "bTeleport") >= 0) q[off(fLR, "bTeleport")] = 1;
    api->process_event(act, fLR, q);
}
// crane7 (user, 25 Dec: "no anchor visible, the rope in between is floppy badly and no tension"): the chain is no longer a
// CableComponent (its verlet lag and its length = the whole rope made it a loose loop whatever the pull). It is drawn every
// frame as pieces of the wire mesh on ONE free actor (fishing's way for the crane ropes): straight when taut; with slack, the
// part lying on the bed runs from the anchor toward the boat and the rest hangs from the hawse in a curve that meets the bed
// level (vertical-ish at the hawse when very slack). Both ends exactly at the hawse and the anchor's ring; the pieces add up
// to the chain out. anchor_sim.py chainPts() mirrors it.
static void chainPts(const Vec& hw, const Vec& ap, double rope, bool onBed, std::vector<Vec>& pts) {
    pts.clear();
    const Vec d = hw + ap * -1;
    const double H = sqrt(d.x * d.x + d.y * d.y), D = (std::max)(0.0, d.z), chord = sqrt(dot(d, d));
    if (!onBed || rope <= chord * 1.001 || chord < 1) { pts.push_back(hw); pts.push_back(ap); return; }
    auto f = [&](double xb) { return xb + 1.03 * sqrt((H - xb) * (H - xb) + D * D); };   // the hanging part a little longer than its chord
    double xb;
    if (f(0) >= rope) xb = 0; else if (f(H) <= rope) xb = H;
    else { double lo = 0, hi = H; for (int k = 0; k < 40; k++) { const double m = (lo + hi) / 2; (f(m) < rope ? lo : hi) = m; } xb = (lo + hi) / 2; }
    const Vec hu = H > 1e-3 ? Vec{d.x / H, d.y / H, 0} : Vec{1, 0, 0};
    const Vec td = ap + hu * xb;                                            // where it leaves the bed
    const Vec mid = (hw + td) * 0.5, corner{hw.x, hw.y, td.z};
    auto curve = [&](double sg) {   // its sag, 0 straight .. 1 plumb at the hawse; returns its length
        const Vec C = mid + (corner + mid * -1) * sg;
        pts.clear(); double len = 0;
        for (int k = 0; k <= kBezN; k++) {
            const double t = (double)k / kBezN, u = 1 - t; pts.push_back(hw * (u * u) + C * (2 * u * t) + td * (t * t));
            if (k) { const Vec q = pts[k] + pts[k - 1] * -1; len += sqrt(dot(q, q)); }
        }
        return len;
    };
    // 26 Dec: the sag whose length IS the chain that hangs (it was stepped, and popped whenever the pull came and went)
    double lo = 0, hi = 1; for (int it = 0; it < 14; it++) { const double sg = (lo + hi) / 2; (curve(sg) < rope - xb ? lo : hi) = sg; }
    curve((lo + hi) / 2);
    if (xb > 1) pts.push_back(ap); else pts.back() = ap;
}
// drawn only near a player (DrawRange, + 30 m before it is taken down again); far away nothing is drawn, only simulated.
// shortcut: on a listen host "near a player" counts the clients too (boats.cpp players), so the host draws a little more.
static void draw(A& a, const Vec& hw) {
    static bool saidMesh = false;
    if (dedicatedServer()) return;
    const double dn = (std::min)(nearestPlayerM(hw), nearestPlayerM(a.ap));
    if (dn > kDrawM + (a.chain.o ? 30 : 0)) { if (a.chain.o || a.mesh.o) unrig(a); return; }
    if (!alive(a.mesh)) {   // crane7: shown stowed at the hawse too (it was only made with the chain)
        const std::wstring sz(1, (wchar_t)a.size), m = L"/Game/DC/BoaterTown/DeckGear/SM_BT_Anchor" + sz + L".SM_BT_Anchor" + sz;
        a.mesh = fishing::meshActor(m, a.ph == UP ? hw : a.ap);   // free, NoCollision: it may sit in the floor
        if (!alive(a.mesh) && !saidMesh) { saidMesh = true; MT_LOG("anchor: no anchor mesh (%ls not in the game yet) -- the chain only", m.c_str()); }
        else if (alive(a.mesh)) fishing::drawAlways(get<uintptr_t>(a.mesh.o + off(loadClass(L"/Script/Engine.StaticMeshActor"), "StaticMeshComponent")), 3);
    }
    if (alive(a.mesh)) {
        static uintptr_t fSc = findFn("SetActorScale3D", "Actor");
        if (fSc && fabs(a.g.scale - a.drawnScale) > 0.005) {
            alignas(16) unsigned char q[0x40] = {0}; const Vec v{a.g.scale, a.g.scale, a.g.scale}; memcpy(q + off(fSc, "NewScale3D"), &v, 24);
            api->process_event(a.mesh.o, fSc, q); a.drawnScale = a.g.scale;
        }
        // hanging: its thin side to the hull; on the bed: the crown away from the boat, once the boat is far enough off to tell
        const double dg = 57.29577951308232;
        const Vec dk = hawseDeckNow(a), fw = vec(a.veh.o, fFwd), o = hw + dk * -1, aw = a.P + hw * -1;
        double want = o.x * o.x + o.y * o.y > 100 ? atan2(o.y, o.x) * dg + (a.size == 'S' ? 0 : 90) : atan2(fw.y, fw.x) * dg;
        if (a.onBed) want = aw.x * aw.x + aw.y * aw.y > 300 * 300 ? atan2(aw.y, aw.x) * dg : a.yaw > 1e8 ? want : a.yaw;
        a.yaw = a.yaw > 1e8 || a.ph == UP ? want : a.yaw + std::clamp(fishing::wrapDeg(want - a.yaw), -45 * dt, 45 * dt);
        anchorXf(a.mesh.o, a.ph == UP ? hw : a.ap, 78 * a.lay, a.yaw);
    }
    if (a.ph == UP) { for (int k = 0; k < kChainN; k++) if (a.segOn[k]) { fishing::compVisible(a.seg[k], false); a.segOn[k] = false; } return; }
    if (!alive(a.chain)) {
        a.chain = fishing::meshActor(fishing::kWireMesh, hw);
        if (!a.chain.o) return;
        static const int oSMC = off(loadClass(L"/Script/Engine.StaticMeshActor"), "StaticMeshComponent");
        fishing::compVisible(oSMC >= 0 ? get<uintptr_t>(a.chain.o + oSMC) : 0, false);
        for (int k = 0; k < kChainN; k++) { a.seg[k] = fishing::addMeshComp(a.chain.o, fishing::kWireMesh); fishing::drawAlways(a.seg[k], 8); fishing::compVisible(a.seg[k], false); a.segOn[k] = false; }
    }
    fishing::actorXf(a.chain.o, hw, 0, 0, 0);
    std::vector<Vec> pts; chainPts(hw, a.ap, a.rope, a.onBed, pts);
    { const Vec dk = hawseDeckNow(a), e = dk + hw * -1; if (dot(e, e) > 100) pts.insert(pts.begin(), dk); }   // from the windlass over the rail
    double r = 0.5 * kWidth * (a.size == 'S' ? 0.5 : a.size == 'L' ? 1.6 : 1.0) * a.g.scale;
    if (alive(camMgr) && fCamLoc) { const Vec e = vec(camMgr.o, fCamLoc), dd = e + hw * -1; r = (std::max)(r, sqrt(dot(dd, dd)) / 1600); }
    for (int k = 0; k < kChainN; k++) {
        if (k + 1 < (int)pts.size()) { fishing::cylinder(a.seg[k], pts[k], pts[k + 1], r); a.segOn[k] = true; }
        else if (a.segOn[k]) { fishing::compVisible(a.seg[k], false); a.segOn[k] = false; }
    }
}

static double wetKg(const A& a) { return a.g.kg * 0.87; }                              // steel in water
static double depthOf(const A& a, const Vec& hw) { return (std::max)(0.0, hw.z - a.P.z); }
static double gripNow(const A& a, const Vec& hw) { const int si = sizeIdx(a.size); return gripOf(a, kH, kHold[si] * a.g.kg, kSizeF[si], a.g.chain, depthOf(a, hw), a.m); }

// ---- every machine: the lever's state -> the anchor's phase ----
static void step(A& a) {
    const bool on = fishing::leverOn(a.lever);
    const Vec hw = hawseNow(a);
    const std::string nm = objName(classOf(a.veh.o));
    auto drop = [&](bool already) {
        double bz = 0;
        const bool bed = bottom(a, hw, bz);
        a.hasBed = bed; a.bedZ = bz; a.set = 0;
        const double depth = bed ? hw.z - bz : kH.maxRope;
        a.want = bed ? depth + (std::max)(kSlackMin, kScope * depth) : kH.maxRope;
        if (already) {   // first sight with the lever down (a late joiner, a reload): straight onto the bottom, dug in
            a.P = {hw.x, hw.y, bz}; a.onBed = bed; a.rope = a.L = a.want; a.ph = bed ? HOLDING : HANGING; a.set = a.lay = bed ? 1 : 0;
        } else {         // from the hawse, or from where it is if it was still coming up
            if (a.ph == UP) { a.L = a.rope = 0; a.ap = hw; a.sway = {0, 0, 0}; }
            a.onBed = false; a.ph = DROPPING;
        }
        MT_LOG("anchor: %s %s -- %s, %.1f m of chain, a %c anchor of %.0f kg (%.2f m)", nm.c_str(), already ? "already down" : "drop",
               bed ? ("bottom " + std::to_string((int)(depth / 100)) + " m under the hawse").c_str() : "NO bottom in reach", a.want / 100, a.size, a.g.kg, a.g.len / 100);
    };
    if (!a.seen) { a.seen = true; if (on) drop(true); }
    else if (on && (a.ph == UP || (a.ph == HAULING && !a.onBed))) drop(false);
    else if (on && a.ph == HAULING) { a.ph = HOLDING; a.want = a.rope; MT_LOG("anchor: %s stopped winding in -- holding on %.1f m", nm.c_str(), a.rope / 100); }
    else if (!on && (a.ph == DROPPING || a.ph == HOLDING || a.ph == HANGING)) {
        a.ph = HAULING; a.raiseAt = now_s;
        MT_LOG("anchor: %s raise -- winding in %.1f m of chain", nm.c_str(), a.rope / 100);
    }
    if (a.ph == UP) { unrig(a); return; }
    switch (motionStep(a, kH, a.g, hw, gripNow(a, hw), dt)) {
    case E_LANDED: MT_LOG("anchor: %s on the bottom at %.0f %.0f %.0f -- %.1f m of chain running out, digging in", nm.c_str(), a.P.x, a.P.y, a.P.z, a.want / 100); break;
    case E_NOBED: MT_LOG("anchor: %s all %.0f m of chain out, no bottom -- it hangs and holds nothing", nm.c_str(), kH.maxRope / 100); break;
    case E_BROKE: MT_LOG("anchor: %s broke out of the bottom after %.0f s (%.0f m down)", nm.c_str(), now_s - a.raiseAt, a.L / 100); break;
    case E_UP: unrig(a); MT_LOG("anchor: %s up after %.0f s", nm.c_str(), now_s - a.raiseAt); return;
    default: break;
    }
    if (a.dragging) a.dragAt = now_s;
    draw(a, hw);
}

// ---- the machine that simulates the boat (boats.cpp sail(), after the drag): attachment weights and the chain's pull ----
static void pull(uintptr_t v, uintptr_t root, double m, Vec vel, Vec loc, Vec f, Vec r, Vec u, Vec cur) {
    if (!kOn || m <= 0) return;
    if (const Gear* g = findGear(v))   // every fitted attachment's weight, where it sits: sinkage and trim from the hull's lift
        for (const auto& [ref, kg] : g->parts) if (kg > 0 && alive(ref)) impulse(root, {0, 0, -kg * 980}, vec(ref.o, fLoc));
    A* a = find(v);
    if (!a) return;
    a->m = m;
    const Vec hw = hawse(*a, loc, f, r, u);
    a->tension = 0;
    if (a->ph == UP) { if (alive(a->att)) impulse(root, {0, 0, -a->g.kg * 980}, hw); return; }   // stowed at the hawse, dry
    // what hangs from the hawse: the anchor while it is off the bottom, and the chain down to the bed
    const double hung = a->onBed ? (std::min)(a->rope, depthOf(*a, hw)) : a->rope, wet = ((a->onBed ? 0 : wetKg(*a)) + a->g.chain * hung / 100 * 0.87) * 980;
    impulse(root, {0, 0, -wet}, hw);
    if (!a->onBed) { a->tension = wet; return; }
    a->grip = gripNow(*a, hw);
    const Vec acc = firmHold(*a) ? firmAccel(*a, kH, hw, vel) : chainAccel(*a, kH, hw, vel, a->grip);
    a->tension = m * sqrt(dot(acc, acc));
    a->drift = sqrt(cur.x * cur.x + cur.y * cur.y);
    if (a->tension > 0) impulse(root, acc * m, hw);
    if (now_s - a->saidAt > 10 || now_s < a->saidAt) {
        a->saidAt = now_s;
        const Gear* g = findGear(v);
        const Vec d = hw + a->P * -1;
        MT_LOG("anchor: %s %s (%c, %.0f kg on a %.0f kg boat, attachments %.0f kg): chain %.1f m, %.1f m from the anchor (%.1f m aside), pull %.1f kN (%.3f g), %s %.3f g, set %.0f%%%s, wave drift %.1f cm/s, way %.1f km/h",
               objName(classOf(v)).c_str(), kPhase[a->ph], a->size, a->g.kg, m, g ? g->kg : 0.0, a->rope / 100, sqrt(dot(d, d)) / 100, sqrt(d.x * d.x + d.y * d.y) / 100,
               a->tension / 100000, a->tension / (m * 980), a->firm ? "holds firm, up to" : "TOO SMALL for this ship, holds", a->firm ? kH.maxG : a->grip, a->set * 100, a->dragging ? " -- DRAGGING" : "", a->drift, sqrt(vel.x * vel.x + vel.y * vel.y) * 0.036);
    }
}

// boats.cpp, on the engine's push: how much of it an anchored boat gets (dir: the way it pushes)
static double engineShare(uintptr_t v, Vec vel, Vec loc, Vec f, Vec r, Vec u, Vec dir) {
    A* a = kOn ? find(v) : nullptr;
    return a && firmHold(*a) ? pushShare(*a, hawse(*a, loc, f, r, u), vel, dir) : 1;
}

// ---- the tick: scan every 2 s (anchors, levers, controls), the phases every frame ----
static void tickInner() {
    readIni();
    if (!kOn || dt <= 0 || !alive(ctxVeh) || !fishing::engineOk() || !fishing::leversOk()) return;
    const bool auth = fishing::authority();
    {   // storage-box item weights: the Items table's first read walks every object, so it is done once, on the game thread,
        // 20 s into a world (never from a worker thread: engine object searches are not thread-safe), retried every 60 s
        static double worldAt = -1, warmAt = -1e9;
        if (worldAt < 0 || now_s < worldAt) worldAt = now_s;
        if (now_s - worldAt > 20 && now_s - warmAt > 60) { warmAt = now_s; attbox::itemKg(0); }
    }
    if (now_s - lastScan > 2 || now_s < lastScan) {
        lastScan = now_s;
        const std::vector<Ref> now = listed;
        std::vector<A> next;
        std::vector<Gear> nextGear;
        const std::string want(kClass.begin(), kClass.end());
        static uintptr_t fHasSock = findFn("DoesSocketExist", "SceneComponent");
        for (const Ref& v : now) {
            if (!alive(v) || onDisplay(v.o)) continue;   // never on a dealer's display
            A a; if (A* old = find(v.o)) a = *old;
            a.veh = v;
            a.att = {}; a.sockComp = 0;
            struct Arr { uintptr_t data; int num, max; };
            const Arr at = get<Arr>(v.o + fishing::oAttParts);
            Gear g; g.veh = v.o;
            for (int i = 0; at.data && i < at.num && i < 16; i++) {
                const uintptr_t comp = get<uintptr_t>(at.data + 8ull * i), act = comp ? get<uintptr_t>(comp + fishing::oChild) : 0;
                if (!act) continue;
                const std::string n = objName(classOf(act));
                // a storage box: the box (x scale^3) and its contents, re-read every scan (2 s) as items go in and out;
                // anything else: the [AttachMass] table
                const double bk = attbox::boxKg(v.o, comp);
                if (const double kg = bk >= 0 ? bk : gearKg(n); kg > 0) { g.parts.push_back({fishing::refOf(act), kg}); g.kg += kg; }
                const size_t k = n.find(want);
                if (k == std::string::npos || a.att.o) continue;
                a.att = fishing::refOf(act);
                const char z = k + want.size() < n.size() ? n[k + want.size()] : 'M';   // BP_BT_AnchorS_C -> S
                a.size = (z == 'S' || z == 'L') ? z : 'M';
            }
            {   // its size: by this boat's hull box (the same on every machine); its mass: read here for the machines that do not simulate it
                const int si = sizeIdx(a.size);
                const Tune T = tuneFor(classOf(v.o));
                a.g = kFitBoat && T.hull ? fitAnchor(si, (T.hi.x - T.lo.x) / 100, (T.hi.y - T.lo.y) / 100, kMass, kChain, kLen, kDig, kSetM)
                                         : Gear1{kMeshKg[si], kChain[si], 1, kLen[si], kDig[si], kSetM[si] * 100};
                a.firm = si > 0 || !T.hull || T.hi.x - T.lo.x < 8000;   // only the small one on an 80 m ship and longer is far too small
                if (alive(a.att)) fishing::scaleCrane(a.att.o, std::clamp(a.g.scale, 0.7, 2.0));   // the windlass with it
                static uintptr_t fRoot = findFn("K2_GetRootComponent", "Actor"), fMass = findFn("GetMass", "PrimitiveComponent");
                uintptr_t root = 0; if (fRoot) api->process_event(v.o, fRoot, &root);
                if (root && fMass) { struct { float r; } q{}; api->process_event(root, fMass, &q); if (q.r > 0) a.m = q.r; }
            }
            if (!g.parts.empty()) {
                const Gear* was = findGear(v.o);
                if (!was || was->parts.size() != g.parts.size() || fabs(was->kg - g.kg) > 0.5)
                    MT_LOG("anchor: %s carries %zu weighed attachment(s), %.0f kg in all (applied where each sits)%s", objName(classOf(v.o)).c_str(),
                           g.parts.size(), g.kg, alive(a.att) ? (", anchor " + std::to_string((int)a.g.kg) + " kg more").c_str() : "");
                nextGear.push_back(g);
            }
            if (alive(a.att) && fHasSock) {   // the mesh component carrying the "Hawse" socket
                CompsParm q = {fishing::cSM, 0, 0, 0};
                api->process_event(a.att.o, fCompsByClass, &q);
                const uint64_t nm = fishing::nameOf("Hawse");
                for (int i = 0; q.data && i < q.num && i < 32 && !a.sockComp; i++) {
                    const uintptr_t c = get<uintptr_t>(q.data + 8ull * i);
                    alignas(16) unsigned char p[0x20] = {0}; memcpy(p + off(fHasSock, "InSocketName"), &nm, 8);
                    if (c) { api->process_event(c, fHasSock, p); if (p[off(fHasSock, "ReturnValue")]) a.sockComp = c; }
                }
            }
            const bool fitted = alive(a.att) || kAnyBoat;
            gatherLever(a, fitted, auth);
            if (!fitted && a.ph == UP && !a.lever) { unrig(a); continue; }   // nothing of ours on this boat
            if (!a.lever && a.ph != UP) { a.ph = UP; unrig(a); }
            next.push_back(a);
        }
        for (A& old : as) { bool still = false; for (A& n : next) still = still || n.veh.o == old.veh.o; if (!still) unrig(old); }
        as.swap(next);
        gear.swap(nextGear);
    }
    for (A& a : as) if (alive(a.veh) && a.lever) step(a);
}
static void tick() {
    try { tickInner(); }
    catch (const std::exception& e) { kOn = false; MT_LOG("anchor: OFF for this session -- %s", e.what()); }
    catch (...) { kOn = false; MT_LOG("anchor: OFF for this session -- an unknown C++ exception"); }
    deckui::tick();   // the on-screen deck controls and the dive compressor (boats.cpp calls anchor::tick only)
}

}  // namespace anchor

#include "deck_ui.hpp"   // 23 Dec 2026 c: the plugin-drawn deck controls + the dive air compressor
