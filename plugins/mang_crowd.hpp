#include <unordered_map>
// ---- Mangalia's walking pedestrians (23 Dec 2026, Motor Town 0.7.21; dc_work/metropolis/pedestrians_lights/PLAN.md) ----
// The native AI characters walk POI to POI on the navmesh, and a navmesh test box over the Ovidiu junction made no resident
// walk (23 Dec), so the city's pedestrians are this plugin's: decoration, local to each machine, never replicated, off on a
// dedicated server.
//
//   network  plugins\mangalia_walk.bin (walk_graph.py, version 2): one loop per block 2.4 m inside the kerb, crosswalks kerb
//            to kerb, and (24 Dec) the green paths: park paths, the plaza ring, pocket parks, block footpaths, the lake
//            boardwalk. Every node has its own height (draped paths follow the terrain, the deck its top).
//   parks    (24 Dec) park nodes (kind bit 2): 0.8x pace, their own density by hour (busiest 14-18 h); rest spots (bit 4,
//            benches, the lakeside, the deck, the plaza ring): 22% stand there 6-20 s looking the file's way.
//            Each walker takes a random onward edge at every node (never straight back unless at a dead end), walking on
//            the right of its line (lane 0.2-0.6 m, which walk_graph.py keeps clear of street furniture), its own pace for life
//            0.98-1.69 m/s (the elderly 0.64-1.1), +-10% per stretch; stops to look round (3%) or in a shop window (18% at shop-front nodes), turns
//            round now and then (2.5%). The drawn point lags the path by 0.35 s, so corners round off.
//   kerbs    before a crosswalk edge a walker stands (Idle). Signalled zebras (light index in the file): it crosses while
//            the head that controls that arm's traffic has shown Red for 1 s. Elsewhere a gap: no vehicle within 8 m of
//            the crossing and none closing on it within 6 s (a parked car does not count). Gives up and turns back after 45 s
//            (signalled) / 30 s. (crowd4) Standing 8-14 s anywhere else (a player or walkers in the way): turns round.
//   count    sidewalk length within Radius x density(game hour) x DensityScale, capped at MaxWalkers: few at night, rush
//            hours at 8-9 h and 17-18 h. Spawned out of view in the outer ring, dropped past Radius + 30 m.
//   visuals  the game's own full-body characters (SK_Character_*, the CharacterBodyParts_FullBody meshes) on a plain local
//            actor: capsule root + SkeletalMeshComponent playing the vanilla Walk / Idle as a single-node animation (no
//            AnimBP, no CharacterMovement), VisibilityBasedAnimTickOption OnlyTickPoseWhenRendered, update-rate
//            optimisations on, pose (physics-asset) bounds, no collision on the mesh, shadows only within 40 m. Transforms: every frame
//            within 35 m, every 2nd frame in view, every 10th out of view.
//   collide  the Collide nearest walkers within 25 m of a player ON FOOT get their capsule (QueryOnly, blocks Pawn only):
//            the player bumps them. (24 Dec) A vehicle over HitKmh that hits a walker throws it as a ragdoll (see hitCheck).
//   avoid    (24 Dec) a walker steers round what is ahead on its own or a neighbouring edge (walkers sharing a node with it)
//            and round a player on foot: a side step (extra lateral offset, eased at 0.7 m/s, |lane + side| <= 0.75 m so it
//            stays inside walk_graph.py's furniture clearance), slowing while it steps, following a slower walker it cannot
//            pass, stopping (Idle) only when there is no room. Oncoming walkers each keep right by half the gap needed.
//            Replaces the 1.5 s pause in front of a player, which with the 30-frame standing refresh drew as a snap.
// Settings: boater_town.ini [Crowd] Disabled, MaxWalkers, Radius (m), DensityScale, Collide, Ragdoll (1), HitKmh (9),
// RagdollSeconds (8, only with GetUp=0), GetUp (1), GetUpSeconds (4), HardKmh (50), HardDownSeconds (14), StillSeconds (1),
// MaxDownSeconds (30), GetUpAnim (vanilla Knockdown; none = Idle), GetUpFrom (0.9 s), GetUpTime (1.3 s), DazedSeconds (1.5), WalkAnimSpeed (cm/s the Walk
// clip covers at rate 1), MeshYaw/MeshZ (the mesh in the capsule), Meshes ("|"-separated asset paths).
// Hook: boater_town.cpp includes this inside namespace boatertown and calls crowd::start() from BoaterTownInit.
// shortcut: one skeletal mesh per walker (~0.15-0.3 ms of game thread for 48 by the estimate); a pose-cached ISM / VAT tier
// is the upgrade if perf_run shows more than ~1 fps.

namespace crowd {

#pragma pack(push, 1)
struct Hdr { char magic[4]; uint32_t ver, nNodes, nAdj, nLights, gw, gh; float cell; double ox, oy; float gx0, gy0, zWalk, zRoad; };
struct Node { float x, y, z; uint32_t first; uint16_t deg; uint8_t kind, face; };   // kind bits 1 kerb, 2 park, 4 rest, 8 stray (a tiny walk-graph island: never spawned on); face: 0, or 1 + yaw/360*254 (shop front / rest look)
struct Adj { uint32_t to; int16_t light; uint8_t flags, pad; };
struct LightRec { float x, y; char head[40]; };
#pragma pack(pop)
static_assert(sizeof(Hdr) == 64 && sizeof(Node) == 20 && sizeof(Adj) == 8 && sizeof(LightRec) == 48, "walk file layout");

static std::vector<uint8_t> g_file;
static const Hdr* H; static const Node* N; static const Adj* A; static const LightRec* LR; static const uint32_t* CS; static const uint32_t* CN;
static double kRadius = 17000, kDensity = 1, kAnimSpeed = 150, kMeshYaw = -90, kMeshZ = -90;
static int kMax = 48, kCollide = 6, kFixed = 0, kRagdoll = 1;
static double kHitSpeed = 250;   // cm/s: a vehicle slower than this (9 km/h) passes through a walker as before   // kFixed: [Crowd] FixedBounds=1 brings the old fixed bounds back
static double kSpacingKm = 0.0056;   // km of walk line per walk node (set from the file)
static std::vector<std::wstring> kMeshes = {
    L"/Game/Characters/Models/Meshes/PolygonCity/SK_Character_BusinessMan_Shirt.SK_Character_BusinessMan_Shirt",
    L"/Game/Characters/Models/Meshes/PolygonCity/SK_Character_BusinessMan_Suit.SK_Character_BusinessMan_Suit",
    L"/Game/Characters/Models/Meshes/PolygonCity/SK_Character_BusinessWoman.SK_Character_BusinessWoman",
    L"/Game/Characters/Models/Meshes/PolygonCity/SK_Character_Female_Coat.SK_Character_Female_Coat",
    L"/Game/Characters/Models/Meshes/PolygonCity/SK_Character_Female_Jacket.SK_Character_Female_Jacket",
    L"/Game/Characters/Models/Meshes/PolygonCity/SK_Character_Male_Hoodie.SK_Character_Male_Hoodie",
    L"/Game/Characters/Models/Meshes/PolygonCity/SK_Character_Male_Jacket.SK_Character_Male_Jacket",
    L"/Game/Characters/Models/Meshes/PolygonCityChar/SK_Character_GamerGirl.SK_Character_GamerGirl",
    L"/Game/Characters/Models/Meshes/PolygonCityChar/SK_Character_Grandma.SK_Character_Grandma",
    L"/Game/Characters/Models/Meshes/PolygonCityChar/SK_Character_Grandpa.SK_Character_Grandpa",
    L"/Game/Characters/Models/Meshes/PolygonCityChar/SK_Character_HipsterGirl.SK_Character_HipsterGirl",
    L"/Game/Characters/Models/Meshes/PolygonCityChar/SK_Character_HipsterGuy.SK_Character_HipsterGuy",
    L"/Game/Characters/Models/Meshes/PolygonCityChar/SK_Character_Jock.SK_Character_Jock",
    L"/Game/Characters/Models/Meshes/SK_Character_Mother_01.SK_Character_Mother_01",
    L"/Game/Characters/Models/Meshes/SK_Character_Father_01.SK_Character_Father_01",
    L"/Game/Characters/Models/Meshes/SK_Character_SchoolGirl_01.SK_Character_SchoolGirl_01",
};
static const wchar_t* kWalkAnim = L"/Game/Characters/Animations/Walk.Walk";
static const wchar_t* kIdleAnim = L"/Game/Characters/Animations/Idle.Idle";

struct R { int idx = -1; uintptr_t o = 0; };
static R ref(uintptr_t o) { return {o ? get<int>(o + L().obj_index, -1) : -1, o}; }
static bool ok(const R& r) { return r.o && r.idx >= 0 && api->object(r.idx) == r.o; }

// engine bits
static uintptr_t cActor, cCapsule, cSkel, cVeh, cChar, cTLComp, cMod, fModCam;
static uintptr_t fCompLoc, fGetSkel, fIsVis, fRendered, fCompRendered, fTrace, kslCDO;   // the diagnostic
static uintptr_t fFinishAdd, fCullDist, fLocalBounds;
static uintptr_t fSimPhys, fLinVel, fAngVel, fDestroy, fSockT, fSockL, fBoneName, fSetRelLoc, fSetRelScale;   // ragdoll + size (24 Dec)
static uintptr_t fAttach, fSetRelLR, fSetPos, g_getup;   // getting up after a ragdoll (24 Dec, crowd3)
static int oRelRot = -1;
static int bHidOff = -1; static uint8_t bHidMask;
static uintptr_t fAddComp, fCapSize, fColEn, fColAll, fColCh, fColObj, fSetSkel, fPlay, fSetLR, fHidden, fTickEn, fShadow, fComps, fGetPawn, fTod, todCDO;
static int oCamOwner = -1, oPCOwner = -1, oRoot = -1, oRelLoc = -1, oLightState = -1, oAnimRate = -1, oVisTick = -1;
static int pDT = -1, pLoc = -1, pRot = -1;
static int bUroOff = -1, bFixOff = -1; static uint8_t bUroMask, bFixMask;

static uintptr_t fnOf(const char* n, const char* cls) { return api->find_object("Function", n, cls); }

// Parameter block for one UFunction call, fields by name (layout from reflection, never hardcoded)
struct Parms {
    alignas(16) uint8_t b[0x300] = {};
    uintptr_t fn;
    explicit Parms(uintptr_t f) : fn(f) {}
    template <class T> Parms& set(const char* n, const T& v) { int o = off(fn, n); if (o >= 0 && o + sizeof(T) <= sizeof b) memcpy(b + o, &v, sizeof v); return *this; }
    template <class T> T ret(const char* n = "ReturnValue") { T v{}; int o = off(fn, n); if (o >= 0) memcpy(&v, b + o, sizeof v); return v; }
    void call(uintptr_t obj) { if (fn && obj) api->process_event(obj, fn, b); }
};

// A native bool bitfield's (byte offset, mask): FBoolProperty keeps FieldSize, ByteOffset, ByteMask, FieldMask together.
// Where they sit inside the FProperty is found once on PrimitiveComponent::bNeverDistanceCull, whose mask is known (8,
// mt::neverCull); not found -> -1 and that optimisation is skipped.
static int g_boolAt = -2;
static int boolField(uintptr_t cls, const char* name, uint8_t& mask) {
    if (g_boolAt == -2) {
        g_boolAt = -1;
        uintptr_t prim = api->find_object("Class", "PrimitiveComponent", "/Script/Engine");
        uintptr_t fp = prim ? api->field(prim, "bNeverDistanceCull") : 0;
        uint8_t b[0xA0];
        if (fp && rd(fp, b, sizeof b))
            for (int k = 0x20; k + 4 <= (int)sizeof b; k++)
                if (b[k] == 1 && b[k + 1] == 0 && b[k + 2] == 8 && b[k + 3] == 8) { g_boolAt = k; break; }
    }
    uintptr_t fp = api->field(cls, name);
    uint8_t q[4];
    if (g_boolAt < 0 || !fp || !rd(fp + g_boolAt, q, 4) || q[0] != 1 || !q[2] || (q[2] & (q[2] - 1))) return -1;
    mask = q[2];
    return api->field_offset(cls, name) + q[1];
}

struct V3 { double x, y, z; };
static V3 locOf(uintptr_t actor) {   // root component's RelativeLocation = world location for an unattached root
    uintptr_t rc = get<uintptr_t>(actor + oRoot);
    return rc ? get<V3>(rc + oRelLoc) : V3{0, 0, -1e9};
}

// ---- walkers ----
struct Walker {
    R act; uintptr_t skel = 0, cap = 0;
    bool on = false, coll = false, shadow = true, idle = false;
    int prev = -1, from = 0, to = 0; uint32_t adj = 0;   // adj: the edge from -> to
    float s = 0, len = 1, speed = 130, lane = 80;
    float wait = 0, pause = 0, yaw = 0, look = -1, edgeSpeed = 130;
    float side = 0, sideT = 0, vf = 1, vcur = 0;   // avoidance: extra lateral offset (cm) and its target, speed factor, speed now
    double px = 0, py = 0;   // the drawn position: follows the path point with a 0.35 s lag, so corners round off   // look: yaw to face while paused (-1 = keep heading)
    int mesh = 0; uint32_t rng = 1;
    double rag = 0; bool ragLogged = false;   // ragdoll: start time (0 = walking)
    double clipAt = 0;                         // when Walk/Idle last switched (the size probe waits for a settled pose)
    int up = 0; double upT = 0, gz0 = 0, gd0 = 1;   // getting up: 1 get-up clip, 2 dazed (Idle), 3 walking back to node `from`
    float blocked = 0;   // seconds standing in the walking state (no room ahead): turns back past its limit (crowd4)
    float hitKmh = 0; double still = 0, downFor = 0; V3 lastPel{};   // ragdoll: hit speed, seconds the pelvis has lain still, time to stay down
};
static std::vector<Walker> W;
static std::vector<uintptr_t> g_meshObj; static uintptr_t g_walk, g_idle;
static uintptr_t g_world;
static uint32_t xr(uint32_t& s) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
static float nodeZ(int i) { return N[i].z; }
static bool parkEdge(int a, int b) { return ((N[a].kind | N[b].kind) & 2) != 0; }

// published by the plugin thread: vehicles and traffic-light poles near Mangalia (rebuilt each second while active)
static std::mutex g_lock;
static std::vector<uintptr_t> g_vehs, g_poles;
static volatile LONG g_active;

struct LightHead { R comp; DWORD tried = 0; uint8_t state = 0xFF; double since = 0; };
static std::vector<LightHead> g_heads;
struct VehS { V3 p, v; };
static std::vector<VehS> g_vs; static std::unordered_map<uintptr_t, std::pair<V3, double>> g_vPrev;
static double g_vsAt = -1;

static double now_s() { static LARGE_INTEGER f; if (!f.QuadPart) QueryPerformanceFrequency(&f); LARGE_INTEGER n; QueryPerformanceCounter(&n); return (double)n.QuadPart / f.QuadPart; }

static void sampleVehicles(double t) {
    if (t - g_vsAt < 0.25) return;
    g_vsAt = t;
    std::vector<uintptr_t> vs; { std::lock_guard<std::mutex> g(g_lock); vs = g_vehs; }
    g_vs.clear();
    for (uintptr_t v : vs) {
        if (!ok(ref(v))) continue;
        V3 p = locOf(v), vel{0, 0, 0};
        auto it = g_vPrev.find(v);
        if (it != g_vPrev.end() && t > it->second.second) { double dt = t - it->second.second; vel = {(p.x - it->second.first.x) / dt, (p.y - it->second.first.y) / dt, 0}; }
        g_vPrev[v] = {p, t};
        g_vs.push_back({p, vel});
    }
    if (g_vPrev.size() > 4 * vs.size() + 64) g_vPrev.clear();
}

static bool gapClear(double mx, double my) {
    for (auto& v : g_vs) {
        double dx = mx - v.p.x, dy = my - v.p.y, d = sqrt(dx * dx + dy * dy);
        if (d > 3500) continue;
        const double sp2 = v.v.x * v.v.x + v.v.y * v.v.y;
        if (d < 800 && sp2 > 50 * 50) return false;   // (crowd4) a car parked by the zebra used to hold it shut for good: only a moving one blocks
        double close = (v.v.x * dx + v.v.y * dy) / d;   // cm/s toward the crossing
        if (close > 100 && d / close < 6) return false;
    }
    return true;
}

static uint8_t lightState(int li, double t) {   // 1 = Red; 0xFF = no head (then gap rule)
    if (li < 0 || li >= (int)g_heads.size()) return 0xFF;
    LightHead& h = g_heads[li];
    if (!ok(h.comp)) {
        h.comp = {};
        if (GetTickCount() - h.tried < 5000) return 0xFF;
        h.tried = GetTickCount();
        std::vector<uintptr_t> ps; { std::lock_guard<std::mutex> g(g_lock); ps = g_poles; }
        double wx = H->ox + LR[li].x, wy = H->oy + LR[li].y;
        for (uintptr_t p : ps) {
            V3 q = locOf(p);
            if (fabs(q.x - wx) > 300 || fabs(q.y - wy) > 300 || !ok(ref(p))) continue;
            Parms g(fComps); g.set("ComponentClass", cTLComp); g.call(p);
            struct { uintptr_t data; int num, max; } arr = g.ret<decltype(arr)>();
            uintptr_t pick = 0;
            for (int i = 0; arr.data && i < arr.num && i < 32; i++) {
                uintptr_t c = get<uintptr_t>(arr.data + 8ull * i);
                if (!c) continue;
                std::string n = objName(c);
                if (n == LR[li].head) { pick = c; break; }
                if (!pick || n.find("Pole-B") != std::string::npos) pick = c;
            }
            if (pick) { h.comp = ref(pick); MT_LOG("crowd: light %d -> %s on %s", li, objName(pick).c_str(), objName(p).c_str()); }
            break;
        }
        if (!ok(h.comp)) return 0xFF;
    }
    uint8_t s = get<uint8_t>(h.comp.o + oLightState, 0xFF);
    if (s != h.state) { h.state = s; h.since = t; }
    return s;
}

// may a walker standing at node `at` take crosswalk edge e now?
static bool mayCross(int at, const Adj& e, double t) {
    sampleVehicles(t);
    double mx = H->ox + 0.5 * (N[at].x + N[e.to].x), my = H->oy + 0.5 * (N[at].y + N[e.to].y);
    uint8_t s = lightState(e.light, t);
    if (s != 0xFF) return s == 1 && t - g_heads[e.light].since > 1.0 && gapClear(mx, my);   // Red for 1 s, nothing on the zebra
    return gapClear(mx, my);
}

// (25 Dec 2026, crowd4, user: "sometimes they just stay put") a walker that has stood in the walking state past its limit
// turns round on its own edge: a player standing in its way, a slower walker it cannot pass, or two walkers that each wait
// for the other (each saw the other ahead with no room on either side, both speeds 0) all ended in standing for good.
static float clampf(float v, float lo, float hi);
static const float kLatMax = 75;   // |lane + side|: walk_graph.py keeps furniture 0.95 m (body 0.35 + lane 0.6) off the line
static void turnBack(Walker& w) {
    const Node& b = N[w.to];
    for (uint32_t i = 0; i < b.deg; i++) if ((int)A[b.first + i].to == w.from) {
        std::swap(w.from, w.to); w.adj = b.first + i; w.prev = -1;
        w.s = (std::max)(0.f, w.len - w.s);
        w.side = clampf(-2 * w.lane - w.side, -kLatMax - w.lane, kLatMax - w.lane);   // same spot, seen from the other way
        w.sideT = 0; w.vf = 1; w.blocked = 0;
        return;
    }
    w.blocked = 0;   // no way back (cannot happen: the file's adjacency is symmetric)
}

static void pickEdge(Walker& w, bool allowCross = true) {
    const Node& n = N[w.to];
    const bool back = allowCross && !(n.kind & 1) && n.deg > 1 && xr(w.rng) % 1000 < 25;   // 2.5%: changes its mind, turns round
    int cand[16], k = 0;
    if (back) for (uint32_t i = 0; i < n.deg; i++) if ((int)A[n.first + i].to == w.from) cand[k++] = (int)(n.first + i);
    if (!back) for (uint32_t i = 0; i < n.deg && k < 16; i++) {
        const Adj& e = A[n.first + i];
        if ((int)e.to == w.from && n.deg > 1) continue;            // not straight back
        if (!allowCross && (e.flags & 1)) continue;
        cand[k++] = (int)(n.first + i);
    }
    if (!k) for (uint32_t i = 0; i < n.deg && k < 16; i++) cand[k++] = (int)(n.first + i);   // dead end: back
    if (!k) { w.on = false; return; }
    w.prev = w.from; w.from = w.to;
    w.adj = (uint32_t)cand[xr(w.rng) % k];
    w.to = (int)A[w.adj].to;
    w.len = (float)(std::max)(1.0f, (float)hypot(N[w.to].x - N[w.from].x, N[w.to].y - N[w.from].y));
    w.s = 0;
    w.edgeSpeed = w.speed * (0.9f + 0.002f * (float)(xr(w.rng) % 100));   // +-10% from one stretch to the next
    if (parkEdge(w.from, w.to)) w.edgeSpeed *= 0.8f;                         // a stroll in the park
    // at a walk node now and then: a stop to look round (3%), or at a shop front a look in the window (18%)
    if (!(n.kind & 1) && !(A[w.adj].flags & 1)) {
        uint32_t r = xr(w.rng) % 1000;
        if ((n.kind & 4) && r < 220) { w.pause = 6.0f + 0.014f * (float)(xr(w.rng) % 1000); w.look = n.face ? (n.face - 1) * (360.0f / 254.0f) : -1; }
        else if (n.face && !(n.kind & 4) && r < 180) { w.pause = 4.0f + 0.008f * (float)(xr(w.rng) % 1000); w.look = (n.face - 1) * (360.0f / 254.0f); }
        else if (r >= 970) { w.pause = 1.5f + 0.004f * (float)(xr(w.rng) % 1000); w.look = -1; }
    }
}

// ---- actors ----
static void setVisible(Walker& w, bool vis) {
    if (!ok(w.act)) return;
    Parms h(fHidden); h.set<uint8_t>("bNewHidden", vis ? 0 : 1); h.call(w.act.o);
    if (w.skel) { Parms t(fTickEn); t.set<uint8_t>("bEnabled", vis ? 1 : 0); t.call(w.skel); }
    if (!vis && w.coll && w.cap) { Parms c(fColEn); c.set<uint8_t>("NewType", 0); c.call(w.cap); w.coll = false; }
}
// ---- size (24 Dec, user: "when I go in front of a pedestrian it goes smaller") ----
// In front of a player a walker stops and plays Idle. The skeleton takes the ROOT bone's translation from the clip
// (TranslationRetargetingMode Animation; Pelvis AnimationScaled, the rest Skeleton), and the game's own AnimBP plays these
// clips only through a blend space, so a root offset or scale that differs between the vanilla Walk and Idle shows on our
// single-node playback only. The first walker seen near the camera in each clip measures its root in mesh space (and the
// head's height); if Idle differs from Walk by > 2% or > 3 cm, Idle walkers get a mesh transform that puts their root where
// Walk has it. Both are logged ("crowd size:"), so a shrink with no root difference points elsewhere.
struct ClipRoot { bool have = false; double t[3] = {0, 0, 0}, s = 1, head = 0; };
static ClipRoot g_clip[2];   // [0] Walk, [1] Idle
static bool g_fixOn;
static uint64_t g_rootName, g_headName, g_pelvisName;   // FNames (index, number 0)
static void meshFit(Walker& w) {
    if (!w.skel || !fSetRelLoc || !fSetRelScale) return;
    double c = 1, L[3] = {0, 0, kMeshZ};
    if (g_fixOn && w.idle) {
        const ClipRoot &a = g_clip[0], &b = g_clip[1];
        c = a.s / b.s;
        const double dx = a.t[0] - c * b.t[0], dy = a.t[1] - c * b.t[1], yr = kMeshYaw * 0.0174533;
        L[0] = dx * cos(yr) - dy * sin(yr); L[1] = dx * sin(yr) + dy * cos(yr); L[2] += a.t[2] - c * b.t[2];
    }
    V3 loc{L[0], L[1], L[2]}, sc{c, c, c};
    { Parms p(fSetRelLoc); p.set("NewLocation", loc).set<uint8_t>("bSweep", 0).set<uint8_t>("bTeleport", 1); p.call(w.skel); }
    { Parms p(fSetRelScale); p.set("NewScale3D", sc); p.call(w.skel); }
}
static void play(Walker& w, bool idle) {
    if (!w.skel || w.idle == idle) return;
    uintptr_t a = idle ? g_idle : g_walk;
    if (!a) return;
    Parms p(fPlay); p.set("NewAnimToPlay", a).set<uint8_t>("bLooping", 1); p.call(w.skel);
    w.idle = idle; w.clipAt = now_s();
    if (g_fixOn) meshFit(w);
}
static void measureSize(Walker& w) {
    ClipRoot& m = g_clip[w.idle ? 1 : 0];
    if (m.have || !w.skel || !fSockT || now_s() - w.clipAt < 0.8) return;
    if (!g_rootName && fBoneName) {
        Parms n(fBoneName); n.set<int32_t>("BoneIndex", 0); n.call(w.skel); g_rootName = n.ret<uint64_t>();
        char buf[64] = "?"; if (g_rootName) api->name((uint32_t)g_rootName, buf, sizeof buf);
        MT_LOG("crowd size: root bone '%s'", buf);
    }
    if (!g_rootName) return;
    Parms p(fSockT); p.set("InSocketName", g_rootName).set<uint8_t>("TransformSpace", 2); p.call(w.skel);   // RTS_Component
    double tr[12]; memcpy(tr, p.b + (std::max)(0, off(fSockT, "ReturnValue")), sizeof tr);   // FTransform: quat, loc (+pad), scale
    m.t[0] = tr[4]; m.t[1] = tr[5]; m.t[2] = tr[6]; m.s = tr[8] > 0.05 ? tr[8] : 1;
    if (fSockL && g_headName) { Parms h(fSockL); h.set("InSocketName", g_headName); h.call(w.skel); m.head = h.ret<V3>().z - (locOf(w.act.o).z - 90); }
    m.have = true;
    MT_LOG("crowd size: %s root in mesh space (%.1f, %.1f, %.1f) cm, scale %.3f, head %.0f cm over the feet (%s)", w.idle ? "Idle" : "Walk",
           m.t[0], m.t[1], m.t[2], m.s, m.head, objName(g_meshObj[w.mesh]).c_str());
    if (!g_clip[0].have || !g_clip[1].have) return;
    const ClipRoot &a = g_clip[0], &b = g_clip[1];
    const double c = a.s / b.s, d = sqrt(pow(a.t[0] - c * b.t[0], 2) + pow(a.t[1] - c * b.t[1], 2) + pow(a.t[2] - c * b.t[2], 2));
    g_fixOn = fabs(c - 1) > 0.02 || d > 3;
    MT_LOG("crowd size: Idle vs Walk scale x%.3f, root offset %.1f cm -> %s", c, d, g_fixOn ? "Idle walkers compensated" : "no root difference, nothing to fix here");
    if (g_fixOn) for (auto& o : W) if (o.on && !o.rag && o.idle) meshFit(o);
}
static void rate(Walker& w) {
    float r = w.idle ? 1.0f : (float)((std::max)(30.f, w.vcur > 0 ? w.vcur : w.speed) / kAnimSpeed);
    if (w.skel && oAnimRate >= 0) wr(w.skel + oAnimRate, &r, 4);
}

static uintptr_t addComp(uintptr_t actor, uintptr_t cls, double z, double yawDeg, bool deferred = false) {
    alignas(16) unsigned char t[96];
    transform(t, 0, 0, z, yawDeg);
    Parms p(fAddComp);
    p.set("Class", cls).set<uint8_t>("bManualAttachment", 0).set<uint8_t>("bDeferredFinish", deferred ? 1 : 0);
    int o = off(fAddComp, "RelativeTransform"); if (o >= 0) memcpy(p.b + o, t, 96);
    p.call(actor);
    return p.ret<uintptr_t>();
}
static void finishComp(uintptr_t actor, uintptr_t comp, double z, double yawDeg) {   // registers it: render state made once, with the mesh
    alignas(16) unsigned char t[96];
    transform(t, 0, 0, z, yawDeg);
    Parms p(fFinishAdd);
    p.set("Component", comp).set<uint8_t>("bManualAttachment", 0);
    int o = off(fFinishAdd, "RelativeTransform"); if (o >= 0) memcpy(p.b + o, t, 96);
    p.call(actor);
}

static bool makeActor(Walker& w, uintptr_t ctx, int slot) {
    alignas(16) unsigned char t[96];
    transform(t, 0, 0, -1e6, 0);                                     // far below until placed
    uintptr_t a = spawnDeferred(ctx, cActor, t);
    if (!a) { MT_LOG("crowd: spawn returned no actor"); return false; }
    finish(a, t);
    w.act = ref(a);
    w.cap = addComp(a, cCapsule, 0, 0);                              // the root (an actor with no root takes the first)
    // the mesh is set up BEFORE it registers: registered empty (no asset, zero bounds) and filled in afterwards is the
    // path the 23 Dec diag caught drawing nothing ("rendered 0" at 43-145 m); FinishAddComponent registers it whole
    w.skel = addComp(a, cSkel, kMeshZ, kMeshYaw, fFinishAdd != 0);  // attached to the capsule
    if (!w.cap || !w.skel) { MT_LOG("crowd: walker components failed (capsule %p, mesh %p)", (void*)w.cap, (void*)w.skel); return false; }
    { Parms p(fCapSize); p.set<float>("InRadius", 30).set<float>("InHalfHeight", 90).set<uint8_t>("bUpdateOverlaps", 0); p.call(w.cap); }
    { Parms p(fColEn); p.set<uint8_t>("NewType", 0); p.call(w.cap); }
    { Parms p(fColObj); p.set<uint8_t>("Channel", 1); p.call(w.cap); }                       // WorldDynamic
    { Parms p(fColAll); p.set<uint8_t>("NewResponse", 0); p.call(w.cap); }                    // ignore everything ...
    { Parms p(fColCh); p.set<uint8_t>("Channel", 2).set<uint8_t>("NewResponse", 2); p.call(w.cap); }   // ... but block Pawn
    { Parms p(fColEn); p.set<uint8_t>("NewType", 0); p.call(w.skel); }
    if (oVisTick >= 0) { uint8_t v = 4; wr(w.skel + oVisTick, &v, 1); }   // OnlyTickPoseWhenRendered
    if (bUroOff >= 0) { uint8_t b = get<uint8_t>(w.skel + bUroOff) | bUroMask; wr(w.skel + bUroOff, &b, 1); }
    // NO fixed bounds (23 Dec, seen only within ~5 m): fixed bounds = asset box + RootBoneTranslation, and the vanilla
    // Walk/Idle clips are not these meshes' own -- their root offset moved the box off the body, so it was frustum/occlusion
    // culled everywhere but in UE's never-occlusion-tested range right at the camera. The physics-asset bounds follow the
    // pose itself and are cached in local space until the pose refreshes, so they cost nothing per move.
    if (bFixOff >= 0) { uint8_t b = get<uint8_t>(w.skel + bFixOff); b = kFixed ? (b | bFixMask) : (b & ~bFixMask); wr(w.skel + bFixOff, &b, 1); }
    w.mesh = slot % (int)g_meshObj.size();
    { Parms p(fSetSkel); p.set("NewMesh", g_meshObj[w.mesh]); p.call(w.skel); }
    if (fFinishAdd) finishComp(a, w.skel, kMeshZ, kMeshYaw);
    if (fCullDist) { Parms p(fCullDist); p.set<float>("NewCullDistance", 0.f); p.call(w.skel); }   // no draw-distance limit, ever
    w.idle = true; play(w, false);
    w.rng = 0x9E3779B9u ^ (uint32_t)(slot * 2654435761u);
    return true;
}

static void place(Walker& w, double dt, bool force) {
    double t = w.s / w.len;
    const Node &a = N[w.from], &b = N[w.to];
    double dx = (b.x - a.x) / w.len, dy = (b.y - a.y) / w.len;
    const double lat = w.lane + w.side;
    double x = H->ox + a.x + (b.x - a.x) * t - dy * lat, y = H->oy + a.y + (b.y - a.y) * t + dx * lat;
    double z = nodeZ(w.from) + (nodeZ(w.to) - nodeZ(w.from)) * t + 90;
    // corners: the drawn point chases the path point (lag ~0.35 s = ~0.45 m at walking pace, inside walk_graph.py's
    // 0.95 m clearance), and the body faces the way the drawn point actually moves, turning at most 150 deg/s
    float want;
    if (force) { w.px = x; w.py = y; want = (float)(atan2(dy, dx) * 57.29578); }
    else {
        double k = 1 - exp(-dt / 0.35), mx = (x - w.px) * k, my = (y - w.py) * k;
        w.px += mx; w.py += my;
        want = mx * mx + my * my > 0.25 ? (float)(atan2(my, mx) * 57.29578) : w.yaw;   // standing: keep the heading
    }
    if (w.pause > 0 && w.look >= 0) want = w.look;
    float d = fmodf(want - w.yaw + 540.f, 360.f) - 180.f, step = (float)(150 * dt);
    w.yaw = force ? want : w.yaw + (d > step ? step : d < -step ? -step : d);
    Parms p(fSetLR);
    V3 loc{w.px, w.py, z}; double rot[3] = {0, w.yaw, 0};
    p.set("NewLocation", loc).set<uint8_t>("bSweep", 0).set<uint8_t>("bTeleport", 1);
    int o = off(fSetLR, "NewRotation"); if (o >= 0) memcpy(p.b + o, rot, 24);
    p.call(w.act.o);
}
static V3 posOf(const Walker& w) {
    double t = w.s / w.len;
    return {H->ox + N[w.from].x + (N[w.to].x - N[w.from].x) * t, H->oy + N[w.from].y + (N[w.to].y - N[w.from].y) * t, nodeZ(w.from)};
}

// ---- local avoidance (24 Dec) ----
// Neighbours = walkers whose edge touches this walker's from/to node: (node, walker) pairs sorted each frame.
static std::vector<std::pair<int, int>> g_bucket;
static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

// Sets w.sideT and returns the speed factor wanted now (0 = stand). Lateral + = the walker's right (its lane side).
static float steer(Walker& w, int self, const V3& pp, bool player) {
    const Node &a = N[w.from], &b = N[w.to];
    const double dx = (b.x - a.x) / w.len, dy = (b.y - a.y) / w.len;
    const float lo = -kLatMax - w.lane, hi = kLatMax - w.lane;
    const float sp = (std::max)(1.f, w.edgeSpeed);
    float best = 1e9f, f = 1, sideT = 0, push = 0; bool ahead = false, beside = false;
    auto consider = [&](double ox, double oy, double odx, double ody, float ospeed, float clear, float range, bool isPlayer) {
        const double rx = ox - w.px, ry = oy - w.py, al = rx * dx + ry * dy, lt = -rx * dy + ry * dx;
        if (fabs(al) < 55 && fabs(lt) < 55) push += (lt >= 0 ? -1.f : 1.f) * (float)(55 - fabs(lt));   // too close: step apart
        if (fabs(al) <= 60 && fabs(lt) < clear + 10) beside = true;                                      // passing: hold the step
        if (al <= 10 || al > range || fabs(lt) >= clear || al >= best) return;                          // only the nearest ahead
        best = (float)al; ahead = true;
        const float dP = (float)(lt + clear), dM = (float)(lt - clear);   // step right / left far enough to pass
        if (!isPlayer && odx * dx + ody * dy < -0.3) {                    // oncoming: keep right, each takes half
            sideT = clampf(w.side + (std::max)(0.f, dP * 0.5f), lo, hi); f = 0.8f; return;
        }
        const bool okM = w.side + dM >= lo, okP = w.side + dP <= hi;
        if (okM && (!okP || -dM <= dP + 20)) sideT = w.side + dM;         // pass on the left by preference (overtaking)
        else if (okP) sideT = w.side + dP;
        else {                                                            // no room: follow, or stand short of it
            f = clampf((float)(al - 70) / 90, 0, 1);
            if (!isPlayer) f = (std::max)(f, (std::min)(1.f, ospeed / sp) * clampf((float)(al - 60) / 40, 0, 1));
            sideT = w.side; return;
        }
        if (fabs(sideT - w.side) > 15) f = clampf((float)(al - 40) / 140, 0.35f, 1);   // slow while stepping aside
    };
    if (player) consider(pp.x, pp.y, 0, 0, 0, 90, 320, true);
    int seen[24], ns = 0;
    for (int node : {w.from, w.to}) {
        auto it = std::lower_bound(g_bucket.begin(), g_bucket.end(), std::make_pair(node, -1));
        for (; it != g_bucket.end() && it->first == node; ++it) {
            const int j = it->second;
            if (j == self) continue;
            bool dup = false; for (int k = 0; k < ns; k++) dup |= seen[k] == j;
            if (dup || ns >= 24) continue;
            seen[ns++] = j;
            const Walker& o = W[j];
            const Node &oa = N[o.from], &ob = N[o.to];
            consider(o.px, o.py, (ob.x - oa.x) / o.len, (ob.y - oa.y) / o.len, o.vcur, 70, 250, false);
        }
    }
    if (!ahead) sideT = beside ? w.side : 0;   // nothing ahead: back to the lane once nothing is alongside
    w.sideT = clampf(sideT + push, lo, hi);
    return f;
}

// ---- hit by a vehicle: ragdoll (24 Dec, user: "cars drive straight through walkers") ----
// Every frame, vehicles within 60 m of the camera moving faster than HitKmh are tested against walkers as an oriented box
// (the vehicle root's own local bounds, cached) grown by the walker's radius. A hit walker stops walking and its mesh
// simulates on its own physics asset (every SK_Character_* has one), thrown with the vehicle's velocity plus a lift. Its
// bodies block WorldStatic ONLY: the ground and buildings catch it, cars, players and other walkers never touch it, so no
// vehicle is pushed or damaged. 8 s later, once out of view (25 s at the most), the actor is destroyed; the slot is made
// again by the normal spawn, out of view.
struct VehHit { V3 p{}, v{}; double t = 0, yaw = 0, b[6] = {-250, 250, -110, 110, -50, 250}; bool hasB = false; };
static std::unordered_map<uintptr_t, VehHit> g_hit; static std::vector<uintptr_t> g_hitList; static double g_hitListAt = -1;
static double kRagSecs = 8;

static double kGetUpSecs = 4, kHardKmh = 50, kHardDown = 14, kStill = 1, kMaxDown = 30, kGetUpFrom = 0.9, kGetUpTime = 1.3, kDaze = 1.5;
static int kGetUp = 1; static std::wstring kGetUpAnim = L"/Game/Characters/Animations/Knockdown.Knockdown";

static void endWalker(Walker& w) {   // destroys the actor; the slot is free for the spawn to make again
    if (ok(w.act) && fDestroy) { Parms d(fDestroy); d.call(w.act.o); }
    w = Walker{};
}

static void ragdoll(Walker& w, const VehHit& h, const V3& at, double t) {
    w.rag = t; w.ragLogged = false; w.vcur = 0; w.px = at.x; w.py = at.y; w.up = 0; w.still = 0; w.lastPel = at;
    if (w.coll && w.cap) { Parms c(fColEn); c.set<uint8_t>("NewType", 0); c.call(w.cap); w.coll = false; }
    if (oVisTick >= 0) { uint8_t v = 0; wr(w.skel + oVisTick, &v, 1); }   // AlwaysTickPoseAndRefreshBones: physics must drive the pose
    if (bUroOff >= 0) { uint8_t b = get<uint8_t>(w.skel + bUroOff) & ~bUroMask; wr(w.skel + bUroOff, &b, 1); }
    { Parms p(fTickEn); p.set<uint8_t>("bEnabled", 1); p.call(w.skel); }
    { Parms p(fColObj); p.set<uint8_t>("Channel", 5); p.call(w.skel); }                       // PhysicsBody
    { Parms p(fColAll); p.set<uint8_t>("NewResponse", 0); p.call(w.skel); }                    // ignore everything ...
    { Parms p(fColCh); p.set<uint8_t>("Channel", 0).set<uint8_t>("NewResponse", 2); p.call(w.skel); }   // ... but WorldStatic
    { Parms p(fColEn); p.set<uint8_t>("NewType", 2); p.call(w.skel); }                         // PhysicsOnly
    { Parms p(fSimPhys); p.set<uint8_t>("bSimulate", 1); p.call(w.skel); }
    const double sp = hypot(h.v.x, h.v.y), dx = at.x - h.p.x, dy = at.y - h.p.y, dl = hypot(dx, dy) + 1;
    const double k = (std::min)(1.1, 3500 / (sp + 1));
    V3 v{h.v.x * k + 200 * dx / dl, h.v.y * k + 200 * dy / dl, (std::min)(900.0, 200 + 0.25 * sp)};
    if (fLinVel) { Parms p(fLinVel); p.set("NewVel", v).set<uint8_t>("bAddToCurrent", 0); p.call(w.skel); }
    if (fAngVel) {
        auto r = [&]() { return (double)((int)(xr(w.rng) % 800) - 400); };
        V3 av{r(), r(), r()};
        Parms p(fAngVel); p.set("NewAngVel", av).set<uint8_t>("bAddToCurrent", 0); p.call(w.skel);
    }
    if (fShadow && !w.shadow) { Parms s(fShadow); s.set<uint8_t>("NewCastShadow", 1); s.call(w.skel); w.shadow = true; }
    w.hitKmh = (float)(sp * 0.036);
    w.downFor = (w.hitKmh > kHardKmh ? kHardDown : kGetUpSecs) * (1 + 0.0004 * (xr(w.rng) % 1000));   // +0..40%: not all at once
    MT_LOG("crowd: a walker was hit at %.0f km/h (down for %.0f s or more)", sp * 0.036, w.downFor);
}

// ---- getting up (24 Dec, crowd3; user: "afterwards nothing happens, it just lies there") ----
// Once the pelvis has lain still for StillSeconds after GetUpSeconds (HardDownSeconds above HardKmh), the mesh stops
// simulating, is snapped back onto the capsule, and the actor goes where the pelvis lies, facing feet -> head (the way the
// body rises). It plays GetUpAnim from GetUpFrom seconds for GetUpTime (the vanilla Knockdown = the snowball fall and
// rise, 2.13 s; which part is the rise is unchecked, so both are ini values), stands dazed in Idle, then walks straight to
// the nearest walk node and carries on. A body never lies past MaxDownSeconds: then it gets up whether it lies still or not.

static int nearestNode(double x, double y, double maxR) {
    const double rx = x - H->ox - H->gx0, ry = y - H->oy - H->gy0;
    const int r = (int)ceil(maxR / H->cell), cx = (int)floor(rx / H->cell), cy = (int)floor(ry / H->cell);
    int best = -1; double bd = maxR * maxR;
    for (int gy = (std::max)(0, cy - r); gy <= (std::min)((int)H->gh - 1, cy + r); gy++)
        for (int gx = (std::max)(0, cx - r); gx <= (std::min)((int)H->gw - 1, cx + r); gx++) {
            const uint32_t c = gy * H->gw + gx;
            for (uint32_t k = CS[c]; k < CS[c + 1]; k++) {
                const Node& n = N[CN[k]];
                const double dx = n.x + H->ox - x, dy = n.y + H->oy - y, d = dx * dx + dy * dy;
                if (!(n.kind & 9) && n.deg && d < bd) { bd = d; best = (int)CN[k]; }   // never a kerb node: it waits to cross
            }
        }
    return best;
}
static void setActor(Walker& w, double z) {
    Parms p(fSetLR); V3 loc{w.px, w.py, z}; double rot[3] = {0, w.yaw, 0};
    p.set("NewLocation", loc).set<uint8_t>("bSweep", 0).set<uint8_t>("bTeleport", 1);
    int o = off(fSetLR, "NewRotation"); if (o >= 0) memcpy(p.b + o, rot, 24);
    p.call(w.act.o);
}
static bool getUp(Walker& w, const V3& pel, double t) {
    const int n = nearestNode(pel.x, pel.y, 4000);
    if (n < 0) return false;                               // thrown off the walk network: the old despawn
    V3 head = pel;
    if (fSockL && g_headName) { Parms q(fSockL); q.set("InSocketName", g_headName); q.call(w.skel); head = q.ret<V3>(); }
    const double hx = head.x - pel.x, hy = head.y - pel.y;
    if (hx * hx + hy * hy > 400) w.yaw = (float)(atan2(hy, hx) * 57.29578);
    { Parms p(fSimPhys); p.set<uint8_t>("bSimulate", 0); p.call(w.skel); }
    { Parms p(fColEn); p.set<uint8_t>("NewType", 0); p.call(w.skel); }
    { Parms p(fAttach); p.set("Parent", w.cap).set<uint8_t>("LocationRule", 2).set<uint8_t>("RotationRule", 2).set<uint8_t>("ScaleRule", 2).set<uint8_t>("bWeldSimulatedBodies", 0); p.call(w.skel); }
    { Parms p(fSetRelLR); V3 l{0, 0, kMeshZ}; double r[3] = {0, kMeshYaw, 0};
      p.set("NewLocation", l).set<uint8_t>("bSweep", 0).set<uint8_t>("bTeleport", 1);
      int o = off(fSetRelLR, "NewRotation"); if (o >= 0) memcpy(p.b + o, r, 24);
      p.call(w.skel); }
    if (oVisTick >= 0) { uint8_t v = 4; wr(w.skel + oVisTick, &v, 1); }
    if (bUroOff >= 0) { uint8_t b = get<uint8_t>(w.skel + bUroOff) | bUroMask; wr(w.skel + bUroOff, &b, 1); }
    w.px = pel.x; w.py = pel.y; w.gz0 = pel.z + 80;         // the pelvis lies ~10-30 cm over the ground, the capsule centre is 90 up
    setActor(w, w.gz0);
    float one = 1; if (oAnimRate >= 0) wr(w.skel + oAnimRate, &one, 4);
    if (g_getup) {
        Parms p(fPlay); p.set("NewAnimToPlay", g_getup).set<uint8_t>("bLooping", 0); p.call(w.skel);
        if (fSetPos) { Parms q(fSetPos); q.set<float>("InPos", (float)kGetUpFrom).set<uint8_t>("bFireNotifies", 0); q.call(w.skel); }
        w.idle = false; w.up = 1;                           // play(w, true) after it switches to Idle
    } else { w.idle = false; play(w, true); w.up = 2; }
    if (g_fixOn) meshFit(w);
    const double lay = t - w.rag; w.rag = 0; w.upT = t;
    w.from = w.to = n; w.prev = -1; w.adj = N[n].first; w.s = 0; w.len = 1; w.side = w.sideT = 0; w.vf = 1; w.vcur = 0; w.pause = w.wait = 0; w.look = -1;
    w.gd0 = (std::max)(1.0, hypot(N[n].x + H->ox - w.px, N[n].y + H->oy - w.py));
    MT_LOG("crowd: a walker gets up after %.1f s (hit at %.0f km/h), %.1f m from the walk line", lay, w.hitKmh, w.gd0 / 100);
    return true;
}
static void upTick(Walker& w, double t, double dt) {
    if (w.up == 1 && t - w.upT > kGetUpTime) { play(w, true); w.up = 2; w.upT = t; }
    else if (w.up == 2 && t - w.upT > kDaze * (w.hitKmh > kHardKmh ? 2 : 1)) { w.up = 3; play(w, false); }
    if (w.up != 3) return;
    const double tx = N[w.from].x + H->ox, ty = N[w.from].y + H->oy, dx = tx - w.px, dy = ty - w.py, d = hypot(dx, dy);
    const double step = w.speed * 0.85 * dt;
    if (d <= step + 5) {                                    // back on the line: walking on as usual from here
        w.px = tx; w.py = ty; w.up = 0; pickEdge(w); w.s = 0; w.wait = 0;
        if (!w.on) return;
        place(w, dt, false); return;
    }
    w.px += dx / d * step; w.py += dy / d * step; w.vcur = (float)(w.speed * 0.85); rate(w);
    const float want = (float)(atan2(dy, dx) * 57.29578), dd = fmodf(want - w.yaw + 540.f, 360.f) - 180.f, st = (float)(150 * dt);
    w.yaw += dd > st ? st : dd < -st ? -st : dd;
    const double k = (std::min)(1.0, 1 - d / w.gd0);
    setActor(w, w.gz0 + (N[w.from].z + 90 - w.gz0) * (std::max)(0.0, k));
}

static void hitCheck(const V3& cam, double t) {
    if (!kRagdoll || !fSimPhys) return;
    if (t - g_hitListAt > 0.5) {
        g_hitListAt = t;
        std::vector<uintptr_t> vs; { std::lock_guard<std::mutex> g(g_lock); vs = g_vehs; }
        g_hitList.clear();
        for (uintptr_t v : vs) if (ok(ref(v))) { V3 p = locOf(v); if (hypot(p.x - cam.x, p.y - cam.y) < 6000) g_hitList.push_back(v); }
        if (g_hit.size() > 256) g_hit.clear();
    }
    for (uintptr_t v : g_hitList) {
        if (!ok(ref(v))) continue;
        uintptr_t rc = get<uintptr_t>(v + oRoot);
        if (!rc) continue;
        VehHit& h = g_hit[v];
        V3 p = get<V3>(rc + oRelLoc);
        if (h.t > 0 && t - h.t > 1e-4) {
            const double dt = t - h.t, vx = (p.x - h.p.x) / dt, vy = (p.y - h.p.y) / dt;
            if (hypot(vx, vy) < 7000) { h.v.x += (vx - h.v.x) * 0.5; h.v.y += (vy - h.v.y) * 0.5; }   // a teleport is no speed
        }
        h.p = p; h.t = t;
        if (oRelRot >= 0) h.yaw = get<double>(rc + oRelRot + 8) * 0.0174533;   // FRotator: pitch, yaw, roll
        if (!h.hasB) {
            h.hasB = true;
            if (fLocalBounds) {
                Parms q(fLocalBounds); q.call(rc);
                V3 mn = q.ret<V3>("Min"), mx = q.ret<V3>("Max");
                if (mx.x - mn.x > 100 && mx.x - mn.x < 3000 && mx.y - mn.y > 60 && mx.y - mn.y < 600) { h.b[0] = mn.x; h.b[1] = mx.x; h.b[2] = mn.y; h.b[3] = mx.y; h.b[4] = mn.z; h.b[5] = mx.z; }
            }
        }
        if (hypot(h.v.x, h.v.y) < kHitSpeed) continue;
        const double c = cos(h.yaw), s = sin(h.yaw), reach = (std::max)((std::max)(-h.b[0], h.b[1]), (std::max)(-h.b[2], h.b[3])) + 100;
        for (auto& w : W) {
            if (!w.on || w.rag || !w.skel || !ok(w.act)) continue;
            const double dx = w.px - p.x, dy = w.py - p.y;
            if (fabs(dx) > reach || fabs(dy) > reach) continue;
            V3 a = locOf(w.act.o);
            const double lx = dx * c + dy * s, ly = -dx * s + dy * c, lz = a.z - p.z;
            if (lx > h.b[0] - 35 && lx < h.b[1] + 35 && ly > h.b[2] - 35 && ly < h.b[3] + 35 && lz > h.b[4] - 90 && lz < h.b[5] + 90) ragdoll(w, h, a, t);
        }
    }
}

// ---- the frame ----
static double densityAt(double h) {   // walkers per km of walk line by game hour (PLAN.md)
    static const double T[][2] = {{0, 3}, {3, 1}, {6, 3}, {7, 8}, {8, 20}, {9, 20}, {10, 12}, {12, 14}, {14, 12}, {16, 14},
                                  {17, 22}, {18, 22}, {19, 14}, {21, 8}, {23, 4}, {24, 3}};
    h = fmod(fmod(h, 24) + 24, 24);
    for (int i = 0; i + 1 < (int)(sizeof T / sizeof *T); i++)
        if (h <= T[i + 1][0]) return T[i][1] + (T[i + 1][1] - T[i][1]) * (h - T[i][0]) / (T[i + 1][0] - T[i][0]);
    return 3;
}
static double parkDensityAt(double h) {   // parks: quiet mornings, busiest in the afternoon, near empty at night (24 Dec)
    static const double T[][2] = {{0, 1}, {5, 1}, {7, 4}, {9, 8}, {12, 12}, {14, 20}, {17, 22}, {19, 14}, {21, 5}, {23, 2}, {24, 1}};
    h = fmod(fmod(h, 24) + 24, 24);
    for (int i = 0; i + 1 < (int)(sizeof T / sizeof *T); i++)
        if (h <= T[i + 1][0]) return T[i][1] + (T[i + 1][1] - T[i][1]) * (h - T[i][0]) / (T[i + 1][0] - T[i][0]);
    return 1;
}

static std::vector<int> g_near, g_nearPark; static double g_nearAt = -1, g_hour = 12, g_hourAt = -1e9, g_statAt;
static double g_wStreet, g_wPark;
static int g_target, g_frame; static double g_us; static int g_calls, g_frames;
static uintptr_t g_pawn; static bool g_onFoot; static double g_pawnAt = -1;

static void gatherNear(double cx, double cy) {
    g_near.clear(); g_nearPark.clear();
    double rx = cx - H->ox - H->gx0, ry = cy - H->oy - H->gy0, R = kRadius;
    int x0 = (std::max)(0, (int)((rx - R) / H->cell)), x1 = (std::min)((int)H->gw - 1, (int)((rx + R) / H->cell));
    int y0 = (std::max)(0, (int)((ry - R) / H->cell)), y1 = (std::min)((int)H->gh - 1, (int)((ry + R) / H->cell));
    for (int gy = y0; gy <= y1; gy++)
        for (int gx = x0; gx <= x1; gx++) {
            uint32_t c = gy * H->gw + gx;
            for (uint32_t k = CS[c]; k < CS[c + 1]; k++) {
                const Node& n = N[CN[k]];
                double dx = n.x + H->ox - cx, dy = n.y + H->oy - cy;
                if (!(n.kind & 9) && n.deg && dx * dx + dy * dy < R * R) ((n.kind & 2) ? g_nearPark : g_near).push_back((int)CN[k]);
            }
        }
}

static void frame(uintptr_t camMgr, const V3& cam, double pitch, double yawDeg, double dt) {
    const double t = now_s();
    // world change: the pool died with the old world
    uintptr_t lvl = outerOf(camMgr), world = lvl ? outerOf(lvl) : 0;
    if (world != g_world) { g_world = world; W.clear(); g_heads.assign(H->nLights, LightHead{}); g_vPrev.clear(); }
    // in Mangalia at all? (the file's box, then a node within Radius)
    bool inBox = cam.x > H->ox + H->gx0 - kRadius && cam.y > H->oy + H->gy0 - kRadius &&
                 cam.x < H->ox + H->gx0 + H->gw * H->cell + kRadius && cam.y < H->oy + H->gy0 + H->gh * H->cell + kRadius;
    if (t - g_nearAt > 0.5 || t < g_nearAt) {
        g_nearAt = t;
        if (inBox) gatherNear(cam.x, cam.y); else { g_near.clear(); g_nearPark.clear(); }
        InterlockedExchange(&g_active, g_near.empty() && g_nearPark.empty() ? 0 : 1);
        if (t - g_hourAt > 10) {
            g_hourAt = t;
            uintptr_t pc = get<uintptr_t>(camMgr + oPCOwner);
            if (fTod && pc) { struct { uintptr_t ctx; float ret; } q = {pc, -1}; api->process_event(todCDO, fTod, &q); if (q.ret >= 0) g_hour = q.ret; }
        }
        g_wStreet = g_near.size() * densityAt(g_hour); g_wPark = g_nearPark.size() * parkDensityAt(g_hour);
        g_target = (std::min)(kMax, (int)lround((g_wStreet + g_wPark) * kSpacingKm * kDensity));
        if (t - g_pawnAt > 0.5) {
            g_pawnAt = t;
            uintptr_t pc = get<uintptr_t>(camMgr + oPCOwner);
            g_pawn = 0;
            if (pc && fGetPawn) { Parms p(fGetPawn); p.call(pc); g_pawn = p.ret<uintptr_t>(); }
            g_onFoot = g_pawn && api->is_a(classOf(g_pawn), cChar);
        }
    }
    if (g_near.empty() && g_nearPark.empty()) {            // left the city: everyone hides (the pool stays for later)
        for (auto& w : W) if (w.on) { if (w.rag) endWalker(w); else { w.on = false; setVisible(w, false); } }
        return;
    }
    if (g_meshObj.size() < kMeshes.size()) {               // assets, one per frame on first arrival
        // 26 Dec 2026: first arrival is often a teleport; asked for without stopping the game (soft_load.hpp), then only looked up
        std::vector<std::wstring> need(kMeshes.begin(), kMeshes.end());
        need.push_back(kWalkAnim); need.push_back(kIdleAnim); if (kGetUp) need.push_back(kGetUpAnim);
        if (!softload::ready(camMgr, need)) return;
        if (!g_walk) { g_walk = loadAsset(kWalkAnim); g_idle = loadAsset(kIdleAnim); if (kGetUp && !kGetUpAnim.empty()) g_getup = loadAsset(kGetUpAnim.c_str()); if (!g_walk) { MT_LOG("crowd: the Walk animation did not load -- off"); g_near.clear(); g_nearPark.clear(); } return; }
        uintptr_t m = loadAsset(kMeshes[g_meshObj.size()].c_str());
        if (m) g_meshObj.push_back(m); else { MT_LOG("crowd: mesh %ls not loaded, skipped", kMeshes[g_meshObj.size()].c_str()); kMeshes.erase(kMeshes.begin() + g_meshObj.size()); }
        return;
    }
    if (g_meshObj.empty()) return;
    const double cp = cos(pitch * 0.0174533), fx = cp * cos(yawDeg * 0.0174533), fy = cp * sin(yawDeg * 0.0174533);
    auto inView = [&](double x, double y) { double dx = x - cam.x, dy = y - cam.y, d = sqrt(dx * dx + dy * dy) + 1; return (dx * fx + dy * fy) / d > 0.35; };
    int active = 0; for (auto& w : W) active += w.on;
    // spawn one per frame toward the target
    if (active < g_target) {
        Walker* w = nullptr;
        for (auto& c : W) if (!c.on && ok(c.act)) { w = &c; break; }
        // 24 Dec 2026 (user: "no pedestrians in the park"): one failed spawn switched the crowd off for the session
        // (kMax = 0, 11:41 and 13:00 logs): the walkers already made walked on where they were, nobody was ever made
        // anywhere new. Now a failure waits 5 s and retries; only 8 failures in a row switch it off.
        static int failN = 0; static double retryAt = 0;
        int dead = -1;   // a slot whose walker was destroyed after a ragdoll
        if (!w) for (int i = 0; i < (int)W.size(); i++) if (!W[i].on && !ok(W[i].act)) { dead = i; break; }
        if (!w && (dead >= 0 || (int)W.size() < kMax) && t >= retryAt) {
            if (dead < 0) { W.emplace_back(); dead = (int)W.size() - 1; }
            if (!makeActor(W[dead], camMgr, dead)) {
                W[dead] = Walker{}; if (dead == (int)W.size() - 1) W.pop_back(); retryAt = t + 5;
                if (++failN >= 8) { MT_LOG("crowd: could not make a walker 8 times in a row -- off"); kMax = 0; }
                else MT_LOG("crowd: could not make a walker (%d of 8), again in 5 s", failN);
                return;
            }
            failN = 0;
            w = &W[dead];
        }
        if (w) {
            static uint32_t seed = 12345;
            for (int tries = 0; tries < 24; tries++) {
                // street or park by their weight now (the park's share follows its own hours)
                const bool inPark = !g_nearPark.empty() && (g_near.empty() || (xr(seed) % 10000) * 1e-4 * (g_wStreet + g_wPark) < g_wPark);
                const std::vector<int>& pool = inPark ? g_nearPark : g_near;
                int n = pool[xr(seed) % pool.size()];
                double x = N[n].x + H->ox, y = N[n].y + H->oy, d = hypot(x - cam.x, y - cam.y);
                bool fresh = active < g_target / 2 + 1;        // filling up (arrival, hour turn): the whole circle out of view (was active == 0: only walker 1)
                if (inView(x, y) && d < 10000) continue;           // in view: only far enough that a pop-in is a few pixels
                if (!fresh && d < 0.55 * kRadius) continue;
                if (d < 2500) continue;
                w->on = true; w->from = n; w->to = n; w->prev = -1; w->wait = w->pause = 0; w->look = -1;
                w->side = w->sideT = 0; w->vf = 1; w->vcur = 0; w->up = 0; w->blocked = 0;
                // the elderly amble, the rest 1.0-1.6 m/s; the lane stays inside walk_graph.py's clearance (LANE_MAX 0.6 m)
                bool old = objName(g_meshObj[w->mesh]).find("Grand") != std::string::npos;
                // (24 Dec, user: each at its OWN pace) 0.75-1.3x of 1.3 m/s (elderly 0.85 m/s), kept for the walker's life;
                // rate() scales the Walk clip to the speed (WalkAnimSpeed = the clip's own pace)
                w->speed = (old ? 85.f : 130.f) * (0.75f + 0.00055f * (float)(xr(w->rng) % 1000));
                w->lane = 20 + (float)(xr(w->rng) % 40);
                pickEdge(*w);
                w->pause = 0; w->look = -1;
                w->s = (float)(xr(w->rng) % 1000) * 0.001f * w->len;
                if (!w->on) break;
                setVisible(*w, true);
                w->idle = true; play(*w, false); rate(*w);
                place(*w, dt, true);
                break;
            }
        }
    }
    // too many (the hour turned): drop one out of view, farthest first
    if (active > g_target + 2 && (g_frame % 15) == 0) {
        Walker* farW = nullptr; double fd = 0;
        for (auto& w : W) if (w.on && !w.rag) { V3 p = posOf(w); double d = hypot(p.x - cam.x, p.y - cam.y); if (!inView(p.x, p.y) && d > fd) { fd = d; farW = &w; } }
        if (farW) { farW->on = false; setVisible(*farW, false); }
    }
    // walk
    V3 pp = g_pawn ? locOf(g_pawn) : V3{0, 0, -1e9};
    std::vector<std::pair<double, Walker*>> closeBy;
    g_frame++;
    g_bucket.clear();
    hitCheck(cam, t);
    for (int i = 0; i < (int)W.size(); i++) if (W[i].on && !W[i].rag) { g_bucket.push_back({W[i].from, i}); if (W[i].to != W[i].from) g_bucket.push_back({W[i].to, i}); }
    std::sort(g_bucket.begin(), g_bucket.end());
    for (size_t i = 0; i < W.size(); i++) {
        Walker& w = W[i];
        if (!w.on) continue;
        if (!ok(w.act)) { w.on = false; continue; }
        if (w.rag > 0) {
            const double age = t - w.rag;
            V3 c = locOf(w.act.o);
            if (fSockL && g_pelvisName) { Parms q(fSockL); q.set("InSocketName", g_pelvisName); q.call(w.skel); V3 b = q.ret<V3>(); if (b.x || b.y) c = b; }
            if (!w.ragLogged && age > 1.5) { w.ragLogged = true; MT_LOG("crowd: ragdoll pelvis %.1f m from where it was hit, %.1f m %s", hypot(c.x - w.px, c.y - w.py) / 100, (c.z - locOf(w.act.o).z) / 100, "above/below the actor"); }
            const double mv = sqrt(pow(c.x - w.lastPel.x, 2) + pow(c.y - w.lastPel.y, 2) + pow(c.z - w.lastPel.z, 2));
            w.lastPel = c;
            w.still = mv < 25 * dt + 0.5 ? w.still + dt : 0;  // under 25 cm/s counts as lying still
            const bool canUp = kGetUp && fAttach && fSetRelLR;
            if (hypot(c.x - cam.x, c.y - cam.y) > kRadius + 3000) endWalker(w);
            else if (canUp && ((age > w.downFor && w.still > kStill) || age > (std::max)(kMaxDown, w.downFor + 5))) { if (!getUp(w, c, t) && !inView(c.x, c.y)) endWalker(w); }
            else if ((!canUp && age > kRagSecs && !inView(c.x, c.y)) || age > 60) endWalker(w);   // 60: the last resort, a body that cannot get up
            continue;
        }
        if (w.up) { upTick(w, t, dt); continue; }
        V3 p = posOf(w);
        double d = hypot(p.x - cam.x, p.y - cam.y);
        if (d > kRadius + 3000) { w.on = false; setVisible(w, false); continue; }
        double pd = hypot(pp.x - p.x, pp.y - p.y);
        if (g_onFoot && pd < 2500) closeBy.push_back({pd, &w});
        const bool wasIdle = w.idle;
        // avoidance: the side step eases, braking is quicker than picking up speed again
        const float ft = steer(w, (int)i, pp, g_onFoot && pd < 600 && fabs(pp.z - p.z) < 250);
        w.vf += (ft - w.vf) * (float)(1 - exp(-(ft < w.vf ? 5.0 : 1.5) * dt));
        { const float st = (float)((w.idle ? 35 : 70) * dt); w.side += clampf(w.sideT - w.side, -st, st); }
        w.vcur = 0;
        if (w.pause > 0) { w.pause -= (float)dt; if (w.pause <= 0) w.look = -1; play(w, true); rate(w); }
        else if ((A[w.adj].flags & 1) && w.s == 0) {    // at the kerb, before a crosswalk
            w.wait += (float)dt;
            if (mayCross(w.from, A[w.adj], t)) { w.wait = 0; play(w, false); rate(w); w.s = 1; }
            else if (w.wait > (A[w.adj].light >= 0 ? 45 : 30)) {   // (crowd4) an unsignalled kerb gives up after 30 s, a light after 45 s
                 w.to = w.from; w.from = (int)A[w.adj].to; pickEdge(w, false); w.wait = 0; play(w, false); rate(w); }   // give up: back the way it came
            else { play(w, true); rate(w); }
        } else {
            float sp = ((A[w.adj].flags & 1) ? w.edgeSpeed * 1.15f : w.edgeSpeed) * w.vf;
            if (w.vf < 0.12f) play(w, true);                       // blocked with no room: stand (hysteresis to 0.25)
            else if (w.idle && w.vf > 0.25f) play(w, false);
            if (!w.idle) { w.vcur = sp; w.s += sp * (float)dt; w.blocked = 0; }
            else if ((w.blocked += (float)dt) > 8.f + (float)(i % 7)) { turnBack(w); play(w, false); }   // 8-14 s standing: turn round
            rate(w);
            while (w.s >= w.len && w.on) {
                float over = w.s - w.len;
                pickEdge(w);
                w.s = (A[w.adj].flags & 1) || w.pause > 0 ? 0 : over;   // a crosswalk next or a stop: stand at the node
                if (w.pause > 0) break;
            }
        }
        // transform: near every frame, in view every 2nd, out of view every 10th
        bool view = inView(p.x, p.y);
        if (d < 1200 && view && !(g_clip[0].have && g_clip[1].have)) measureSize(w);
        int every = d < 3500 ? 1 : view ? 2 : 10;
        if (wasIdle && w.idle && d >= 3500) every = 30;   // standing far off: nothing moves but the turn left to finish (near: every frame, or a side step snaps)
        if ((g_frame + (int)i) % every == 0) { place(w, dt * every, false); g_calls++; }
        bool sh = d < (w.shadow ? 4500 : 4000);
        if (sh != w.shadow && fShadow) { Parms s(fShadow); s.set<uint8_t>("NewCastShadow", sh ? 1 : 0); s.call(w.skel); w.shadow = sh; }
    }
    // capsules on the nearest walkers to a player on foot
    std::sort(closeBy.begin(), closeBy.end(), [](auto& x, auto& y) { return x.first < y.first; });
    for (auto& w : W) {
        bool want = false;
        if (w.on && g_onFoot) for (int k = 0; k < (int)closeBy.size() && k < kCollide; k++) if (closeBy[k].second == &w) want = true;
        if (want != w.coll && w.cap) { Parms c(fColEn); c.set<uint8_t>("NewType", want ? 1 : 0); c.call(w.cap); w.coll = want; }
    }
}

// The proof line: where walkers really are and whether they draw. 8 times, 15 s apart, once walkers exist; walkers in view
// first. "los" = a Visibility trace camera -> chest is clear; "bounds" = the mesh component's local box (cm). In view + los 1 +
// rendered 0 is a render fault; rendered 1 with nothing on screen is a pose/skin fault; los 0 is just a building in the way.
static void diag(const V3& cam, double pitch, double yawDeg) {
    static int left = 8; static double at;
    double t = now_s();
    if (left <= 0 || t - at < 15) return;
    const double cp = cos(pitch * 0.0174533), fx = cp * cos(yawDeg * 0.0174533), fy = cp * sin(yawDeg * 0.0174533);
    std::vector<std::pair<int, Walker*>> pick;
    for (auto& w : W) {
        if (!w.on || !ok(w.act)) continue;
        V3 a = locOf(w.act.o); double dx = a.x - cam.x, dy = a.y - cam.y, d = sqrt(dx * dx + dy * dy) + 1;
        pick.push_back({(dx * fx + dy * fy) / d > 0.5 ? 0 : 1, &w});
    }
    if (pick.empty()) return;
    std::stable_sort(pick.begin(), pick.end(), [](auto& x, auto& y) { return x.first < y.first; });
    at = t; left--;
    for (int n = 0; n < 3 && n < (int)pick.size(); n++) {
        Walker& w = *pick[n].second;
        V3 a = locOf(w.act.o), c{0, 0, 0};
        if (fCompLoc && w.skel) { Parms p(fCompLoc); p.call(w.skel); c = p.ret<V3>(); }
        uintptr_t m = 0;
        if (fGetSkel && w.skel) { Parms p(fGetSkel); p.call(w.skel); m = p.ret<uintptr_t>(); }
        int vis = -1, rend = -1, crend = -1, los = -1;
        if (fIsVis && w.skel) { Parms p(fIsVis); p.call(w.skel); vis = p.ret<uint8_t>(); }
        if (fRendered) { Parms p(fRendered); p.set<float>("Tolerance", 0.5f); p.call(w.act.o); rend = p.ret<uint8_t>(); }
        if (fCompRendered && w.skel) { Parms p(fCompRendered); p.set<float>("Tolerance", 0.5f); p.call(w.skel); crend = p.ret<uint8_t>(); }
        if (fTrace && kslCDO) {
            Parms p(fTrace); V3 e{a.x, a.y, a.z + 40};
            p.set("WorldContextObject", w.act.o).set("Start", cam).set("End", e).set<uint8_t>("TraceChannel", 0).set<uint8_t>("bIgnoreSelf", 1);
            p.call(kslCDO); los = p.ret<uint8_t>() ? 0 : 1;
        }
        V3 bmin{0, 0, 0}, bmax{0, 0, 0};
        if (fLocalBounds && w.skel) { Parms p(fLocalBounds); p.call(w.skel); bmin = p.ret<V3>("Min"); bmax = p.ret<V3>("Max"); }
        int hid = bHidOff >= 0 ? (get<uint8_t>(w.act.o + bHidOff) & bHidMask) != 0 : -1;
        MT_LOG("crowd diag %d: %s, actor %.0f %.0f %.0f (cam %.0f m), mesh comp z %.0f, mesh %s, bounds %.0f..%.0f %.0f..%.0f %.0f..%.0f, comp visible %d, actor hidden %d, los %d, rendered %d (comp %d), %s",
               n + 1, pick[n].first ? "out of view" : "IN VIEW", a.x, a.y, a.z, hypot(a.x - cam.x, a.y - cam.y) / 100, c.z,
               m ? objName(m).c_str() : "NONE", bmin.x, bmax.x, bmin.y, bmax.y, bmin.z, bmax.z, vis, hid, los, rend, crend,
               w.idle ? "idle" : "walking");
    }
}

// BlueprintModifyCamera: every camera modifier, every frame (boats.cpp's water lamps use the same event); once per frame.
static int onCam(uintptr_t mod, uintptr_t, void* parms, void*) {
    static double last; static bool busy;
    double t = now_s();
    if (busy || t - last < 0.002 || !H) return 0;
    last = t; busy = true;
    LARGE_INTEGER a, b, f; QueryPerformanceCounter(&a);
    __try {
        uintptr_t cm = get<uintptr_t>(mod + oCamOwner);
        if (cm) {
            V3 cam; memcpy(&cam, (uint8_t*)parms + pLoc, 24);
            double rot[3]; memcpy(rot, (uint8_t*)parms + pRot, 24);
            float dt = 0; memcpy(&dt, (uint8_t*)parms + pDT, 4);
            if (!(dt > 0) || dt > 0.1f) dt = 0.016f;
            frame(cm, cam, rot[0], rot[1], dt);
            diag(cam, rot[0], rot[1]);
        }
    } __except (ownFaultOnly(GetExceptionCode(), GetExceptionInformation())) {
        MT_LOG("crowd: a fault in the crowd tick -- off for this session"); H = nullptr;
    }
    QueryPerformanceCounter(&b); QueryPerformanceFrequency(&f);
    g_us += (b.QuadPart - a.QuadPart) * 1e6 / f.QuadPart; g_frames++;
    if (t - g_statAt > 60) {
        if (g_frames && InterlockedCompareExchange(&g_active, 0, 0)) {
            int act = 0; for (auto& w : W) act += w.on;
            MT_LOG("crowd: %d walking (target %d at %.1f h, %zu walk points in %.0f m), %zu actors; our tick %.0f us/frame, %.1f transform calls/frame",
                   act, g_target, g_hour, g_near.size() + g_nearPark.size(), kRadius / 100, W.size(), g_us / g_frames, (double)g_calls / g_frames);
        }
        g_statAt = t; g_us = 0; g_frames = 0; g_calls = 0;
    }
    busy = false;
    return 0;
}

static bool loadFile() {
    std::wstring path = gameDir() + L"plugins\\mangalia_walk.bin";
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) { MT_LOG("crowd: no plugins\\mangalia_walk.bin -- no pedestrians"); return false; }
    DWORD n = GetFileSize(h, nullptr), got = 0;
    g_file.resize(n);
    BOOL r = ReadFile(h, g_file.data(), n, &got, nullptr);
    CloseHandle(h);
    if (!r || got != n || n < sizeof(Hdr)) return false;
    const Hdr* hd = (const Hdr*)g_file.data();
    size_t need = sizeof(Hdr) + sizeof(Node) * (size_t)hd->nNodes + 8ull * hd->nAdj + 48ull * hd->nLights + 4ull * (hd->gw * hd->gh + 1) + 4ull * hd->nNodes;
    if (memcmp(hd->magic, "MWLK", 4) || hd->ver != 2 || need != n) { MT_LOG("crowd: mangalia_walk.bin is not version 2 or is damaged (%u bytes, %zu expected)", n, need); return false; }
    const uint8_t* p = g_file.data() + sizeof(Hdr);
    N = (const Node*)p; p += sizeof(Node) * (size_t)hd->nNodes;
    A = (const Adj*)p; p += 8ull * hd->nAdj;
    LR = (const LightRec*)p; p += 48ull * hd->nLights;
    CS = (const uint32_t*)p; p += 4ull * (hd->gw * hd->gh + 1);
    CN = (const uint32_t*)p;
    double km = 0; uint32_t walk = 0;
    for (uint32_t i = 0; i < hd->nNodes; i++) {
        if (N[i].kind & 1) continue;
        walk++;
        for (uint32_t k = 0; k < N[i].deg; k++) { const Node& o = N[A[N[i].first + k].to]; if (!(o.kind & 1)) km += hypot(o.x - N[i].x, o.y - N[i].y); }
        if (N[i].first + N[i].deg > hd->nAdj) return false;
    }
    for (uint32_t k = 0; k < hd->nAdj; k++) if (A[k].to >= hd->nNodes || A[k].light >= (int)hd->nLights) return false;
    if (walk) kSpacingKm = km / 2 / 100000.0 / walk;
    H = hd;
    MT_LOG("crowd: walk graph %u nodes, %u links, %u traffic lights, %.0f km of walk line", hd->nNodes, hd->nAdj / 2, hd->nLights, km / 2 / 100000.0);
    return true;
}

static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    if (!loadFile()) return 0;
    cActor = api->find_object("Class", "Actor", "/Script/Engine");
    cCapsule = api->find_object("Class", "CapsuleComponent", "/Script/Engine");
    cSkel = api->find_object("Class", "SkeletalMeshComponent", "/Script/Engine");
    cVeh = api->find_object("Class", "MTVehicle", "/Script/MotorTown");
    cChar = api->find_object("Class", "Character", "/Script/Engine");
    cTLComp = api->find_object("Class", "MTTrafficLightComponent", "/Script/MotorTown");
    cMod = api->find_object("Class", "CameraModifier", "/Script/Engine");
    uintptr_t cCamMgr = api->find_object("Class", "PlayerCameraManager", "/Script/Engine");
    uintptr_t cScene = api->find_object("Class", "SceneComponent", "/Script/Engine");
    uintptr_t cSkinned = api->find_object("Class", "SkinnedMeshComponent", "/Script/Engine");
    fModCam = fnOf("BlueprintModifyCamera", "CameraModifier");
    fAddComp = fnOf("AddComponentByClass", "Actor");
    fCapSize = fnOf("SetCapsuleSize", "CapsuleComponent");
    fColEn = fnOf("SetCollisionEnabled", "PrimitiveComponent");
    fColAll = fnOf("SetCollisionResponseToAllChannels", "PrimitiveComponent");
    fColCh = fnOf("SetCollisionResponseToChannel", "PrimitiveComponent");
    fColObj = fnOf("SetCollisionObjectType", "PrimitiveComponent");
    fSetSkel = fnOf("SetSkeletalMeshAsset", "SkeletalMeshComponent");
    fPlay = fnOf("PlayAnimation", "SkeletalMeshComponent");
    fSetLR = fnOf("K2_SetActorLocationAndRotation", "Actor");
    fHidden = fnOf("SetActorHiddenInGame", "Actor");
    fTickEn = fnOf("SetComponentTickEnabled", "ActorComponent");
    fShadow = fnOf("SetCastShadow", "PrimitiveComponent");
    fComps = fnOf("K2_GetComponentsByClass", "Actor");
    fGetPawn = fnOf("K2_GetPawn", "Controller");
    fCompLoc = fnOf("K2_GetComponentLocation", "SceneComponent");
    fGetSkel = fnOf("GetSkeletalMeshAsset", "SkeletalMeshComponent");
    fIsVis = fnOf("IsVisible", "SceneComponent");
    fRendered = fnOf("WasRecentlyRendered", "Actor");
    fCompRendered = fnOf("WasRecentlyRendered", "PrimitiveComponent");
    fTrace = fnOf("LineTraceSingle", "KismetSystemLibrary");
    fLocalBounds = fnOf("GetLocalBounds", "SceneComponent");
    kslCDO = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    fFinishAdd = fnOf("FinishAddComponent", "Actor");
    fCullDist = fnOf("SetCullDistance", "PrimitiveComponent");
    fTod = fnOf("GetTimeOfDay", "MTBlueprintLibrary");
    fSimPhys = fnOf("SetSimulatePhysics", "PrimitiveComponent");
    fLinVel = fnOf("SetAllPhysicsLinearVelocity", "PrimitiveComponent");
    fAngVel = fnOf("SetAllPhysicsAngularVelocityInDegrees", "PrimitiveComponent");
    fDestroy = fnOf("K2_DestroyActor", "Actor");
    fSockT = fnOf("GetSocketTransform", "SceneComponent");
    fSockL = fnOf("GetSocketLocation", "SceneComponent");
    fBoneName = fnOf("GetBoneName", "SkinnedMeshComponent");
    fSetRelLoc = fnOf("K2_SetRelativeLocation", "SceneComponent");
    fSetRelScale = fnOf("SetRelativeScale3D", "SceneComponent");
    fAttach = fnOf("K2_AttachToComponent", "SceneComponent");
    fSetRelLR = fnOf("K2_SetRelativeLocationAndRotation", "SceneComponent");
    fSetPos = fnOf("SetPosition", "SkeletalMeshComponent");
    { int i = api->name_index("head"); if (i > 0) g_headName = (uint32_t)i; i = api->name_index("Pelvis"); if (i > 0) g_pelvisName = (uint32_t)i; }
    todCDO = api->find_object("MTBlueprintLibrary", "Default__MTBlueprintLibrary", "/Script/MotorTown");
    // the shared loaders of boater_town.cpp: its own thread sets the same values; a crowd that starts first sets them here
    if (!fBegin) fBegin = fnOf("BeginDeferredActorSpawnFromClass", "GameplayStatics");
    if (!fFinish) fFinish = fnOf("FinishSpawningActor", "GameplayStatics");
    if (!gameplayCDO) gameplayCDO = api->find_object("GameplayStatics", "Default__GameplayStatics", "/Script/Engine");
    if (!systemCDO) systemCDO = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    if (!fPath) fPath = fnOf("MakeSoftObjectPath", "KismetSystemLibrary");
    if (!fRef) fRef = fnOf("Conv_SoftObjPathToSoftObjRef", "KismetSystemLibrary");
    if (!fLoad) fLoad = fnOf("LoadAsset_Blocking", "KismetSystemLibrary");
    if (cMod) oCamOwner = off(cMod, "CameraOwner");
    if (cCamMgr) oPCOwner = off(cCamMgr, "PCOwner");
    if (cActor) { oRoot = off(cActor, "RootComponent"); bHidOff = boolField(cActor, "bHidden", bHidMask); }
    if (cScene) { oRelLoc = off(cScene, "RelativeLocation"); oRelRot = off(cScene, "RelativeRotation"); }
    if (cTLComp) oLightState = off(cTLComp, "LightState");
    if (cSkel) oAnimRate = off(cSkel, "GlobalAnimRateScale");
    if (cSkinned) {
        oVisTick = off(cSkinned, "VisibilityBasedAnimTickOption");
        bUroOff = boolField(cSkinned, "bEnableUpdateRateOptimizations", bUroMask);
        bFixOff = boolField(cSkinned, "bComponentUseFixedSkelBounds", bFixMask);
    }
    if (fModCam) { pDT = off(fModCam, "DeltaTime"); pLoc = off(fModCam, "ViewLocation"); pRot = off(fModCam, "ViewRotation"); }
    uintptr_t need[] = {cActor, cCapsule, cSkel, cVeh, cChar, cMod, fModCam, fAddComp, fCapSize, fColEn, fColAll, fColCh, fColObj, fSetSkel, fPlay,
                        fSetLR, fHidden, fTickEn, fComps, fGetPawn, fBegin, fFinish, gameplayCDO, systemCDO, fPath, fRef, fLoad};
    bool good = oCamOwner >= 0 && oPCOwner >= 0 && oRoot >= 0 && oRelLoc >= 0 && pDT >= 0 && pLoc >= 0 && pRot >= 0;
    for (uintptr_t p : need) good = good && p;
    if (!good) { MT_LOG("crowd: FAILED -- functions or fields not found, no pedestrians"); H = nullptr; return 0; }
    MT_LOG("crowd: ready -- up to %d walkers within %.0f m; anim tick option %s, URO %s, fixed bounds %s, light state %s, deferred mesh %s, cull distance %s",
           kMax, kRadius / 100, oVisTick >= 0 ? "set" : "MISSING", bUroOff >= 0 ? "on" : "not found", bFixOff >= 0 ? "OFF (pose bounds)" : "not found",
           oLightState >= 0 ? "read" : "MISSING (gap rule everywhere)", fFinishAdd ? "yes" : "NO", fCullDist ? "0" : "not found");
    if (oLightState < 0) cTLComp = 0;
    MT_LOG("crowd: ragdoll %s (simulate %s, velocity %s, destroy %s), hit above %.0f km/h; size probe %s", kRagdoll ? "on" : "off (ini)",
           fSimPhys ? "yes" : "MISSING", fLinVel ? "yes" : "MISSING", fDestroy ? "yes" : "MISSING", kHitSpeed * 0.036,
           fSockT && fSetRelLoc && fSetRelScale ? "ready" : "MISSING");
    MT_LOG("crowd: get-up %s (attach %s, relative transform %s, clip position %s), after %.0f s (%.0f s above %.0f km/h), never down past %.0f s",
           kGetUp ? "on" : "off (ini)", fAttach ? "yes" : "MISSING", fSetRelLR ? "yes" : "MISSING", fSetPos ? "yes" : "MISSING", kGetUpSecs, kHardDown, kHardKmh, kMaxDown);
    if (!fDestroy) kRagdoll = 0;   // without destroy a ragdolled walker could never be cleared
    static const char* names[] = {"BlueprintModifyCamera"};
    while (!api->watch_functions(names, 1, onCam, nullptr)) { if (api->stopping()) return 0; Sleep(1000); }
    // vehicles and light poles, every 2 s while the camera is in the city (a read-only walk over the objects; 26 Dec: each class
    // is judged once a minute, not each of ~780k objects every second)
    std::unordered_map<uintptr_t, char> kind; int walks = 0;
    for (;;) {
        if (api->stopping()) return 0;
        Sleep(2000);
        if (!InterlockedCompareExchange(&g_active, 0, 0) || !H) continue;
        if (walks++ % 30 == 0) kind.clear();   // a class address can be reused after a garbage collection
        std::vector<uintptr_t> vs, ps;
        for (int i = 0, n = api->num_objects(); i < n; i++) {
            uintptr_t o = api->object(i);
            if (!o) continue;
            uintptr_t c = classOf(o);
            auto k = kind.find(c);
            if (k == kind.end()) k = kind.emplace(c, api->is_a(c, cVeh) ? 1 : cTLComp && objName(c).find("TrafficLightModular") != std::string::npos ? 2 : 0).first;
            if (!k->second || isCDO(o)) continue;
            if (k->second == 1) { V3 p = locOf(o); if (fabs(p.x - H->ox) < 600000 && fabs(p.y - H->oy) < 600000) vs.push_back(o); }
            else if (H->nLights) ps.push_back(o);
        }
        std::lock_guard<std::mutex> g(g_lock);
        g_vehs.swap(vs); g_poles.swap(ps);
    }
}

static void start() {
    if (onServer()) return;                                   // decoration: a dedicated server has no one to show it to
    if (iniInt(INI, L"Crowd", L"Disabled", 0)) return;
    kMax = (std::min)(200, iniInt(INI, L"Crowd", L"MaxWalkers", 48));
    // at least 160 m (user, 23 Dec: walkers must show to ~150 m; the shipped ini still says 140)
    kRadius = 100 * (std::max)(160.0, iniNum(INI, L"Crowd", L"Radius", 170));
    kDensity = iniNum(INI, L"Crowd", L"DensityScale", 1);
    kCollide = iniInt(INI, L"Crowd", L"Collide", 6);
    kFixed = iniInt(INI, L"Crowd", L"FixedBounds", 0);
    kRagdoll = iniInt(INI, L"Crowd", L"Ragdoll", 1);
    kHitSpeed = (std::max)(1.0, iniNum(INI, L"Crowd", L"HitKmh", 9)) / 0.036;
    kRagSecs = (std::max)(1.0, iniNum(INI, L"Crowd", L"RagdollSeconds", 8));
    kGetUp = iniInt(INI, L"Crowd", L"GetUp", 1);
    kGetUpSecs = (std::max)(1.0, iniNum(INI, L"Crowd", L"GetUpSeconds", 4));
    kHardKmh = iniNum(INI, L"Crowd", L"HardKmh", 50);
    kHardDown = (std::max)(1.0, iniNum(INI, L"Crowd", L"HardDownSeconds", 14));
    kStill = iniNum(INI, L"Crowd", L"StillSeconds", 1);
    kMaxDown = (std::max)(5.0, iniNum(INI, L"Crowd", L"MaxDownSeconds", 30));
    kGetUpFrom = iniNum(INI, L"Crowd", L"GetUpFrom", 0.9);
    kGetUpTime = iniNum(INI, L"Crowd", L"GetUpTime", 1.3);
    kDaze = iniNum(INI, L"Crowd", L"DazedSeconds", 1.5);
    { std::wstring a = iniGet(INI, L"Crowd", L"GetUpAnim"); if (!a.empty()) kGetUpAnim = a == L"none" ? L"" : a; }
    kAnimSpeed = (std::max)(10.0, iniNum(INI, L"Crowd", L"WalkAnimSpeed", 150));
    kMeshYaw = iniNum(INI, L"Crowd", L"MeshYaw", -90);
    kMeshZ = iniNum(INI, L"Crowd", L"MeshZ", -90);
    std::wstring m = iniGet(INI, L"Crowd", L"Meshes");
    if (!m.empty()) {
        kMeshes.clear();
        size_t a = 0;
        for (size_t b; (b = m.find(L'|', a)) != std::wstring::npos || a < m.size(); a = b + 1) {
            if (b == std::wstring::npos) b = m.size();
            if (b > a) kMeshes.push_back(m.substr(a, b - a));
        }
    }
    if (kMax <= 0 || kMeshes.empty()) return;
    CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr));
}

}  // namespace crowd
