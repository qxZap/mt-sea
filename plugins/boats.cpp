// Boats -- vehicles that float and are driven on water, as plugins\mt_plugin_Boats.dll.
//
// The user, 2026-11-11: drivable tugboats on the Arini map (Daza Harbor), later ferries and container ships doing
// cargo runs between ports. A boat here is an ordinary MTVehicle; on water this plugin is its hull and its propeller:
//   buoyancy   six points under the hull (mesh bounds: 3 along, 2 across), each lifted by how deep it sits under the
//              real water surface (the WaterBody the game already lists on the vehicle, so lakes and rivers work)
//   drag       little forwards, a lot sideways (the keel), a lot up and down, and on every rotation
//   propeller  Throttle pushes, the gear picks ahead or astern (same thrust both ways), at the stern below the waterline; no brake
//   rudder     Steer pushes the stern sideways, with some bite even at rest (a tug's prop wash)
// Only boats are touched: vehicles whose class name holds a word from [Boats] Vehicles, plus any vehicle switched to
// boat mode with Ctrl+F<Hotkey> while driving it (for trying the handling on any car). Nothing else is looked at, so
// unlike the shelved Water Physics plugin this costs nothing away from boats.
//
// Settings: plugins\boats.ini, [General] Disabled; [Boats] Vehicles ("|"-separated, case-insensitive), Hotkey (8),
// Buoyancy (3.5: lift of a fully sunk hull, in its own weights; 3.5 floats it with 29% under), Righting (2, rad/s2 of
// pull back upright), Thrust (0.45, in g), Reverse (0.5 of Thrust), Rudder (0.15, in g), DragForward (0.25/s),
// DragSide (2.5/s), DragUp (2/s), DragTurn (1.5/s), DragTilt (4/s, roll and pitch), Swell (90 cm of our own waves, only when the ocean has no wave list to follow; 0 = flat), WaveScale (1: the game's own waves, as drawn).
// LightsFollowEngine (1: a boat's lights go on with its engine and off with it), HeadlightBoost (3x the low beams),
// IdleShare (0.3: the plugin holds a running boat engine at least at this share of its rev limit; 0 = off),
// BuoyancyScale (0.765, on every boat's own buoyancy), FullRevShare (0.65: the share of the rev limit counted as full
// propeller push), DampRatio (0.7: heave and pitch damping at least this share of critical for the hull's size).
// WaveRide (0.7: share of the wave bumps bridged at full speed), PlaneLift (0.35: dynamic lift at full speed, in weights),
// LandDamp (1.5: extra heave damping falling into the water).
// Squat (3.5: bow lift under throttle, grows with speed, shrinks with mass; 0 = off), PropRoll (0.8: lean to starboard
// under throttle ahead, to port astern); both also per class in [Boats.<class>].
// Keys in a boat: Ctrl+PageDown ballasts it lower in the water (5% steps, the deck stays above it), Ctrl+PageUp raises it.
//
// shortcut: impulses once a frame on the game thread, like Water Physics; physics substeps between get none. Move to
// a physics callback if heavy hulls bob.
// shortcut: single player / host, wherever the vehicle is simulated. Other players see the host's result.
// shortcut: hull = the root mesh's bounds box; a hull shape of its own when a real boat asset exists.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <random>
#include <deque>           // spawn_grid.hpp is included inside namespace boats: its std headers come first
#include <unordered_set>
#include <utility>
#include <map>
#include <set>
#include <unordered_map>
#include <mutex>
#include <string>
#include <vector>
#include "../include/mt_plugin.hpp"
#include "boat_sync.hpp"   // 28 Dec 2026: levers and the swallowing creature between players, over bt_net
#include "../include/typing.hpp"   // keys rest while the player types in the chat
#include "soft_load.hpp"   // 26 Dec 2026: never a blocking load after a teleport (the 00:49 freeze)
#include "nan_guard.hpp"
#include "ship_helm_math.hpp"   // 29 Dec 2026: the throttle lever (ship_helm.hpp)
#include <psapi.h>
#include "sea_waves.hpp"
#include "sea_life_v2.hpp"
#include "f_look.hpp"     // 29 Dec 2026: which of our F units the player looks at (deck_ui.hpp)
#include "sub_dash.hpp"   // 23 Nov 2026: the submersible's depth gauge + valuables radar (QX_SubDash)

// The boats half of the Sea plugin (2026-11-15: one DLL with the Swim half -- see swim.cpp).
namespace boats {

using namespace mt;

static const wchar_t* INI = L"boats.ini";
struct Vec { double x, y, z; };
static Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static Vec operator*(Vec a, double k) { return {a.x * k, a.y * k, a.z * k}; }
static double dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
// 23 Dec 2026: zero by default. A Ref member nobody set (swallow Hunter::rpc/prey, Remote::pawn/sub) held stack garbage,
// so preyOf() saw a "client's" diver that was never alive and every Leviathan/shark left at once ("no prey").
struct Ref { int idx = -1; uintptr_t o = 0; };
static bool sameRefs(const std::vector<Ref>& a, const std::vector<Ref>& b) { return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const Ref& x, const Ref& y) { return x.idx == y.idx && x.o == y.o; }); }
// 24 Nov 2026: a destroyed actor stays in the object array until GC (up to a minute), flagged RF_MirroredGarbage; the
// boat code kept pushing, re-massing and waking a vehicle the game had just despawned. Garbage is not alive.
static bool alive(const Ref& r) { return r.o && api->object(r.idx) == r.o && !(get<uint32_t>(r.o + L().obj_flags) & 0x40000000u); }
// tug2 r5 (25 Dec 2026, the user: a rented dealer superyacht vanished while driven, "but left a massive gap on the water"):
// the 01:34:03 log -- EndPlay reason 3 (RemovedFromWorld) on the yacht 317 m from its dealer bay: the game spawns a dealer's
// vehicle into the bay's world-partition cell, and when that cell streams out the vehicle leaves the world (the rental
// ends, the driver is put out) while its UObject lives on ~45 s until the level is collected. alive() stayed true, so its
// dry boxes kept cutting the sea where it had been. An actor whose EndPlay ran is out of the world: no dry boxes, no water
// cutout, until a BeginPlay of the same object (never, in practice). Game thread writes, the tick thread reads.
static std::mutex outOfWorldLock;
static std::unordered_map<uintptr_t, int> outOfWorld;   // actor -> its object index when its EndPlay ran
static bool inWorld(const Ref& r) {
    if (!alive(r)) return false;
    std::lock_guard<std::mutex> g(outOfWorldLock);
    auto it = outOfWorld.find(r.o);
    return it == outOfWorld.end() || it->second != r.idx;
}
static uintptr_t fEndPlayFn, fBeginPlayFn;
static std::unordered_map<uintptr_t, struct BoatRun>& runsRef();   // the boats this plugin floats (below)
static int __cdecl onActorPlay(uintptr_t obj, uintptr_t fn, void* parms, void*) {
    if (!fEndPlayFn) { fEndPlayFn = api->find_object("Function", "ReceiveEndPlay", "Actor"); fBeginPlayFn = api->find_object("Function", "ReceiveBeginPlay", "Actor"); }
    if (!obj || !runsRef().count(obj)) return 0;   // only the boats we float
    const int idx = get<int>(obj + L().obj_index, -1);
    std::lock_guard<std::mutex> g(outOfWorldLock);
    if (fn == fBeginPlayFn) { outOfWorld.erase(obj); return 0; }
    if (outOfWorld.size() > 256) outOfWorld.clear();   // shortcut: a stale entry only matters for its own object index
    outOfWorld[obj] = idx;
    MT_LOG("water cutout: %s left the world (EndPlay reason %u: 0 destroyed, 1 level change, 3 removed from world, 4 quit) -- its dry boxes are dropped",
           objName(classOf(obj)).c_str(), parms ? *(uint8_t*)parms : 255);
    return 0;
}

static uintptr_t cOcean, cWaterBody, cWaterBodyComp, cPrim, cVeh, fLoc, fFwd, fRight, fUp, fVel, fRoot, fMass, fImpulse, fAngImp, fAngVel, fWake, fBodyComp, fSurface,
    fPawn, gameplayCDO, fIsSim;
static int oWater = -1, oThrottle = -1, oBrake = -1, oSteer = -1, oImpLoc = -1, oSimRet = -1, oSurfOut = -1, oSurfIncl = -1;
static bool kDebugKeys = false;   // the launch-point and ballast keys: off unless [Boats] DebugKeys=1
static double kTilt, kRight, kBuoy, kThrust, kReverse, kRudder, kFwd, kSide, kUp, kTurn, dt;
// 2026-11-12 test: "make everything slightly less buoyant"; small boats bobbed ("tip up, and then down"); at full
// throttle every boat engine settled near 65% of its rev limit, so the propeller never gave its rated push and the
// small boats topped out at half their speed.
static double kBuoyScale = 0.765, kFullRev = 0.65, kDampRatio = 0.95;
static std::vector<std::string> words;
// A class's identity beside its address, which another class gets after a GC
static uint64_t whoIs(uintptr_t o) { return get<uint64_t>(o + L().obj_name) * 1000003u ^ (uint64_t)(uint32_t)get<int>(o + L().obj_index, -1); }
static std::mutex lock;
static std::vector<Ref> listed;     // vehicles whose class names a boat
// 28 Nov 2026 (hot spot: owner_share walked 8,192 objects every 20 ms, ~400k a second, 1.1% of the game thread, to find
// the same boats this scan lists): a copy for it, under a lock of its own, so the game thread never waits on `lock`
static std::mutex listedCopyLock;
static std::vector<Ref> listedCopy;
extern "C" int SeaListedBoats(uintptr_t* out, int cap) {
    std::lock_guard<std::mutex> c(listedCopyLock);
    int n = 0;
    for (auto& r : listedCopy) { if (n >= cap) break; if (alive(r)) out[n++] = r.o; }
    return n;
}
static std::map<uintptr_t, int> marked;  // switched to boat mode by hand: vehicle -> object index
static Ref ctxVeh, oceanRef;  // oceanRef: the map's WaterBodyOcean, for boats the game lists no water for                  // any live vehicle: GetPlayerPawn needs an object in the world, not a default object
static volatile LONG queued, hotkey, netWant, haulWant;
// Submarines ([Boats.<class>] Submarine=1, 20 Nov 2026): Space held = rise, Ctrl held = dive, neither = hold the depth.
static volatile LONG subKeys;   // 0 none, 1 Space (up), 2 Ctrl (down) -- written by the key thread
static volatile LONG leverKeys;   // the throttle lever: 1 Shift (up), 2 Ctrl (down)
static volatile LONG subDrive;  // W 1, S 2, A 4, D 8: a submarine reads its drive keys itself (the game shuts a motor down
                                // under water, and a dead engine passes no throttle -- the user, 20 Nov: "it won't work underwater")
static LARGE_INTEGER last, hz;

// r15g (22 Dec 2026: since the 15 Dec exe update every hook at a fixed offset said "the game's code moved"): code is found
// by its bytes. findCode tries the known offsets first (cheap), then scans the exe's .text once for the pattern (-1 =
// any byte, for RIP-relative displacements and call targets), and takes it only if exactly one place matches (and the
// optional check on the candidate passes). The log says where each was found.
static bool codeMatch(uintptr_t a, const short* pat, size_t n) {
    for (size_t i = 0; i < n; i++) if (pat[i] >= 0 && *(const unsigned char*)(a + i) != (unsigned char)pat[i]) return false;
    return true;
}
static bool secRange(const char* nm, uintptr_t& lo, uintptr_t& hi) {
    const uintptr_t b = api->module_base();
    if (!b || *(const unsigned short*)b != 0x5A4D) return false;
    const uintptr_t nt = b + *(const int*)(b + 0x3C);
    const unsigned short nsec = *(const unsigned short*)(nt + 6), optSz = *(const unsigned short*)(nt + 20);
    const uintptr_t sec = nt + 24 + optSz;
    const size_t n = strlen(nm) + 1;   // the NUL too: ".text" must not match ".textbss"
    for (int i = 0; i < nsec; i++) {
        const uintptr_t h = sec + 40ull * i;
        if (!memcmp((const void*)h, nm, n)) { lo = b + *(const unsigned*)(h + 12); hi = lo + *(const unsigned*)(h + 8); return true; }
    }
    return false;
}
static bool textRange(uintptr_t& lo, uintptr_t& hi) { return secRange(".text", lo, hi); }
static uintptr_t spawnCheckFn();
static void propThrash(double& sprayT, double& foamT, Vec at, Vec r, double halfBeam, double k);   // tug2 r7: below, with the sprays
static uintptr_t findCode(const char* what, std::initializer_list<uintptr_t> hints, std::initializer_list<short> patL, bool (*check)(uintptr_t) = nullptr) {
    const std::vector<short> pat(patL);
    const uintptr_t b = api->module_base();
    uintptr_t lo = 0, hi = 0;
    if (!textRange(lo, hi)) return 0;
    for (uintptr_t h : hints) {
        const uintptr_t a = b + h;
        if (a >= lo && a + pat.size() < hi && codeMatch(a, pat.data(), pat.size()) && (!check || check(a))) return a;
    }
    uintptr_t found = 0; int n = 0;
    const unsigned char first = (unsigned char)pat[0];
    for (const unsigned char* q = (const unsigned char*)lo; q + pat.size() < (const unsigned char*)hi; q++) {
        q = (const unsigned char*)memchr(q, first, (size_t)((const unsigned char*)hi - pat.size() - q));
        if (!q) break;
        if (codeMatch((uintptr_t)q, pat.data(), pat.size()) && (!check || check((uintptr_t)q))) { found = (uintptr_t)q; if (++n > 1) break; }
    }
    if (n == 1) MT_LOG("code: %s found by its bytes at exe+0x%llx", what, (unsigned long long)(found - b));
    else MT_LOG("code: %s %s", what, n ? "matches more than one place -- left alone" : "not found");
    return n == 1 ? found : 0;
}
// FMemory::Free (exe 0x167a0b0 on 1146, 0x167b050 since 15 Dec; found by its bytes). An array the engine hands back through ProcessEvent (a
// K2_GetComponentsByClass or GetAttachedActors result) is the caller's to free; until 27 Nov 2026 none was, a block per
// scan. The parameter structs below free theirs when they go out of scope. Not found: they leak, as before.
static void (*gameFreeFn)(void*);
static void gameFree(uintptr_t p) { if (p && gameFreeFn) gameFreeFn((void*)p); }
struct CompsParm { uintptr_t cls; uintptr_t data; int num, max; ~CompsParm() { gameFree(data); } };
struct AttachedParm { uintptr_t data; int num, max; bool reset, recurse; ~AttachedParm() { gameFree(data); } };
static void findGameFree() {
    uintptr_t fn = findCode("FMemory::Free", {0x167b050, 0x167a0b0},
                            {0x48, 0x85, 0xC9, 0x74, 0x2E, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x48, 0x8B, 0x0D, -1, -1, -1, -1, 0x48, 0x85, 0xC9, 0x75});
    if (fn) gameFreeFn = (void (*)(void*))fn;
    MT_LOG("engine arrays: %s", gameFreeFn ? "freed after each scan" : "FMemory::Free not found (the game's code moved) -- scans leak a little");
}
static std::string lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
static Vec vec(uintptr_t o, uintptr_t fn) { Vec v{}; api->process_event(o, fn, &v); return v; }
// 25 Nov 2026 (the four crashes): the game rebuilds a boat's bodies when the driver leaves it, and Chaos is still solving
// with the old shapes; a write to that body in the same moment is a write into a body that is going away. The boat being
// sailed is kept here so that every write this plugin makes to a boat's physics can be held back while the game rebuilds.
static uintptr_t gSailing = 0;
static void engineKeepMark(uintptr_t eng, bool keep);   // r14: the stall detour's list (below, with hookEngineStall)
static void clutchFreeMark(uintptr_t veh);              // r15: the clutch detour's list (below, with hookEngineClutch)
static void crankMark(uintptr_t veh);                   // r15b: the starter detour's list (below, with hookStarterKey)
static unsigned char clutchFree(uintptr_t veh);
static unsigned char engineKeep(uintptr_t eng);
static bool gEngLayout = false;   // r15b: both engine detours matched build 1146's bytes, so its raw offsets hold
static bool kEngDiag = false;     // r15b: [Boats] EngineDiag -- the engine's raw state once a second while the local player drives
static double kAwakeM = 1500;     // r15c: [Boats] AwakeMeters -- owned boats this near a player are never frozen by the game's vehicle LOD
static void boatAwakeMark(uintptr_t veh);
static double kShipAwakeM = 5000, kDrawPerM = 60, kDrawMinM = 800, kDrawMaxM = 8000;   // r15d
static void boatDrawDistance(uintptr_t v, double lenCm);
static void clutchSet(uintptr_t veh, float c);
static uintptr_t gLocalPawn = 0;   // r2: what the local player drives or is (the tick's player check, 10 a second)
static bool kKeySteer = true;      // r2: [Boats] KeySteer -- a locally driven boat steers from A/D (and the arrows) itself
static bool kKeepAlive = true;     // r5: [Boats] EngineKeepAlive -- an engine that stalls in gear on the water is restarted at once
static bool kHideFlatWater = true; // r6: [Boats] HideFlatWater -- surface boats on the sea are listed in no water body for the game
static bool kFreeEngine = false;   // r13 (r14: off by default, the stall is patched at the source): [Boats] FreeEngine -- the clutch stays open on the water (the engine never dragged down)
static bool kClutchSlip = false;   // r11: [Boats] ClutchSlip -- the clutch opens while the revs sag in gear on the water (r12: off, the user found it janky)
static int oClutch = -1;           // r11: MTVehicle.Clutch
static bool kOceanIgnoresVehicles = true;   // r12: [Boats] OceanIgnoresVehicles
static bool quietFor(uintptr_t v);
static void quietBoat(uintptr_t v);   // the boat bookkeeping below owns it
static void impulse(uintptr_t root, Vec force, Vec at) {
    if (quietFor(gSailing)) return;
    unsigned char p[0x60] = {0};
    Vec i = force * dt;
    if (!nanguard::okD("impulse", &i.x, 3, 1e13) || !nanguard::okD("impulse point", &at.x, 3)) return;
    memcpy(p, &i, sizeof i);
    memcpy(p + oImpLoc, &at, sizeof at);
    api->process_event(root, fImpulse, p);
}
static void angImpulse(uintptr_t root, unsigned char* q) {
    if (quietFor(gSailing)) return;
    if (!nanguard::okD("angular impulse", (const double*)q, 3)) return;
    api->process_event(root, fAngImp, q);
}
struct RowBoat;
static bool rowSaysBoat(uintptr_t cls);
static bool isBoatClass(uintptr_t cls) {
    std::string n = lower(objName(cls));
    for (auto& w : words) if (!w.empty() && n.find(w) != std::string::npos) return true;
    return rowSaysBoat(cls);  // the "Boat" tag in its vehicle row
}
// Swell ([Boats] Swell, cm; 0 = off): the game's sea is flat to physics (its waves are only drawn), so a hull would only
// rock from its own driving. Three deep-water waves crossing at angles, each moving at its real speed for its length
// (w = sqrt(g k)): a long one that lifts and pitches, two shorter ones across it that roll. Same everywhere for the same
// time, so every boat on one stretch rides the same sea.
static double kSwell, now_s, gameLo = 1e18, gameHi = -1e18;
static double kWaveScale = 1, kWaveDrift = 1;   // drift: [Boats] WaveDrift
static double swell(double x, double y) {
    // the game's own waves, as drawn (2026-11-12) -- the same height model the swimmer floats on (2026-11-14), so a
    // small boat rides the same sea as a big one instead of only what its hull happens to touch
    if (!sea::list.empty()) return kWaveScale * sea::height(x, y);
    if (kSwell <= 0) return 0;
    // 2026-11-11, "they look glued": waves shorter than the hull cancel out along it, so a 25 m tug and a 132 m ship sat
    // still. A 90 m swell (7.6 s) moves the big ones; the short waves keep small boats busy.
    static const struct { double len, dir, share; } W[4] = {{9000, 0.2, 0.45}, {3200, 0.7, 0.3}, {1300, 1.25, 0.15}, {700, -0.9, 0.1}};
    double z = 0;
    for (auto& w : W) {
        double k = 2 * 3.14159265 / w.len, om = sqrt(980 * k);
        z += w.share * sin(k * (x * cos(w.dir) + y * sin(w.dir)) - om * now_s);
    }
    return kSwell * z;
}
// how fast our swell rises at a point, cm/s: what a floating hull's heave is damped against (2026-11-12: damping the
// hull's speed against still water made the light boats lag every wave -- 14..61% under at rest, the "flopping")
static double swellRate(double x, double y) {
    if (!sea::list.empty()) return kWaveScale * sea::rate(x, y);
    if (kSwell <= 0) return 0;
    static const struct { double len, dir, share; } W[4] = {{9000, 0.2, 0.45}, {3200, 0.7, 0.3}, {1300, 1.25, 0.15}, {700, -0.9, 0.1}};
    double r = 0;
    for (auto& w : W) {
        double k = 2 * 3.14159265 / w.len, om = sqrt(980 * k);
        r += w.share * -om * cos(k * (x * cos(w.dir) + y * sin(w.dir)) - om * now_s);
    }
    return kSwell * r;
}
// surface height under a point, from the vehicle's water body; false off the water
// The game's surface height, asked once a second per boat (2026-11-12: six ocean queries per boat per frame were the
// 8-12 ms game-thread stalls; the ocean answered the same flat -22374 every time). Our own swell goes on per column.
struct SurfCache { double z, t; bool ok; };
static std::unordered_map<uintptr_t, SurfCache> surfCache;
static bool surfaceAt(uintptr_t bodyComp, Vec at, double& z);
static bool cachedSurface(uintptr_t v, uintptr_t bodyComp, Vec at, Vec col, double& z) {
    SurfCache& c = surfCache[v];
    if (now_s - c.t > 1.0 || c.t == 0) {
        double raw;
        c.ok = surfaceAt(bodyComp, at, raw);
        if (c.ok) c.z = raw - swell(at.x, at.y);
        c.t = now_s;
    }
    if (!c.ok) return false;
    z = c.z + swell(col.x, col.y);
    return true;
}
static bool surfaceAt(uintptr_t bodyComp, Vec at, double& z) {
    unsigned char p[0x80] = {0};
    memcpy(p, &at, sizeof at);
    if (oSurfIncl >= 0) p[oSurfIncl] = 0;
    api->process_event(bodyComp, fSurface, p);
    Vec s; memcpy(&s, p + oSurfOut, sizeof s);
    if (s.x == 0 && s.y == 0 && s.z == 0) return false;
    z = s.z;
    // the drawn water, when we know it: the query answers the collision surface, which is above the mesh (2026-11-14)
    if (sea::base != 0 && fabs(sea::base - z) < 500.0) z = sea::base;
    gameLo = z < gameLo ? z : gameLo; gameHi = z > gameHi ? z : gameHi;
    z += swell(at.x, at.y);
    return true;
}

// ---- boat data in the vehicle row (tools/boat_physics.py writes it when the boat is built) ----
// VehicleRow.PartValues[EMTVehiclePartSlot::Invalid] -- a slot no part ever fills, so the game never reads it:
//   StringValues ["Boat"] (the tag), FloatValues [Buoyancy, Thrust, Reverse, Rudder, DragForward, DragSide, DragUp,
//   DragTurn, DragTilt, Righting], VectorValues [hull min, hull max]. Found by the row whose VehicleClass is the
//   vehicle's class, in the Vehicles composite's RowMap. Read once per class.
struct RowBoat { uint64_t who = 0; bool boat = false; double f[11] = {0}; int nf = 0; Vec lo{}, hi{}; bool hull = false; DWORD at = 0; int rows = -1;
                 std::vector<std::pair<Vec, Vec>> dry;    // dry interior boxes (VectorValues after the hull: min/max pairs)
                 std::string engineKey, turboKey; bool rowFound = false; uint64_t drive[2] = {0, 0}; };   // the row's factory engine (Parts[Engine]), "" = none listed
static std::unordered_map<uintptr_t, RowBoat> rowBoats;
static uintptr_t vehTable;
static int vehTableIdx = -1;
static bool tableAlive() { return vehTable && api->object(vehTableIdx) == vehTable; }
static int oRowMap = -1, oVClass = -1, oPV = -1, oPVF = -1, oPVS = -1, oPVV = -1, oRowParts = -1;
static bool sparseUsed(uintptr_t sparse, int i) {  // TSparseArray: Data(16), AllocationFlags: inline 4 words, secondary ptr, NumBits, MaxBits
    int maxBits = get<int>(sparse + 16 + 28);
    uintptr_t words = maxBits <= 128 ? sparse + 16 : get<uintptr_t>(sparse + 16 + 16);
    return words && (get<uint32_t>(words + 4ull * (i / 32)) >> (i % 32) & 1);
}
// 22 Nov 2026 d (user: "fix the damn tilting"): only the composite itself, by its FULL name (objName drops the number, so
// the parent Vehicles_1 would read as Vehicles). The biggest table loaded at start was taken before: in the four sessions
// that started before the composite (20, 21, 22 Nov: Vehicles_Trailers, _VehicleLabs, _Arini) no boat got its row, and all
// floated on the default tune, and on measured or ini boxes, until the game was restarted.
static bool findVehicleTable() {
    if (tableAlive()) return true;
    vehTable = 0;
    static DWORD tried;
    if (tried && GetTickCount() - tried < 5000) return false;  // a walk over every object, only until the composite is loaded
    tried = GetTickCount();
    uintptr_t cDT = api->find_object("Class", "DataTable", "/Script/Engine");
    uintptr_t sRow = api->find_object("ScriptStruct", "VehicleRow", "/Script/MotorTown");
    uintptr_t sPV = api->find_object("ScriptStruct", "MTVehicleRowPartValues", "/Script/MotorTown");
    if (!cDT || !sRow || !sPV) return false;
    int oRS = off(cDT, "RowStruct");
    oVClass = off(sRow, "VehicleClass"); oPV = off(sRow, "PartValues"); oRowParts = off(sRow, "Parts");
    oPVF = off(sPV, "FloatValues"); oPVS = off(sPV, "StringValues"); oPVV = off(sPV, "VectorValues");
    if (oRS < 0 || oVClass < 0 || oPV < 0 || oPVF < 0 || oPVS < 0 || oPVV < 0) return false;
    oRowMap = oRS + 8;  // UDataTable: RowStruct, then RowMap
    int best = 0;
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        uintptr_t o = api->object(i);
        if (!o || isCDO(o) || get<uintptr_t>(o + oRS) != sRow || !api->is_a(classOf(o), cDT)) continue;
        if (mt::fname(o + L().obj_name) != "Vehicles") continue;
        int rows = get<int>(o + oRowMap + 8);
        if (rows > best) { best = rows; vehTable = o; vehTableIdx = i; }  // the composite: every parent's rows
    }
    if (vehTable) MT_LOG("vehicle table %s: %d rows", objName(vehTable).c_str(), best);
    return vehTable != 0;
}
static std::string wideAt(uintptr_t fstr) {
    uintptr_t d = get<uintptr_t>(fstr); int n = get<int>(fstr + 8);
    std::string out;
    for (int i = 0; d && i < n && i < 64; i++) { wchar_t c = get<wchar_t>(d + 2ull * i); if (!c) break; out += (char)c; }
    return out;
}
static std::mutex rowLock;  // the class scan (plugin thread) and the tick (game thread) both ask
static RowBoat rowBoatOf(uintptr_t cls) {
    std::lock_guard<std::mutex> g(rowLock);
    auto it = rowBoats.find(cls);
    // a miss is asked again every 30 s (2026-11-20: the tanker was first seen before its row was there, and floated all
    // session on a 228 m box measured from its bounds -- stern up, bow under)
    if (it != rowBoats.end() && it->second.who == whoIs(cls)) {   // a miss is also asked again as soon as the composite has other rows (it fills as parents load)
        if (it->second.boat) return it->second;
        int rows = tableAlive() ? get<int>(vehTable + oRowMap + 8) : -1;
        if (rows == it->second.rows && GetTickCount() - it->second.at < 30000) return it->second;
    }
    RowBoat rb;
    rb.who = whoIs(cls);
    if (findVehicleTable()) {
        rb.rows = get<int>(vehTable + oRowMap + 8);
        std::string want = objName(cls);
        uintptr_t map = vehTable + oRowMap, data = get<uintptr_t>(map);
        int num = get<int>(map + 8);
        for (int i = 0; data && i < num; i++) {
            if (!sparseUsed(map, i)) continue;
            uintptr_t row = get<uintptr_t>(data + 24ull * i + 8);
            if (!row || name(get<uint32_t>(row + oVClass + 16)) != want) continue;  // FSoftObjectPtr: weak ptr, PackageName, AssetName
            rb.rowFound = true;
            if (oRowParts >= 0) {   // Parts: TMap<EMTVehiclePartSlot, FName>; element = slot (byte, padded) + FName at 4 + hash 8 = 20 bytes
                // shortcut: the 20-byte stride is the TSetElement layout, not read from reflection; a wrong guess finds no
                // engine slot, so the stock reference is never learned and thrust stays as before (factor 1)
                uintptr_t pm = row + oRowParts, pmd = get<uintptr_t>(pm);
                for (int j = 0, pn = get<int>(pm + 8); pmd && j < pn && j < 256; j++)
                    if (sparseUsed(pm, j)) {
                        const uint8_t sl = get<uint8_t>(pmd + 20ull * j);
                        if (sl == 2 || sl == 3) rb.drive[sl - 2] = get<uint64_t>(pmd + 20ull * j + 4);   // the row's engine and gearbox as FNames (fishing.hpp marineSwap)
                        if (sl == 2) rb.engineKey = mt::fname(pmd + 20ull * j + 4);        // 2 = Engine
                        else if (sl == 7) rb.turboKey = mt::fname(pmd + 20ull * j + 4);    // 7 = Turbocharger
                    }
            }
            uintptr_t pv = row + oPV, pd = get<uintptr_t>(pv);
            int pn = get<int>(pv + 8);
            for (int j = 0; pd && j < pn; j++) {
                if (!sparseUsed(pv, j)) continue;
                uintptr_t e = pd + 80ull * j;  // TSetElement<TPair<uint16 slot, FMTVehicleRowPartValues>>: 72 + hash 8
                if (get<uint16_t>(e) != 0) continue;  // EMTVehiclePartSlot::Invalid
                uintptr_t v = e + 8;
                uintptr_t sd = get<uintptr_t>(v + oPVS);
                for (int k = 0, sn = get<int>(v + oPVS + 8); sd && k < sn; k++) if (wideAt(sd + 16ull * k) == "Boat") rb.boat = true;
                if (!rb.boat) continue;
                uintptr_t fd = get<uintptr_t>(v + oPVF);
                rb.nf = get<int>(v + oPVF + 8); rb.nf = rb.nf > 11 ? 11 : rb.nf < 0 ? 0 : rb.nf;
                for (int k = 0; fd && k < rb.nf; k++) rb.f[k] = get<float>(fd + 4ull * k);
                uintptr_t vd = get<uintptr_t>(v + oPVV);
                if (vd && get<int>(v + oPVV + 8) >= 2) {
                    rb.lo = get<Vec>(vd); rb.hi = get<Vec>(vd + 24);
                    rb.hull = rb.hi.x > rb.lo.x && rb.hi.y > rb.lo.y && rb.hi.z > rb.lo.z;
                    for (int k = 2, vn = (std::min)(get<int>(v + oPVV + 8), 64); k + 1 < vn; k += 2)
                        rb.dry.push_back({get<Vec>(vd + 24ull * k), get<Vec>(vd + 24ull * (k + 1))});
                }
            }
            break;
        }
    }
    rb.at = GetTickCount();
    if (vehTable) rowBoats[cls] = rb;  // not found yet: ask again once the table has loaded
    if (rb.boat) {
        MT_LOG("boat class %s: physics from its vehicle row (%d values%s)", objName(cls).c_str(), rb.nf, rb.hull ? ", hull" : "");
        MT_LOG("boat class %s: buoyancy %.3g thrust %.3g reverse %.3g rudder %.3g drag fwd %.3g side %.3g up %.3g turn %.3g tilt %.3g righting %.3g%s",
               objName(cls).c_str(), rb.nf > 0 ? rb.f[0] : 0, rb.nf > 1 ? rb.f[1] : 0, rb.nf > 2 ? rb.f[2] : 0, rb.nf > 3 ? rb.f[3] : 0,
               rb.nf > 4 ? rb.f[4] : 0, rb.nf > 5 ? rb.f[5] : 0, rb.nf > 6 ? rb.f[6] : 0, rb.nf > 7 ? rb.f[7] : 0, rb.nf > 8 ? rb.f[8] : 0,
               rb.nf > 9 ? rb.f[9] : 0, rb.nf > 10 ? " (prop radius)" : "");
    }
    return rb;
}

static bool rowSaysBoat(uintptr_t cls) { return rowBoatOf(cls).boat; }

// Per-boat tuning: [Boats.<word>] (the class word that made it a boat) overrides any [Boats] value, so a 25 t tug and a
// floating car need not share one set. A key missing there falls back to [Boats].
struct Tune { double buoy, right, thrust, reverse, rudder, fwd, side, up, turn, tilt; bool hull = false; Vec lo{}, hi{}; double propR0 = 0, scale = 1; bool row = false; uint64_t who = 0; };
static std::unordered_map<uintptr_t, Tune> tunes;
static Tune tuneFor(uintptr_t cls) {
    auto it = tunes.find(cls);
    const uint64_t who = whoIs(cls);
    if (it != tunes.end() && it->second.who == who && (it->second.row || !rowBoatOf(cls).boat)) return it->second;  // the row turned up: rebuild
    Tune t{kBuoy, kRight, kThrust, kReverse, kRudder, kFwd, kSide, kUp, kTurn, kTilt};
    t.who = who;
    double thrustK = 1, rudderK = 1, rightK = 1, tiltK = 1, fwdK = 1;
    {   // [Boats.<Class>] BuoyancyScale: a per-boat multiplier that applies even over the row's values (2026-11-12: the
        // ship and the tug "so much under the sea level" after the global cut -> 1.1 each)
        std::string bare = objName(cls);
        if (bare.size() > 2 && bare.compare(bare.size() - 2, 2, "_C") == 0) bare.resize(bare.size() - 2);
        double k = iniNum(INI, (L"Boats." + std::wstring(bare.begin(), bare.end())).c_str(), L"BuoyancyScale", 1);
        if (k > 0) t.scale = k;
        // 28 Nov 2026 (the user: the yacht's engine is far too strong, it turns far too easily): ThrustScale and RudderScale,
        // multipliers that apply over the row's values too (the row's FloatValues otherwise win over the ini)
        thrustK = iniNum(INI, (L"Boats." + std::wstring(bare.begin(), bare.end())).c_str(), L"ThrustScale", 1);
        // waves3 (the user: the fishing boat is floppy): RightingScale and TiltDampScale, the same kind of multipliers
        rightK = iniNum(INI, (L"Boats." + std::wstring(bare.begin(), bare.end())).c_str(), L"RightingScale", 1);
        tiltK = iniNum(INI, (L"Boats." + std::wstring(bare.begin(), bare.end())).c_str(), L"TiltDampScale", 1);
        if (!(rightK > 0)) rightK = 1;
        if (!(tiltK > 0)) tiltK = 1;
        rudderK = iniNum(INI, (L"Boats." + std::wstring(bare.begin(), bare.end())).c_str(), L"RudderScale", 1);
        if (!(thrustK > 0)) thrustK = 1;
        if (!(rudderK > 0)) rudderK = 1;
        // boats5 (the user: the big ships "reach their speed slower, not that quick"): the row's DragForward wins over the
        // class's DragForward key, so forward drag gets a multiplier of its own. Top speed ~ thrust / drag, the time to reach
        // it ~ 1 / drag: thrust and drag down together keep the speed and stretch the run-up.
        fwdK = iniNum(INI, (L"Boats." + std::wstring(bare.begin(), bare.end())).c_str(), L"DragForwardScale", 1);
        if (!(fwdK > 0)) fwdK = 1;
    }
    RowBoat rb = rowBoatOf(cls);
    if (rb.boat) {
        double* dst[10] = {&t.buoy, &t.thrust, &t.reverse, &t.rudder, &t.fwd, &t.side, &t.up, &t.turn, &t.tilt, &t.right};
        for (int k = 0; k < rb.nf && k < 10; k++) if (rb.f[k] > 0) *dst[k] = rb.f[k];
        if (rb.nf > 10) t.propR0 = rb.f[10];  // FloatValues[10]: the stock propeller's radius, cm
        if (rb.hull) { t.hull = true; t.lo = rb.lo; t.hi = rb.hi; }
        t.row = true;
        t.thrust *= thrustK; t.rudder *= rudderK; t.right *= rightK; t.tilt *= tiltK; t.fwd *= fwdK;
        if (fwdK != 1) MT_LOG("boat class %s: forward drag x%.3f -> %.4f (ini over the row)", objName(cls).c_str(), fwdK, t.fwd);
        if (rightK != 1 || tiltK != 1) MT_LOG("boat class %s: righting x%.2f -> %.2f, tilt damping x%.2f -> %.2f (ini over the row)", objName(cls).c_str(), rightK, t.right, tiltK, t.tilt);
        if (thrustK != 1 || rudderK != 1) MT_LOG("boat class %s: thrust x%.2f -> %.3f, rudder x%.2f -> %.3f (ini over the row)", objName(cls).c_str(), thrustK, t.thrust, rudderK, t.rudder);
        tunes[cls] = t;
        return t;
    }
    std::string n = lower(objName(cls));
    std::string bare = objName(cls);
    if (bare.size() > 2 && bare.compare(bare.size() - 2, 2, "_C") == 0) bare.resize(bare.size() - 2);
    std::vector<std::string> keys = {bare};  // [Boats.<Class>] (boat_physics.py's ini output), then the class words
    for (auto& w : words) if (!w.empty() && n.find(w) != std::string::npos) keys.push_back(w);
    for (auto& w : keys) {
        std::wstring sec = L"Boats." + std::wstring(w.begin(), w.end());
        if (w == bare) {
            wchar_t probe[64] = {0};
            if (!GetPrivateProfileSectionW(sec.c_str(), probe, 64, iniPath(INI).c_str())) continue;  // no section for the class
        }
        auto rd = [&](const wchar_t* k, double& v) {
            wchar_t b[64] = {0};
            GetPrivateProfileStringW(sec.c_str(), k, L"", b, 64, iniPath(INI).c_str());
            if (b[0]) v = _wtof(b);
        };
        rd(L"Buoyancy", t.buoy); rd(L"Righting", t.right); rd(L"Thrust", t.thrust); rd(L"Reverse", t.reverse); rd(L"Rudder", t.rudder);
        rd(L"DragForward", t.fwd); rd(L"DragSide", t.side); rd(L"DragUp", t.up); rd(L"DragTurn", t.turn); rd(L"DragTilt", t.tilt);
        // Hull = xmin,xmax,ymin,ymax,zmin,zmax in the vehicle's own cm (bow +X): the box that floats, when the model's
        // bounds are not the hull (a tug's mast, a ship's bridge)
        wchar_t hb[160] = {0};
        GetPrivateProfileStringW(sec.c_str(), L"Hull", L"", hb, 160, iniPath(INI).c_str());
        double q[6];
        if (hb[0] && swscanf_s(hb, L"%lf,%lf,%lf,%lf,%lf,%lf", &q[0], &q[1], &q[2], &q[3], &q[4], &q[5]) == 6 && q[1] > q[0] && q[3] > q[2] && q[5] > q[4]) {
            t.hull = true; t.lo = {q[0], q[2], q[4]}; t.hi = {q[1], q[3], q[5]};
        }
        MT_LOG("boat class %s: tuning from [%ls]", objName(cls).c_str(), sec.c_str());
        break;
    }
    t.thrust *= thrustK; t.rudder *= rudderK; t.right *= rightK; t.tilt *= tiltK;
    tunes[cls] = t;
    return t;
}

// The hull box in the car's own frame, from its world bounds (GetActorBounds, colliding parts only) and its heading:
// a box of half-length a and half-width b turned by yaw t has world half-extents a|cos|+b|sin| and a|sin|+b|cos|.
// Solved once at a heading where that is well conditioned (not near 45 degrees); until then a guess from the smaller
// side. (2026-11-11: asking the root for its skeletal mesh asset crashed the game -- reflection calls only on objects
// whose class is checked.)
struct Hull { Vec c, e; bool ok = false, solved = false, given = false; int idx = -1; };
static std::unordered_map<uintptr_t, Hull> hulls;
static uintptr_t fBounds, fCompBounds, sysCDO;
static int oBOrg = -1, oBExt = -1;
static Hull hullOf(uintptr_t v, uintptr_t root, const Tune& T, Vec loc, Vec f, Vec r, Vec u) {
    Hull& h = hulls[v];
    int idx = get<int>(v + L().obj_index, -1);
    if (h.idx != idx) { h = Hull{}; h.idx = idx; }   // a new boat at a reused address
    if (T.hull) {   // a measured box gives way to a given one, and the ini's to the row's when that turns up
        Vec c = (T.lo + T.hi) * 0.5, e = (T.hi + T.lo * -1) * 0.5;
        if (h.given && c.x == h.c.x && c.y == h.c.y && c.z == h.c.z && e.x == h.e.x && e.y == h.e.y && e.z == h.e.z) return h;
        h.c = c; h.e = e;
        h.ok = h.solved = h.given = true;
        MT_LOG("boat %s: hull %.0f x %.0f x %.0f cm from %s, middle %.0f fore, %.0f up", objName(classOf(v)).c_str(),
               2 * e.x, 2 * e.y, 2 * e.z, T.row ? "its row" : "the ini", c.x, c.z);
        return h;
    }
    if (h.solved) return h;
    // the root body's own bounds: the actor's would count every primitive, get-in spheres included (2026-11-11: a
    // Spider measured 5.6 m tall that way, and floated on that)
    Vec org, ext;
    if (fCompBounds && sysCDO) {
        unsigned char b[0x48] = {0};
        memcpy(b, &root, 8);
        api->process_event(sysCDO, fCompBounds, b);
        memcpy(&org, b + 8, 24); memcpy(&ext, b + 32, 24);
    } else {
        unsigned char b[0x60] = {0};
        b[0] = 1;  // bOnlyCollidingComponents
        api->process_event(v, fBounds, b);
        memcpy(&org, b + oBOrg, 24); memcpy(&ext, b + oBExt, 24);
    }
    if (ext.x <= 10 || ext.y <= 10 || ext.z <= 10) return h;
    double c = fabs(f.x), sn = fabs(f.y), det = c * c - sn * sn;
    Vec d{org.x - loc.x, org.y - loc.y, org.z - loc.z};
    h.c = {dot(d, f), dot(d, r), dot(d, u)};
    if (fabs(det) > 0.3) {
        h.e = {(ext.x * c - ext.y * sn) / det, (ext.y * c - ext.x * sn) / det, ext.z};
        h.solved = h.e.x > 10 && h.e.y > 10;
    }
    if (!h.solved) { double m = (ext.x < ext.y ? ext.x : ext.y) / 1.2; h.e = {m * 1.6, m * 0.7, ext.z}; }
    h.ok = true;
    if (h.solved) MT_LOG("boat %s: hull %.0f x %.0f x %.0f cm measured from its bounds (no row or ini box yet), middle %.0f fore, %.0f up",
                         objName(classOf(v)).c_str(), 2 * h.e.x, 2 * h.e.y, 2 * h.e.z, h.c.x, h.c.z);
    return h;
}

static int oTrans = -1, oGear = -1, oGears = -1;
static int gearDir(uintptr_t v) {
    if (oTrans < 0 || oGear < 0 || oGears < 0) return 1;
    uintptr_t t = get<uintptr_t>(v + oTrans);
    if (!t) return 1;
    int i = get<int>(t + oGear);
    uintptr_t arr = get<uintptr_t>(t + oGears);
    int n = get<int>(t + oGears + 8);
    if (!arr || i < 0 || i >= n) return 1;
    float ratio = get<float>(arr + 24ull * i);  // MHTransmissionGear: GearRatio at 0, 24 bytes
    return ratio < 0 ? -1 : ratio == 0 ? 0 : 1;
}

// How hard the propeller turns, 0..1: the engine's revs over its rev limit, squared (a propeller's thrust goes with
// rpm^2). So a heavy marine diesel winds the boat up only as fast as it winds itself up, and idling in gear creeps.
// -1 when the engine cannot be read: the caller falls back to the throttle pedal.
static int oEngComp = -1, oRpmRet = -1, oEPRet = -1, oMaxRpm = -1;
static uintptr_t fGetRPM, fGetEP;
static std::unordered_map<uintptr_t, float> maxRpm;  // engine component -> its rev limit, read once
static std::unordered_map<uintptr_t, float> starterRpm;  // r15: engine component -> its StarterRPM, read with the limit
static int oStarterRpm = -1;
static double rpmNow(uintptr_t v, double* limit);
static double propShare(uintptr_t v) {
    if (oEngComp < 0 || oRpmRet < 0 || oEPRet < 0 || oMaxRpm < 0) return -1;
    uintptr_t e = get<uintptr_t>(v + oEngComp);
    if (!e) return -1;
    auto it = maxRpm.find(e);
    if (it == maxRpm.end()) {
        static unsigned char ep[0x1000];  // MTEngineProperty is 96 bytes; game thread only
        memset(ep, 0, sizeof ep);
        api->process_event(e, fGetEP, ep);
        float m; memcpy(&m, ep + oEPRet + oMaxRpm, 4);
        it = maxRpm.emplace(e, m).first;
        if (oStarterRpm >= 0) { float sr; memcpy(&sr, ep + oEPRet + oStarterRpm, 4); starterRpm[e] = sr; }
    }
    if (it->second <= 0) return -1;
    unsigned char r[0x10] = {0};
    api->process_event(e, fGetRPM, r);
    float rpm; memcpy(&rpm, r + oRpmRet, 4);
    double k = rpm / (it->second * (kFullRev > 0.1 ? kFullRev : 1));  // the revs an engine actually reaches flat out = full push
    k = k < 0 ? 0 : k > 1 ? 1 : k;
    return k * k;
}

// r15: the revs a crank must reach before the starter is let go: 0.6 of its StarterRPM, never over 0.15 of its limit (an
// engine that fires idles above that by itself; the idle governor holds it at IdleShare), at least 100.
static double crankRpm(uintptr_t v) {
    propShare(v);   // reads and caches the engine's limits
    const uintptr_t e = oEngComp >= 0 ? get<uintptr_t>(v + oEngComp) : 0;
    const auto m = maxRpm.find(e); const auto st = starterRpm.find(e);
    double k = m != maxRpm.end() && m->second > 0 ? 0.15 * m->second : 300;
    if (st != starterRpm.end() && st->second > 0 && 0.6 * st->second < k) k = 0.6 * st->second;
    return k < 100 ? 100 : k;
}
// r15b (21 Dec 2026, 21:21 log: the trawler "on" at 0/1600 with the starter held and the crank never turning): the engine's
// raw state, read from build 1146's code (capstone), once a second while the local player drives a boat. MTEngineComponent:
// +0x2A0 EngineData (null = no torque at all), +0x2EC starter, +0x2ED ignition, +0x2F0 throttle, +0x2F4 CurrentRPM,
// +0x2FC / +0x378 the two values the torque step compares with its cvars (the starter is cut when cvar A < +0x378, combustion
// when cvar A <= +0x2FC or any of the bytes +0x305/+0x31C/+0x368 is set), +0x340 the crank shaft (null = the revs are never
// updated; its +0x28 is the angular velocity, rpm = x 9.549). EngineData +0x30.. = MTEngineProperty (TorqueCurve, Inertia,
// StarterTorque, StarterRPM, MaxTorque, MaxRPM, Coulomb, Viscosity), +0x58 EngineType. MTVehicle +0x888 the transmission,
// its +0x18C the clutch the drivetrain uses (1 = open). Only with gEngLayout (both detours matched the bytes).
static void engDiag(uintptr_t v, bool drowned, double crank) {
    static std::unordered_map<uintptr_t, DWORD> said;
    DWORD& t = said[v];
    if (!kEngDiag || !gEngLayout || oEngComp < 0 || GetTickCount() - t < 1000) return;
    t = GetTickCount();
    const uintptr_t e = get<uintptr_t>(v + oEngComp);
    if (!e) { MT_LOG("engine diag %s: no engine component", objName(classOf(v)).c_str()); return; }
    auto rdP = [](uintptr_t a) { uintptr_t x = 0; api->read(a, &x, 8); return x; };
    auto rdF = [](uintptr_t a) { float x = -1; api->read(a, &x, 4); return x; };
    auto rdB = [](uintptr_t a) { unsigned char x = 255; api->read(a, &x, 1); return (int)x; };
    static int oTrans = cVeh ? off(cVeh, "TransmissionComponent") : -1;   // 0.7.21: by reflection (was +0x888)
    const uintptr_t data = rdP(e + 0x2A0), shaft = rdP(e + 0x340), trans = oTrans > 0 ? rdP(v + oTrans) : 0, base = api->module_base();
    double w = -1; if (shaft) api->read(shaft + 0x28, &w, 8);
    const uintptr_t cvA = 0, cvB = 0; (void)base;   // 0.7.21: the two cvar addresses were 0.7.20's; not re-found (diagnostic only)
    static int oHand = cVeh ? off(cVeh, "HandBrake") : -1;
    MT_LOG("engine diag %s: starter %d ign %d thr %.2f rpm %.1f (shaft %s w %.3f) | +2FC %.1f +378 %.1f cvarA %.1f cvarB %.1f/%.1f | "
           "+305 %d +31C %d (+328 %.1f) +368 %d +311 %d | data %s type %d curve %s inertia %.0f starterT %.0f starterRpm %.0f maxT %.0f maxRpm %.0f coulomb %.0f visc %.0f | "
           "clutch veh %.2f trans %.2f handbrake %.2f free %d keep %d | plugin cranking %d (needs %.0f)",
           objName(classOf(v)).c_str(), rdB(e + 0x2EC), rdB(e + 0x2ED), rdF(e + 0x2F0), rdF(e + 0x2F4), shaft ? "yes" : "NONE", w * 9.549,
           rdF(e + 0x2FC), rdF(e + 0x378), cvA ? rdF(cvA) : -1.f, cvB ? rdF(cvB) : -1.f, cvB ? rdF(cvB + 4) : -1.f,
           rdB(e + 0x305), rdB(e + 0x31C), rdF(e + 0x328), rdB(e + 0x368), rdB(e + 0x311),
           data ? "yes" : "NONE", data ? rdB(data + 0x58) : -1, data && rdP(data + 0x30) ? "yes" : "NONE",
           data ? rdF(data + 0x38) : -1.f, data ? rdF(data + 0x3C) : -1.f, data ? rdF(data + 0x40) : -1.f, data ? rdF(data + 0x44) : -1.f,
           data ? rdF(data + 0x48) : -1.f, data ? rdF(data + 0x4C) : -1.f, data ? rdF(data + 0x50) : -1.f,
           oClutch >= 0 ? get<float>(v + oClutch) : -1.f, trans ? rdF(trans + 0x18C) : -1.f, oHand >= 0 ? get<float>(v + oHand) : -1.f,
           (int)clutchFree(v), (int)engineKeep(e), drowned ? 1 : 0, crank);
}
static double rpmNow(uintptr_t v, double* limit) {
    *limit = 0;
    if (oEngComp < 0 || oRpmRet < 0) return -1;
    uintptr_t e = get<uintptr_t>(v + oEngComp);
    if (!e) return -1;
    auto it = maxRpm.find(e);
    if (it != maxRpm.end()) *limit = it->second;
    unsigned char r[0x10] = {0};
    api->process_event(e, fGetRPM, r);
    float rpm; memcpy(&rpm, r + oRpmRet, 4);
    return rpm;
}

// Ballast (2026-11-11, the user: "make the boat stand lower in the water, so you load and hop in easier"):
// Ctrl+PageDown floods it lower, Ctrl+PageUp pumps it out. A share of the hull's lift; never so low the deck goes under.
static std::unordered_map<uintptr_t, double> ballast;
static std::unordered_map<uintptr_t, double> subTank;   // a submarine's ballast tanks: -1 flooded (heavy) .. 0 trim .. +1 blown (light)
static std::unordered_map<uintptr_t, double> subHoldZ;  // the depth (world z, cm) a sub holds with no dive/rise key
static std::unordered_map<uintptr_t, double> subPitch;  // its dive planes' pitch target now, degrees (+ = nose up)
static double ballastOf(uintptr_t v) { auto it = ballast.find(v); return it == ballast.end() ? 1.0 : it->second; }
static double ballastMin(double buoy) { double m = 1.0 / (0.9 * buoy); return m < 0.6 ? 0.6 : m > 1 ? 1 : m; }  // 90% under at most

// Propellers are wheels (Arini's C0700_BoatProp, 2026-11-11) and a bigger one pushes harder. The wheel's physics
// radius comes from the wheel component's scale, not the part, so the fitted part's row name says the size:
// ...BoatProp 1.0, ...BoatPropLarge 1.25, ...BoatPropXL 1.5 (MTVehicle.Net_Parts, MTVehiclePart: Key at 8, 120 bytes).
static int oNetParts = -1;
static double propFactor(uintptr_t v) {
    if (oNetParts < 0) return 1;
    uintptr_t arr = get<uintptr_t>(v + oNetParts);
    int n = get<int>(v + oNetParts + 8);
    double k = 1;
    for (int i = 0; arr && i < n && i < 256; i++) {
        std::string key = name(get<uint32_t>(arr + 120ull * i + 8));
        if (key.find("BoatProp") == std::string::npos) continue;
        double f = key.find("BoatPropXL") != std::string::npos ? 1.5 : key.find("BoatPropLarge") != std::string::npos ? 1.25 : 1.0;
        k = f > k ? f : k;
    }
    return k;
}

// Engine power (23 Dec 2026, the user: "a bigger engine, the ship's got to go faster. No general caps. As it is right now
// it's perfect for stock, but what about modified?"). Until now the push came from the pedal and the boat's tune alone
// (Thrust in g x the light weight), so an engine swap or an ECU tune changed nothing. Now each boat's push is scaled by its
// INSTALLED engine's power over its FACTORY engine's (the vehicle row's Parts[Engine]): with the factory engine k = 1 and
// every boat behaves exactly as before. Power = MaxTorque x MaxRPM of the engine asset (the ECU plugin's hp estimate), an
// electric motor's MotorMaxPower, times a fitted turbo's fuel-map BaseTorqueMultiplier x TorqueMultiplier (what the ECU
// plugin tunes). The factory figure is learned from any boat of the class seen with its factory engine (a dealer's, or
// before a swap) and kept in boats.ini [EngineStock] <Class>=hp, so an already-swapped boat knows it next session.
// Until it is known, k = 1. k is held within [0.2, 5] (a NaN = 1): a guard against absurd mod values blowing up the
// physics, not a cap by type.
static double enginePowerHp(uintptr_t v, std::string& key, std::string* turboKey = nullptr) {
    static uintptr_t cComp = api->find_object("Class", "MTEngineComponent", "/Script/MotorTown"),
                     cData = api->find_object("Class", "MHEngineDataAsset", "/Script/MotorTown"),
                     sProp = api->find_object("ScriptStruct", "MTEngineProperty", "/Script/MotorTown"),
                     sTurbo = api->find_object("ScriptStruct", "MTVehiclePartTurbocharger", "/Script/MotorTown"),
                     sMap = api->find_object("ScriptStruct", "MTTurbochargerFuelSettings", "/Script/MotorTown"),
                     sPart = api->find_object("ScriptStruct", "MTVehiclePart", "/Script/MotorTown");
    static const int oData = cComp ? off(cComp, "EngineData") : -1, oProp = cData ? off(cData, "EngineProperty") : -1,
                     oT = sProp ? off(sProp, "MaxTorque") : -1, oR = sProp ? off(sProp, "MaxRPM") : -1,
                     oFuel = sProp ? off(sProp, "FuelType") : -1, oMotor = sProp ? off(sProp, "MotorMaxPower") : -1,
                     oTurbo = cComp ? off(cComp, "Turbocharger") : -1, oValid = sTurbo ? off(sTurbo, "bIsValid") : -1,
                     oGas = sTurbo ? off(sTurbo, "Gasoline") : -1, oDiesel = sTurbo ? off(sTurbo, "Diesel") : -1,
                     oBase = sMap ? off(sMap, "BaseTorqueMultiplier") : -1, oMul = sMap ? off(sMap, "TorqueMultiplier") : -1,
                     oSlot = sPart ? off(sPart, "Slot") : -1, oKey = sPart ? off(sPart, "Key") : -1,
                     partSize = sPart ? get<int>(sPart + L().struct_child_props + 8) : 0;
    key.clear();
    if (turboKey) turboKey->clear();
    if (oNetParts >= 0 && oSlot >= 0 && oKey >= 0 && partSize > 0) {
        uintptr_t arr = get<uintptr_t>(v + oNetParts);
        for (int i = 0, n = get<int>(v + oNetParts + 8); arr && i < n && i < 256; i++) {
            const uint8_t sl = get<uint8_t>(arr + (uintptr_t)partSize * i + oSlot);
            if (sl == 2) key = fname(arr + (uintptr_t)partSize * i + oKey);                          // 2 = Engine
            else if (sl == 7 && turboKey) *turboKey = fname(arr + (uintptr_t)partSize * i + oKey);   // 7 = Turbocharger
        }
    }
    if (oEngComp < 0 || oData < 0 || oProp < 0 || oT < 0 || oR < 0) return -1;
    const uintptr_t e = get<uintptr_t>(v + oEngComp), data = e ? get<uintptr_t>(e + oData) : 0;
    if (!data) return -1;
    const uintptr_t p = data + oProp;
    double hp = get<float>(p + oT) / 1e4 * get<float>(p + oR) * 0.8 / 7121;   // MaxTorque is N*m x 10000 (see ecu_tuning.cpp)
    // shortcut: MotorMaxPower is taken as kW; only a petrol <-> electric swap compares the two scales
    if (oMotor >= 0 && get<float>(p + oMotor) > 0) hp = get<float>(p + oMotor) * 1.341;
    if (oTurbo >= 0 && oValid >= 0 && oBase >= 0 && oMul >= 0 && get<uint8_t>(e + oTurbo + oValid)) {
        const int m = oFuel >= 0 && get<uint8_t>(p + oFuel) == 2 ? oDiesel : oGas;   // EMTFuelType: 1 gasoline, 2 diesel
        if (m >= 0) {
            // shortcut: full boost assumed (TorqueMultiplier counted whole); good enough for a power ratio
            const double b = get<float>(e + oTurbo + m + oBase), t = get<float>(e + oTurbo + m + oMul), k = b * t;
            if (k > 0 && k < 10) hp *= k;
        }
    }
    return hp > 0 && hp < 1e6 ? hp : -1;
}
static std::unordered_map<uint64_t, double> stockHp;   // class identity -> its factory engine's power
static double enginePowerK(uintptr_t v, double& engK, double& engAt) {   // engK/engAt: the boat's BoatRun fields
    if (engAt >= 0 && now_s - engAt < 1 && now_s >= engAt) return engK;   // a swap in the garage shows within a second
    engAt = now_s;
    const uintptr_t cls = classOf(v);
    const uint64_t who = whoIs(cls);
    std::string key, turbo;
    const double hp = enginePowerHp(v, key, &turbo);
    const RowBoat rb = rowBoatOf(cls);
    const std::string cn = objName(cls);
    const std::wstring wc(cn.begin(), cn.end());
    auto it = stockHp.find(who);
    if (it == stockHp.end()) {
        const double saved = iniNum(INI, L"EngineStock", wc.c_str(), 0);
        if (saved > 0) it = stockHp.emplace(who, saved).first;
    }
    // the factory engine fitted (or none listed and none fitted: the blueprint's own): this IS the stock reference
    if (hp > 0 && rb.rowFound && key == rb.engineKey && turbo == rb.turboKey) {   // a swapped turbo on the factory engine is NOT stock: its boost must count
        if (it == stockHp.end() || fabs(it->second - hp) > 0.01 * hp) {
            wchar_t b[32]; swprintf_s(b, L"%.2f", hp);
            iniSet(INI, L"EngineStock", wc.c_str(), b, true);
            MT_LOG("boat class %s: factory engine %s = %.0f hp (stock reference%s)", objName(cls).c_str(), key.empty() ? "(blueprint's)" : key.c_str(), hp,
                   it == stockHp.end() ? "" : ", updated");
            it = stockHp.insert_or_assign(who, hp).first;
        }
    }
    double k = 1;
    if (hp > 0 && it != stockHp.end() && it->second > 0) k = hp / it->second;
    if (!(k == k)) k = 1;
    k = k < 0.2 ? 0.2 : k > 5 ? 5 : k;   // sanity only: 5x stock at most, against absurd values
    if (fabs(k - 1) < 0.01) k = 1;        // the factory engine (and rounding): exactly as before
    engK = k;
    return k;
}
// What k does: the push is x k (it accelerates k times as hard). Top speed: the hull's linear forward drag gains a term
// above its stock top speed (thrust / drag at the factory engine, or TopKmh where set), so past it the drag grows with
// speed squared, as a displacement hull's wave-making does past hull speed: top speed = stock x sqrt(k). Below the stock
// top nothing changes. A weaker engine (k < 1): push x k, and the linear drag gives a top speed x k.
static double topK(double k, double p = 2) { return k > 1 ? pow(k, 1 / p) : 1; }   // tug2 r3: drag ~ v^p over the stock top speed

// Lights follow the engine (the user: "flipping lights depending if the engine's on or off"): on the moment the
// ignition goes on, off when it goes off. Only on the change, so the light switch still works in between.
// ToggleLightComponents is SetVisibility on EVERY light component of the actor -- cabin lights and both beams too -- so
// true means "it flipped them, re-apply the QX switches". A submarine's switches are its own (22 Nov 2026, user): never.
static uintptr_t fIgnition, fToggleLights, blCDO;
// For a boat simulated elsewhere, what the game replicates instead of what only its driver's machine knows
static std::unordered_map<uintptr_t, bool> notHere;
static int oNetIgn = -1, oToggles = -1, oPawnPS = -1;
static double netNow;           // the server's clock, for what must look the same everywhere
static bool elsewhere(uintptr_t v) { auto it = notHere.find(v); return it != notHere.end() && it->second; }
static uintptr_t fFuelRatio;  // MTVehicle.GetFuelRatio
static int oTankFuel = -1;    // MTVehicle.NetLC_VehicleState.Fuel: the tank, on an electric the battery
static int oOdo = -1;         // MTVehicle.NetLC_VehicleState.OdoMeterKm (double)
static int oIgnRet = -1;
static std::unordered_map<uintptr_t, int> ignitionWas;
static double classNum(uintptr_t cls, const wchar_t* key, double def);
static bool lightsFollow = true;
static bool lightsWithEngine(uintptr_t v) {
    if (!lightsFollow || !fIgnition || !fToggleLights || !blCDO || oEngComp < 0) return false;
    uintptr_t e = get<uintptr_t>(v + oEngComp);
    if (!e) return false;
    int on;
    if (oNetIgn >= 0 && elsewhere(v)) on = get<uint8_t>(v + oNetIgn) ? 1 : 0;
    else {
        unsigned char r[0x10] = {0};
        api->process_event(e, fIgnition, r);
        on = r[oIgnRet < 0 ? 0 : oIgnRet] ? 1 : 0;
    }
    auto it = ignitionWas.find(v);
    if (it == ignitionWas.end()) {   // first sight: leave the lights as they are -- but with another's engine running, as its driver sees them
        ignitionWas[v] = on;
        if (!on || !elsewhere(v)) return false;
    } else {
        if (it->second == on) return false;
        it->second = on;
    }
    if (classNum(classOf(v), L"Submarine", 0) > 0) return false;
    struct { uintptr_t actor; bool en; } p = {v, on != 0};
    api->process_event(blCDO, fToggleLights, &p);
    MT_LOG("boat %s: engine %s, lights %s", objName(classOf(v)).c_str(), on ? "on" : "off", on ? "on" : "off");
    return true;
}

// Brighter low beams (the user: "small lights, low beam in the front, much brighter so they're usable"): the boat's
// HeadLight_* light components get [Boats] HeadlightBoost x their intensity, once per boat.
static uintptr_t fCompsByClass, cLightComp, fSetIntensity;
static int oIntensity = -1;
static double kHeadBoost = 3;
static std::unordered_map<uintptr_t, bool> boosted;
static void boostHeadlights(uintptr_t v) {
    if (kHeadBoost == 1 || !fCompsByClass || !cLightComp || !fSetIntensity || oIntensity < 0 || boosted.count(v)) return;
    boosted[v] = true;
    CompsParm p = {cLightComp, 0, 0, 0};
    api->process_event(v, fCompsByClass, &p);
    int done = 0;
    for (int i = 0; p.data && i < p.num && i < 64; i++) {
        uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
        if (!c || objName(c).rfind("HeadLight", 0) != 0) continue;
        float in = get<float>(c + oIntensity) * (float)kHeadBoost;
        if (nanguard::okF("headlight intensity", &in, 1)) api->process_event(c, fSetIntensity, &in);
        done++;
    }
    MT_LOG("boat %s: %d headlight(s) x%.1f", objName(classOf(v)).c_str(), done, kHeadBoost);
}

static int oPawnCtrl = -1;  // Pawn.Controller: none = nobody drives it

// Idle governor (2026-11-11: the ship's 600 rpm MaK dies at idle whatever its IdleThrottle; the tug's 1600 rpm one
// idles). While the ignition is on and the revs sag under [Boats] IdleShare of the limit (0.3), the plugin opens the
// throttle just enough to hold them there; the driver's own throttle wins whenever it is higher.
static uintptr_t fGetThr, fSetThr;
static double kIdleShare = 0.3;
// [Boats.<Class>] <key>: a per-boat number over the [Boats] one (2026-11-13: the ship's 600 rpm MaK stalls long before
// 0.3 of its limit, ~117 rpm; it needs IdleShare 0.8, ~312 rpm, over its 285 rpm starter speed).
// Remembered 2 s, so an edit of the ini still shows. One read of the file is 33 us and a floated boat asked ~20 times a
// frame: 0.7 ms a boat a frame (22 Nov 2026).
static double classNum(uintptr_t cls, const wchar_t* key, double def) {
    struct Num { DWORD at = 0; bool set = false; double v = 0; };
    static std::map<std::pair<uint64_t, const wchar_t*>, Num> nums;   // game thread
    Num& n = nums[{whoIs(cls) ^ (uint64_t)cls, key}];
    const DWORD now = GetTickCount();
    if (n.at && now - n.at < 2000) return n.set ? n.v : def;
    std::string bare = objName(cls);
    if (bare.size() > 2 && bare.compare(bare.size() - 2, 2, "_C") == 0) bare.resize(bare.size() - 2);
    wchar_t b[64] = {0};
    GetPrivateProfileStringW((L"Boats." + std::wstring(bare.begin(), bare.end())).c_str(), key, L"", b, 64, iniPath(INI).c_str());
    n.at = now | 1; n.set = b[0] != 0; n.v = n.set ? _wtof(b) : 0;
    return n.set ? n.v : def;
}
// r2: MTEngineComponent::SetStarterOn on a boat's engine (bring back an engine the game cut in the water)
static void engineStarter(uintptr_t v, bool on) {
    static uintptr_t fStarter = api->find_object("Function", "SetStarterOn", "MTEngineComponent");
    static int pOn = fStarter ? off(fStarter, "bOn") : -1;
    if (!fStarter || pOn < 0 || oEngComp < 0) return;
    uintptr_t e = get<uintptr_t>(v + oEngComp);
    if (!e) return;
    unsigned char q[0x10] = {0};
    q[pOn] = on ? 1 : 0;
    api->process_event(e, fStarter, q);
}
static bool crewedFwd(uintptr_t v);   // crewed(), below
// Returns whether it had to push (the revs under idle): the caller only calls it every frame while that is so.
static bool idleGovernor(uintptr_t v) {
    if (kIdleShare <= 0 || !fGetThr || !fSetThr || !fIgnition || oEngComp < 0) return false;
    uintptr_t e = get<uintptr_t>(v + oEngComp);
    if (!e) return false;
    // 26 Nov 2026 (the user: "the boat ... sliding away" after they got out): the throttle we pushed STICKS -- the game
    // never clears it -- so a boat whose driver left kept driving itself off. The governor now works only while
    // somebody is at the controls, and the throttle is released the moment they are not.
    // review 26 Nov: the release comes first -- after the stuck 0.35 the revs sit ABOVE idle, and the old order
    // returned at the idle check before ever reaching it.
    float cur = 0;
    api->process_event(e, fGetThr, &cur);
    static std::unordered_map<uintptr_t, bool> released;
    if (!crewedFwd(v)) {
        if (cur > 0.001f && !released[v]) {
            released[v] = true;
            float zero = 0;
            api->process_event(e, fSetThr, &zero);
            MT_LOG("boat %s: the driver left -- the throttle is released (it was %.2f)", objName(classOf(v)).c_str(), cur);
        }
        return false;
    }
    released[v] = false;
    unsigned char r[0x10] = {0};
    api->process_event(e, fIgnition, r);
    if (!r[oIgnRet < 0 ? 0 : oIgnRet]) return false;
    double ps = propShare(v);  // (rpm/limit)^2
    if (ps < 0) return false;
    double share = sqrt(ps);
    double idle = classNum(classOf(v), L"IdleShare", kIdleShare);
    if (share >= idle || share < 0.02) return false;  // above idle, or not turning at all (starting: the starter's job)
    float want = (float)((idle - share) * 4);
    // 25 Nov 2026 (the user: "all the wheels on submarines and ships are shaking"): with the revs at 0.04 of the limit
    // (the engine nearly dead) this asked for 1.0 -- FULL throttle -- and the game wrote the pedal's 0 over it again the
    // next frame: the engine's torque (and the propeller's wheels with it) was pulsed at the frame rate. The nudge is
    // now capped at a third of the throttle, and the driver's own throttle always wins.
    want = want > 0.35f ? 0.35f : want < 0.05f ? 0.05f : want;
    // 25 Nov 2026 (the user: "all the wheels on submarines and ships are shaking"): the game writes the engine's throttle
    // from the pedal every frame, so a push every frame is a tug of war over one value -- the engine's torque, and with
    // it the propeller's, stutters at the frame rate. The push is now at most twice a second, and never while the driver
    // has the pedal down: the driver's own throttle wins then.
    static std::unordered_map<uintptr_t, double> pushedAt;
    double& at = pushedAt[v];
    const bool due = now_s - at >= 0.5 || now_s < at;
    if (cur < want && due && (oThrottle < 0 || get<float>(v + oThrottle) <= 0.02f)) {
        api->process_event(e, fSetThr, &want);
        at = now_s;
    }
    static std::unordered_map<uintptr_t, double> told;
    double& t = told[v];
    if (now_s - t > 1 || now_s < t) {
        t = now_s;
        MT_LOG("idle governor %s: revs at %.2f of full (target %.2f), engine throttle %.2f -> %.2f", objName(classOf(v)).c_str(), share, idle, cur, want > cur ? want : cur);
    }
    return true;
}

// No traction control on a boat (2026-11-12: the TCS light was on all the time). Its "wheels" are propellers that spin
// in water with no grip, so the game read constant wheelspin. TCS only acts above TCSMinWheelSpeed, so set it out of reach.
static int oTcsMin = -1, oPtoOn = -1, oPtoThr = -1;
static double kIdleCreep = 0.25, kTowedDrag = 0.3;
namespace fishing { double dragScale(uintptr_t v); }   // fishing.hpp: the nets' drag (defined there)
namespace helm {   // ship_helm.hpp: the throttle lever; it goes on driving with nobody at the wheel
static bool alone(uintptr_t v);                       // nobody at the wheel, the lever not at zero
static double lever(uintptr_t v);                     // -1 astern .. +1 ahead
static bool drive(uintptr_t v, double* out);          // false: the game's own pedal counts
static double rudderNow(uintptr_t v, double yaw, double rate);
static void steered(uintptr_t v, double st);
}
static bool crewed(uintptr_t v) { return (oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl)) || helm::alone(v); }
static bool crewedFwd(uintptr_t v) { return crewed(v); }
namespace anchor { static void pull(uintptr_t v, uintptr_t root, double m, Vec vel, Vec loc, Vec f, Vec r, Vec u, Vec cur); static double engineShare(uintptr_t v, Vec vel, Vec loc, Vec f, Vec r, Vec u, Vec dir); }   // anchor.hpp
// Squat and propeller roll (the user, 2026-11-19: "leaning back when throttling ... highly dependent on the speed and the
// weight of the ship"; the fishing boat should lean a little to the right when floored). [Boats] Squat / PropRoll, and
// per class [Boats.<class>] Squat / PropRoll. 0 = off.
static double kSquat = 3.5, kPropRoll = 0.8;
// Ride at speed (the user, 2026-11-19: "at speed the effect of bumps should be very reduced, same for the left and right
// bobbing", "from speed and jumps it goes slightly underwater"). WaveRide: at speed each float point feels the wave
// blended toward the mean under the whole hull (0.7 = 70% bridged at full speed). PlaneLift: dynamic lift going ahead,
// a share of the weight at full speed (0.35). LandDamp: extra heave damping while the hull moves down into the water
// (1.5 = 2.5x). [Boats] and per class [Boats.<class>]; 0 = off.
static double kWaveRide = 0.7, kPlaneLift = 0.35, kLandDamp = 1.5;
static double kAirPitch = 3.0, kAirNoseDeg = 4.0;   // boatfx: [Boats] AirPitch (1/s, 0 = off), AirNoseUpDeg -- a planing hull in the air (sail)
static void noTcs(uintptr_t v) {
    if (oTcsMin < 0) return;
    if (quietFor(v)) return;   // 25 Nov: not while the game rebuilds the vehicle
    const double never[2] = {1e9, 1e9};
    if (get<double>(v + oTcsMin) != never[0]) wr(v + oTcsMin, never, sizeof never);
}

// Mast beacons blink while the engine runs (the user: "beacons ... blipping around"; Arini's Beacon0/Beacon1 lamp meshes
// have no blinking material): 0.2 s lit every [Boats] BeaconPeriod seconds (1.0), hidden with the engine off.
static uintptr_t cSceneComp, fSetVis;
static double kBeaconPeriod = 1.0;
// keyed by the boat's address, which a later boat can reuse: so the parts are Refs, re-found when the first is dead
// (2026-11-12 crash hunt: SetVisibility on a freed beacon of a destroyed dealer preview boat)
static std::unordered_map<uintptr_t, std::vector<Ref>> beacons;
static std::unordered_map<uintptr_t, int> beaconWas;
// The tug's radar (Arini's QX_Radar, round 10): turns about its own Z at [Boats] RadarRpm (24) while the engine runs.
static uintptr_t fSetRelRot;
static int oRelRot = -1, pRotIn = -1;
static double kRadarRpm = 24;
static std::unordered_map<uintptr_t, Ref> radars;  // vehicle -> its QX_Radar (o 0 = none)
static bool engineRunning(uintptr_t v);
static void spinRadar(uintptr_t v) {
    if (!fSetRelRot || oRelRot < 0 || pRotIn < 0 || kRadarRpm <= 0 || !fCompsByClass || !cSceneComp) return;
    auto it = radars.find(v);
    if (it == radars.end() || (it->second.o && !alive(it->second))) {
        Ref r{-1, 0};
        CompsParm p = {cSceneComp, 0, 0, 0};
        api->process_event(v, fCompsByClass, &p);
        for (int i = 0; p.data && i < p.num && i < 256; i++) {
            uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
            if (c && objName(c).rfind("QX_Radar", 0) == 0) { r = {get<int>(c + L().obj_index, -1), c}; break; }
        }
        it = radars.insert_or_assign(v, r).first;
    }
    if (!it->second.o || !engineRunning(v)) return;
    double rot[3];
    rd(it->second.o + oRelRot, rot, 24);  // FRotator: pitch, yaw, roll
    rot[1] = fmod(netNow * kRadarRpm * 6, 360);   // the same angle on every machine
    alignas(16) unsigned char q[0x200] = {0};
    memcpy(q + pRotIn, rot, 24);
    api->process_event(it->second.o, fSetRelRot, q);
}

// Moving parts (21 Nov 2026, user: rudders that turn with the steering, the sub's side fins for up/down, a propeller that
// spins): plain mesh components found by name on any boat -- "Rudder" turns about its own Z with the steering (+-25 deg),
// "Planes" (a submarine's dive planes) about its own Y with Space/Ctrl (+-15 deg), "SubProp"/"PropSpin" spins about its own
// Y (the boat prop's axle, base yaw 90) with the thrust. Each part's origin is its hinge, so turning it is all it takes.
struct BoatParts { std::vector<Ref> rudders, planes, props; double rud = 0, pln = 0, spin = 0, rudSet = 1e9, plnSet = 1e9, spinSet = 1e9; bool found = false; };
static std::unordered_map<uintptr_t, BoatParts> partsOf;
static void setRelRot(uintptr_t c, double p, double y, double r) {
    double rot[3] = {p, y, r};
    if (!nanguard::okD("relative rotation", rot, 3)) return;
    alignas(16) unsigned char q[0x200] = {0};
    memcpy(q + pRotIn, rot, 24);
    api->process_event(c, fSetRelRot, q);
}
static double ease(double cur, double want, double rate) {
    double d = want - cur, m = rate * dt;
    return cur + (d > m ? m : d < -m ? -m : d);
}
static void animateParts(uintptr_t v, double st, double thr, int dir, int planeCmd) {
    if (!fSetRelRot || pRotIn < 0 || !fCompsByClass || !cSceneComp) return;
    auto& P = partsOf[v];
    bool stale = !P.found;
    for (auto* L : {&P.rudders, &P.planes, &P.props}) for (auto& r : *L) if (!alive(r)) stale = true;
    if (stale) {
        P = BoatParts{}; P.found = true;
        CompsParm p = {cSceneComp, 0, 0, 0};
        api->process_event(v, fCompsByClass, &p);
        for (int i = 0; p.data && i < p.num && i < 512; i++) {
            uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
            if (!c) continue;
            std::string n = objName(c);
            Ref r{get<int>(c + L().obj_index, -1), c};
            if (n.find("Rudder") != std::string::npos) P.rudders.push_back(r);
            else if (n.find("Planes") != std::string::npos) P.planes.push_back(r);
            else if (n.find("SubProp") != std::string::npos || n.find("PropSpin") != std::string::npos) P.props.push_back(r);
        }
        if (!P.rudders.empty() || !P.planes.empty() || !P.props.empty())
            MT_LOG("boat %s: moving parts -- %d rudder(s), %d dive plane(s), %d propeller(s)", objName(classOf(v)).c_str(),
                   (int)P.rudders.size(), (int)P.planes.size(), (int)P.props.size());
    }
    if (P.rudders.empty() && P.planes.empty() && P.props.empty()) return;
    P.rud = ease(P.rud, -st * classNum(classOf(v), L"RudderDeg", 25), 90);
    P.pln = ease(P.pln, planeCmd * classNum(classOf(v), L"PlanesDeg", 15), 45);
    P.spin = fmod(P.spin + dir * fabs(thr) * classNum(classOf(v), L"PropDegPerSec", 900) * dt, 360);
    // 26 Nov 2026 (the user: "the steering wheel is still shaking for the submarine ... even the rudder in the back"):
    // a welded part whose rotation is written every frame fights the solver -- the hull hums and the wheel with it.
    // The rudder and the planes are written only when they really moved (half a degree).
    if (fabs(P.rud - P.rudSet) > 0.5) { for (auto& r : P.rudders) setRelRot(r.o, 0, P.rud, 0); P.rudSet = P.rud; }
    if (fabs(P.pln - P.plnSet) > 0.5) { for (auto& r : P.planes) setRelRot(r.o, P.pln, 0, 0); P.plnSet = P.pln; }
    if (P.spin != P.spinSet) { for (auto& r : P.props) setRelRot(r.o, P.spin, 90, 0); P.spinSet = P.spin; }
}

// The tug's mast (the user via Arini, 2026-11-13: red flashes, 5 s pause, green flashes, 5 s pause): green = Beacon3
// (shell) and QX_BeaconLight7..10 (pods), red = every other beacon (Beacon0..2, QX_BeaconLight1..6). With the engine on:
// [Boats] BeaconFlashes (1) flashes of BeaconFlash s (0.1, as long dark between them), BeaconPause s (5), then the
// other colour. A boat without both groups keeps the single short flash.
static std::unordered_map<uintptr_t, std::vector<bool>> beaconGreen;
static double kBeaconFlash = 0.1, kBeaconPause = 5;
static int kBeaconFlashes = 1;
// 2 red on, 3 green on, 4 dark (in the cycle)
static int beaconCycle(double t) {
    double burst = 2 * kBeaconFlash * kBeaconFlashes, half = burst + kBeaconPause;
    double u = fmod(t, 2 * half);
    bool green = u >= half;
    if (green) u -= half;
    if (u >= burst) return 4;
    return fmod(u, 2 * kBeaconFlash) < kBeaconFlash ? (green ? 3 : 2) : 4;
}
static bool greenBeacon(const std::string& n) {
    if (n == "Beacon3") return true;
    if (n.rfind("QX_BeaconLight", 0) != 0) return false;
    int k = atoi(n.c_str() + 14);
    return k >= 7 && k <= 10;
}

static void blinkBeacons(uintptr_t v) {
    if (kBeaconPeriod <= 0 || !cSceneComp || !fSetVis || !fCompsByClass) return;
    auto it = beacons.find(v);
    if (it != beacons.end() && !it->second.empty() && !alive(it->second[0])) { beacons.erase(it); beaconWas.erase(v); it = beacons.end(); }
    if (it == beacons.end()) {
        std::vector<Ref> found;
        CompsParm p = {cSceneComp, 0, 0, 0};
        api->process_event(v, fCompsByClass, &p);
        for (int i = 0; p.data && i < p.num && i < 256; i++) {
            uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
            if (!c) continue;
            std::string n = objName(c);
            if (n.rfind("Beacon", 0) == 0 || n.rfind("QX_BeaconLight", 0) == 0) found.push_back({get<int>(c + L().obj_index, -1), c});
        }
        std::vector<bool> green;
        for (auto& c : found) green.push_back(greenBeacon(objName(c.o)));
        int greens = (int)std::count(green.begin(), green.end(), true);
        if (!found.empty()) MT_LOG("boat %s: %zu beacon(s), %d green -- %s", objName(classOf(v)).c_str(), found.size(), greens,
                                   greens && greens < (int)found.size() ? "red, pause, green, pause" : "flash together");
        beaconGreen[v] = green;
        it = beacons.emplace(v, found).first;
    }
    if (it->second.empty()) return;
    bool running = engineRunning(v);
    const std::vector<bool>& green = beaconGreen[v];
    int greens = (int)std::count(green.begin(), green.end(), true);
    bool alternate = greens && greens < (int)green.size() && kBeaconFlash > 0 && kBeaconFlashes > 0;
    // lit: 0 all dark, 1 all on (the flash), 2 reds on, 3 greens on, 4 dark between them
    int lit = !running ? 0 : alternate ? beaconCycle(netNow) : (fmod(netNow, kBeaconPeriod) < 0.2 ? 1 : 0);
    int& was = beaconWas.try_emplace(v, -1).first->second;
    if (lit == was) return;
    was = lit;
    for (size_t i = 0; i < it->second.size(); i++) {
        auto& c = it->second[i];
        if (!alive(c)) continue;
        bool g = i < green.size() && green[i];
        struct { bool vis, kids; } q = {lit == 1 || (lit == 2 && !g) || (lit == 3 && g), false};
        api->process_event(c.o, fSetVis, &q);
    }
}

static bool engineRunningNow(uintptr_t v);
// Cached 0.1 s per boat: beacons, radar, drag and the status line all ask, several times a frame.
static bool engineRunning(uintptr_t v) {
    static std::unordered_map<uintptr_t, std::pair<double, bool>> seen;
    auto& e = seen[v];
    if (now_s - e.first > 0.1 || now_s < e.first) e = {now_s, engineRunningNow(v)};
    return e.second;
}
static bool engineRunningNow(uintptr_t v) {
    if (oNetIgn >= 0 && elsewhere(v)) return get<uint8_t>(v + oNetIgn) != 0;
    if (!fIgnition || oEngComp < 0) return false;
    uintptr_t e = get<uintptr_t>(v + oEngComp);
    if (!e) return false;
    unsigned char r[0x10] = {0};
    api->process_event(e, fIgnition, r);
    return r[oIgnRet < 0 ? 0 : oIgnRet] != 0;
}

// Probe (2026-11-12: the bought ship's doors say "no permission", the tug's open): who owns each boat, as the game sees it.
// Logged when it changes, per boat, so the tug and the ship can be compared.
static int oSeller = -1, oRental = -1, oOwnSet = -1, oOwnPS = -1, oOwnChar = -1, oOwnCo = -1;
static bool onDisplay(uintptr_t v) { return oSeller >= 0 && get<uintptr_t>(v + oSeller) && !(oRental >= 0 && get<uintptr_t>(v + oRental)); }   // a dealer's boat nobody rents: no working gear on it
static std::unordered_map<uintptr_t, std::string> ownerSeen;
static void probeOwner(uintptr_t v) {
    if (oOwnSet < 0) return;
    char b[256];
    unsigned char ch[16] = {0};
    if (oOwnChar >= 0) rd(v + oOwnChar, ch, 16);
    uint32_t co[4] = {0};
    if (oOwnCo >= 0) rd(v + oOwnCo, co, 16);
    sprintf_s(b, "seller %s rental %s locked %d drive-allowed %d ownerPS %s owner-char %02x%02x%02x%02x%02x%02x%02x%02x company %08x",
              oSeller >= 0 && get<uintptr_t>(v + oSeller) ? "yes" : "no", oRental >= 0 && get<uintptr_t>(v + oRental) ? "yes" : "no",
              get<uint8_t>(v + oOwnSet), get<uint8_t>(v + oOwnSet + 1), oOwnPS >= 0 && get<uintptr_t>(v + oOwnPS) ? "set" : "none",
              ch[0], ch[1], ch[2], ch[3], ch[4], ch[5], ch[6], ch[7], co[0]);
    // 22 Nov 2026 (the rented sub vanished when its time ran out): the rental's clock, to the minute
    if (uintptr_t rc = oRental >= 0 ? get<uintptr_t>(v + oRental) : 0) {
        static int oLeft = off(classOf(rc), "Net_RentalTimeLeftSeconds"), oPer = off(classOf(rc), "Net_PaymentPeriodSeconds");
        size_t n = strlen(b);
        if (oLeft >= 0 && oPer >= 0)
            sprintf_s(b + n, sizeof b - n, " rent left %d min of a %d s period", (int)(get<float>(rc + oLeft) / 60), (int)get<float>(rc + oPer));
    }
    std::string& was = ownerSeen[v];
    if (was == b) return;
    was = b;
    Vec at = vec(v, fLoc);
    MT_LOG("owner %s #%d at %.0f %.0f %.0f: %s", objName(classOf(v)).c_str(), get<int>(v + L().obj_index), at.x, at.y, at.z, b);
}

// Centre of mass on the keel line (the user, 2026-11-12: the ship listed; buoyancy should come from the hull, not from
// how the collision pieces happen to sit). The hull box lifts symmetrically, so a body whose mass centre sits off to one
// side lists by that much. Once per boat: the sideways part of the offset is nudged away, the rest left as built.
// 22 Nov 2026 d: with ComOnHull it is done again when a given box turns up or changes (row over measured or ini): the sub
// was centred on a measured middle (-123), got its real box (-25) 4 s later and kept its mass 98 cm aft of its lift.
static uintptr_t fGetCom, fSetCom;
static int oBodyInst = -1, oNudge = -1, pComBone = -1, pComRet = -1, pSetOff = -1, pSetBone = -1;
struct Centred { int idx; bool given; double x; };
static std::unordered_map<uintptr_t, Centred> centred;
static void centreMass(uintptr_t v, uintptr_t root, Vec loc, Vec r, Vec f, const Hull& h) {
    if (quietFor(v)) return;   // 25 Nov: SetCenterOfMass walks the welded children -- not while the game rebuilds them
    int idx = get<int>(v + L().obj_index, -1);
    const double hullX = h.c.x;
    auto it = centred.find(v);
    const bool again = it != centred.end() && it->second.idx == idx;
    if (again && (!h.given || (it->second.given && it->second.x == hullX))) return;   // only a given box moves it again
    centred[v] = {idx, h.given, hullX};
    // 26 Dec 2026 (user: the Big Trawler is bow-heavy): its collision is solid from the hold forward and hollow in the hold, so
    // its mass centre sat 2.5 m ahead of the hull's middle (2.3 deg bow-down). 0.64 m aft of it: a touch stern-down, empty or
    // full (dc_work/factory/trawler/trim_check.py)
    const bool trawler = objName(classOf(v)) == "Boat_Trawler_Kd1_C";
    const bool onHull = classNum(classOf(v), L"ComOnHull", trawler ? 1 : 0) > 0;
    if (again && !onHull) return;   // the box's middle plays no part in the sideways fix
    if (!fGetCom || !fSetCom || oBodyInst < 0 || oNudge < 0 || pComRet < 0 || pSetOff < 0) return;
    unsigned char p[0x40] = {0};
    api->process_event(root, fGetCom, p);
    Vec com; memcpy(&com, p + pComRet, 24);
    double side = dot(com + loc * -1, r), fore = dot(com + loc * -1, f);
    // 21 Nov 2026 (user: the tanker and the sub sit stern-up, bow-down): [Boats.<class>] ComOnHull=1 also puts the mass
    // centre fore-aft on the hull box's middle (+ ComX cm, + = forward), where the buoyancy lifts
    double dx = onHull ? hullX + classNum(classOf(v), L"ComX", trawler ? -64 : 0) - fore : 0;
    MT_LOG("boat %s: centre of mass %.0f cm fore of the origin, the hull's middle %.0f; %.0f cm over the origin", objName(classOf(v)).c_str(), fore, hullX,
           dot(com + loc * -1, Vec{f.y * r.z - f.z * r.y, f.z * r.x - f.x * r.z, f.x * r.y - f.y * r.x}));   // up = forward x right
    if (fabs(side) < 3 && fabs(dx) < 3) return;  // under 3 cm: nothing to do
    Vec nudge = get<Vec>(root + oBodyInst + oNudge);
    nudge.y -= side;  // component space: +Y is the vehicle's right, the same axis as r
    nudge.x += dx;
    unsigned char q[0x40] = {0};
    memcpy(q + pSetOff, &nudge, 24);
    api->process_event(root, fSetCom, q);
    MT_LOG("boat %s: centre of mass %.0f cm to the %s, %.0f cm aft/fore, moved onto the keel line", objName(classOf(v)).c_str(), fabs(side), side > 0 ? "right" : "left", dx);
    if (loggingOn()) {   // read back: what the game really holds
        api->process_event(root, fGetCom, p);
        Vec now; memcpy(&now, p + pComRet, 24);
        MT_LOG("boat %s: centre of mass now %.0f cm fore, the %s hull's middle %.0f", objName(classOf(v)).c_str(),
               dot(now + loc * -1, f), h.given ? "given" : "measured", hullX);
    }
}

// Layout dump (2026-11-12, for Arini: where the blueprint's components really end up at runtime). Once per boat instance,
// 8 s after it is first seen (fitted parts and winches spawn after the vehicle), with logging on and [Boats]
// DumpLayout=1: every scene component's name, class, attach parent, vehicle-local position (cm, bow +X, right +Y, up +Z)
// and static mesh, then every actor attached to the boat with what it hangs off.
static uintptr_t fCompLoc, fAttachParent, fAttachedActors, fParentSocket;
static int oSMesh = -1;
static bool kDumpLayout = false;
static std::unordered_map<uintptr_t, std::pair<int, double>> layoutSeen;  // vehicle -> object index, first seen
static void dumpLayout(uintptr_t v) {
    if (!kDumpLayout || !loggingOn() || !fCompsByClass || !cSceneComp || !fCompLoc || !fAttachParent) return;
    int idx = get<int>(v + L().obj_index, -1);
    auto& seen = layoutSeen[v];
    if (seen.first != idx) { seen = {idx, now_s}; return; }
    if (seen.second < 0 || now_s - seen.second < 8) return;
    seen.second = -1;  // done for this instance
    Vec loc = vec(v, fLoc), f = vec(v, fFwd), r = vec(v, fRight), u = vec(v, fUp);
    auto local = [&](Vec w) { Vec d{w.x - loc.x, w.y - loc.y, w.z - loc.z}; return Vec{dot(d, f), dot(d, r), dot(d, u)}; };
    auto parentOf = [&](uintptr_t c) { uintptr_t pc = 0; api->process_event(c, fAttachParent, &pc); return pc; };
    auto dumpComps = [&](uintptr_t actor, const char* who) {
        CompsParm p = {cSceneComp, 0, 0, 0};
        api->process_event(actor, fCompsByClass, &p);
        for (int i = 0; p.data && i < p.num && i < 512; i++) {
            uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
            if (!c) continue;
            Vec w; api->process_event(c, fCompLoc, &w);
            Vec l = local(w);
            uintptr_t pc = parentOf(c);
            std::string mesh;
            if (oSMesh >= 0 && objName(classOf(c)).find("StaticMeshComponent") != std::string::npos)
                if (uintptr_t m = get<uintptr_t>(c + oSMesh)) mesh = " mesh " + objName(m);
            MT_LOG("layout %s | %s (%s) parent %s at %.0f %.0f %.0f%s", who, objName(c).c_str(), objName(classOf(c)).c_str(),
                   pc ? objName(pc).c_str() : "-", l.x, l.y, l.z, mesh.c_str());
        }
    };
    MT_LOG("layout of %s #%d: components", objName(classOf(v)).c_str(), idx);
    dumpComps(v, "boat");
    if (fAttachedActors) {
        AttachedParm q = {0, 0, 0, true, true};
        api->process_event(v, fAttachedActors, &q);
        MT_LOG("layout of %s #%d: %d attached actor(s)", objName(classOf(v)).c_str(), idx, q.num);
        for (int i = 0; q.data && i < q.num && i < 64; i++) {
            uintptr_t a = get<uintptr_t>(q.data + 8ull * i);
            if (!a) continue;
            uintptr_t root = 0; api->process_event(a, fRoot, &root);
            uintptr_t pc = root ? parentOf(root) : 0;
            Vec l = local(vec(a, fLoc));
            MT_LOG("layout attached %s (%s) on %s at %.0f %.0f %.0f", objName(a).c_str(), objName(classOf(a)).c_str(), pc ? objName(pc).c_str() : "-", l.x, l.y, l.z);
            dumpComps(a, objName(classOf(a)).c_str());
        }
    }
    MT_LOG("layout of %s #%d: end", objName(classOf(v)).c_str(), idx);
}

// Multiplayer (2026-11-12): MTVehicle.Net_MovementOwnerPC is the player whose game moves the vehicle; with none, the
// server moves it. Only that machine pushes a boat: anywhere else the pose arrives over the network, and pushing a
// proxy too would fight it (jitter), toggle its lights locally and run a second swell on another clock.
// On a client another player's PC never replicates, so its owner reads null there and HasAuthority is false: skipped.
static uintptr_t fHasAuth, fIsLocalCtrl;
static int oMoveOwner = -1;
// Interaction probe (Arini, 2026-11-13: the bought container ship refuses its doors and seats with "no permission"; its
// ownership reads exactly like the tug's, which works). On foot: logs the character's interaction targets
// (MTCharacter.LC_InteractionTarget.Interactables) when they change, and again in full when E or F is pressed: each
// one's component, class, outer actor, attach parent, LC_Interactor, and the distance from the player to it and to its
// actor's root; plus every boat within 150 m with its LC_InteractionCandidates. [Boats] InteractProbe (1) switches it.
static int oIxTarget = -1, oIxList = -1, oIxInteractor = -1, oVehCands = -1, candStride = 16;
static uintptr_t cCharacter, cInteractable;
static bool kInteractProbe = true;
// 27 Nov 2026 round 7: diagnostics that were shipping on. StrapProbe walked the whole object table (~760k) every 5 s,
// a 15-60 ms frame each time (Loader "slow game-thread work", 275 of them in 19 min); StatusLog is the per-boat line every second.
static bool kStrapProbe = false, kStatusLog = false;
static bool kBodyDiag = false;   // 25 Nov: the crash-hunt diagnostic is OFF by default (it walked every spawner every second)
static std::vector<uintptr_t> ixWas;
static Vec locOfActor(uintptr_t a) { return vec(a, fLoc); }
static double dist(Vec a, Vec b) { Vec d = a + b * -1; return sqrt(dot(d, d)); }
static std::string chainOf(uintptr_t c) {
    std::string s;
    for (int i = 0; c && i < 6; i++) {
        uintptr_t par = 0;
        if (fAttachParent) { struct { uintptr_t r; } q = {0}; api->process_event(c, fAttachParent, &q); par = q.r; }
        if (!par) break;
        s += " < " + objName(par);
        c = par;
    }
    return s;
}
static void describeIx(const char* why, uintptr_t pawn) {
    struct { uintptr_t data; int num, max; } a = get<decltype(a)>(pawn + oIxTarget + oIxList);
    Vec me = locOfActor(pawn);
    MT_LOG("interact probe (%s): %d target(s), player at %.0f %.0f %.0f", why, a.num, me.x, me.y, me.z);
    for (int i = 0; a.data && i < a.num && i < 16; i++) {
        uintptr_t c = get<uintptr_t>(a.data + 8ull * i);
        if (!c) continue;
        uintptr_t actor = outerOf(c);
        Vec w{}; if (fCompLoc) api->process_event(c, fCompLoc, &w);
        uintptr_t ixr = oIxInteractor >= 0 && api->is_a(classOf(c), cInteractable) ? get<uintptr_t>(c + oIxInteractor) : 0;
        MT_LOG("  %s (%s) of %s%s, %.1f m from the player, actor root %.1f m away%s; %.1f m from that actor's own "
               "origin; parents%s; LC_Interactor %s",
               objName(c).c_str(), objName(classOf(c)).c_str(), objName(classOf(actor)).c_str(),
               actor && api->is_a(classOf(actor), cVeh) ? " [vehicle]" : "", dist(w, me) / 100,
               actor ? dist(locOfActor(actor), me) / 100 : -1.0, isBoatClass(classOf(actor)) ? " [boat]" : "",
               actor ? dist(w, locOfActor(actor)) / 100 : -1.0, chainOf(c).c_str(), ixr ? objName(classOf(ixr)).c_str() : "none");
    }
    for (auto& r : listed) {
        if (!alive(r) || dist(locOfActor(r.o), me) > 15000 || oVehCands < 0) continue;
        struct { uintptr_t data; int num, max; } cs = get<decltype(cs)>(r.o + oVehCands);
        std::string list;
        for (int i = 0; cs.data && i < cs.num && i < 16; i++) {
            uintptr_t comp = get<uintptr_t>(cs.data + (uintptr_t)i * candStride), by = get<uintptr_t>(cs.data + (uintptr_t)i * candStride + 8);
            list += std::string(i ? ", " : "") + (comp ? objName(comp) : "?") + (by ? " by " + objName(classOf(by)) : "");
        }
        MT_LOG("  boat %s, root %.1f m away: %d candidate(s)%s%s", objName(classOf(r.o)).c_str(), dist(locOfActor(r.o), me) / 100,
               cs.num, cs.num ? ": " : "", list.c_str());
    }
}
// Seat probe (Arini, 2026-11-13: the tug's crew seats put the player at the stern on entering; leaving the ship's
// raised captain seat does too). On every change of where the player is -- a seat (the character's root attached to a
// component), driving, or free -- logs the seat, its SeatIndex / SeatExitType / SeatPositionType, and the player's
// position in the boat's own frame (x ahead, y right, z up, m from the boat's origin); after leaving, again 1 s later,
// in case the game moves the player afterwards. With InteractProbe.
static uintptr_t cSeat, fTeleport, fRot, fSetVel;
static int oSeatIdx = -1, oSeatExit = -1, oSeatPos = -1;
// Seat exit fix (Arini, 2026-11-13: the probe showed leaving the ship's driver seat lands the player at the stern tip,
// -73 m; the tug's crew seats too; StandUp with nothing blocking). When a player leaves a boat seat and lands more than
// 5 m from it, they are put 0.8 m behind the seat and 0.6 m up (boat frame), at once and again 1 s later if the game
// moved them back. The driver: the boat's seat with SeatIndex 0. [Boats] SeatExitFix (1).
// shortcut: client-side; on someone else's server the server may put the player back where it chose.
static bool kSeatExitFix = true;
static Ref leftSeat;
static Vec local(uintptr_t v, Vec w);  // a world point in the boat's own frame

// The interaction reach (2026-11-15, Arini2: the ship's panels past about 31 m from its origin do not work and the
// tug's do -- the game measures the reach from the vehicle, and the ship is 145 m long). The limit is a reflected
// property (MaxInteractDistanceCm), so it can be read, and if it sits on the interactable components it can be raised
// for the boats: [Boats] InteractDistance in cm (0 = leave the game's own).
static uintptr_t cInteract;      // the class that has MaxInteractDistanceCm
static int oMaxInteract = -1;
static bool interactIsFloat;
static void findInteractLimit() {
    static const char* kTry[] = {"MTInteractableComponent", "MTOverlapInteractorComponent", "MTCharacter",
                                  "MTVehicle", "MTVehicle", "Character", "Pawn", "PlayerController", "MTPlayerController",
                                  "MotorTownInteractable", "MTInteractionCandidate"};
    for (const char* n : kTry) {
        uintptr_t cls = api->find_object("Class", n, "/Script/MotorTown");
        if (!cls) cls = api->find_object("Class", n, "/Script/Engine");
        if (!cls) continue;
        int at = off(cls, "MaxInteractDistanceCm");
        if (at < 0) continue;
        cInteract = cls;
        oMaxInteract = at;
        uintptr_t cdo = api->object(get<int>(cls + L().obj_index, -1));  // the class default carries the value
        double v = 0;
        if (cdo) v = get<float>(cdo + at);
        MT_LOG("the interaction reach lives on %s: MaxInteractDistanceCm = %.0f cm at +%d", n, v, at);
        return;
    }
    MT_LOG("the interaction reach: no class has MaxInteractDistanceCm (tried %d names)", (int)(sizeof kTry / sizeof *kTry));
}

// The propellers (2026-11-15, Arini2: "a prop IS a wheel component, and the prop mesh is that wheel's part, so its
// position is the wheel component's location"). The component's location is the hub; the mesh on it is the tube, and
// the tube's centre is that mesh's bounds. The difference between the two is the misalignment, as a number.
// [Boats.<Class>] PropWheels = "Wheel2,Wheel3" says which wheels carry a prop.
static std::unordered_map<uintptr_t, int> boundsOff;  // class -> the "Bounds" offset, read once each
static int boundsOffset(uintptr_t comp) {
    uintptr_t cls = classOf(comp);
    auto it = boundsOff.find(cls);
    if (it != boundsOff.end()) return it->second;
    int at = off(cls, "Bounds");
    boundsOff[cls] = at;
    return at;
}
static void probeProps(uintptr_t v, uintptr_t cls) {
    if (!fCompsByClass || !cSceneComp || !fCompLoc) return;
    std::string bare = objName(cls);
    if (bare.size() > 2 && bare.compare(bare.size() - 2, 2, "_C") == 0) bare.resize(bare.size() - 2);
    std::wstring sec = L"Boats." + std::wstring(bare.begin(), bare.end());
    std::wstring list = iniGet(INI, sec.c_str(), L"PropWheels");
    if (list.empty()) return;
    std::vector<std::wstring> want;
    for (size_t i = 0; i < list.size();) {
        size_t j = list.find(L',', i);
        if (j == std::wstring::npos) j = list.size();
        std::wstring one = list.substr(i, j - i);
        while (!one.empty() && (one[0] == L' ' || one[0] == L'	')) one.erase(one.begin());
        while (!one.empty() && (one.back() == L' ' || one.back() == L'	')) one.pop_back();
        if (!one.empty()) want.push_back(one);
        i = j + 1;
    }
    CompsParm p = {cSceneComp, 0, 0, 0};
    api->process_event(v, fCompsByClass, &p);
    for (int i = 0; p.data && i < p.num && i < 128; i++) {
        uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
        if (!c) continue;
        std::string cn = objName(c);
        bool wanted = false;
        for (auto& w : want)
            if (cn == std::string(w.begin(), w.end())) wanted = true;
        if (!wanted) continue;
        Vec hub{};
        api->process_event(c, fCompLoc, &hub);
        Vec hl = local(v, hub);
        double tube[3] = {0, 0, 0}, ext[3] = {0, 0, 0};
        int at = boundsOffset(c);
        if (at >= 0) { api->read(c + at, tube, 24); api->read(c + at + 24, ext, 24); }
        Vec tl = local(v, Vec{tube[0], tube[1], tube[2]});
        MT_LOG("prop %s of %s (%s): the hub at %.0f %.0f %.0f (world) = %.2f %.2f %.2f m in the boat's frame; the mesh's "
               "bounds centre %.0f %.0f %.0f (world), extent %.0f %.0f %.0f; bounds at +%d",
               cn.c_str(), objName(classOf(c)).c_str(), objName(outerOf(c)).c_str(), hub.x, hub.y, hub.z, hl.x / 100, hl.y / 100,
               hl.z / 100, tube[0], tube[1], tube[2], ext[0], ext[1], ext[2], at);
    }
}

// The driver's seat: the component called DriverSeat (2026-11-13: the game reports SeatIndex -1 for the stock seats,
// DriverSeat among them -- looking for index 0 found nothing and the fix never fired), else a seat with index 0.
static uintptr_t driverSeat(uintptr_t v) {
    if (!cSeat || !fCompsByClass) return 0;
    CompsParm q = {cSeat, 0, 0, 0};
    api->process_event(v, fCompsByClass, &q);
    uintptr_t byIndex = 0;
    for (int i = 0; q.data && i < q.num && i < 64; i++) {
        uintptr_t c = get<uintptr_t>(q.data + 8ull * i);
        if (!c) continue;
        if (objName(c) == "DriverSeat") return c;
        if (!byIndex && oSeatIdx >= 0 && get<int>(c + oSeatIdx) == 0) byIndex = c;
    }
    return byIndex;
}
static Vec local(uintptr_t v, Vec w);
// Puts the player back by their seat if the game dropped them far off. True if it moved them.
static bool fixExit(uintptr_t pawn, uintptr_t v, uintptr_t seat) {
    if (!kSeatExitFix || !pawn || !v || !seat || !fTeleport || !fRot || !fCompLoc) return false;
    Vec sw{}; api->process_event(seat, fCompLoc, &sw);
    Vec me = vec(pawn, fLoc), d = me + sw * -1;
    if (sqrt(dot(d, d)) < 500) return false;
    Vec f = vec(v, fFwd), u = vec(v, fUp);
    Vec to = sw + f * -80 + u * 60;
    unsigned char p[0x40] = {0};
    Vec rot = vec(pawn, fRot);
    memcpy(p, &to, 24); memcpy(p + 24, &rot, 24);
    (nanguard::okD("teleport", (const double*)p, 6) ? api->process_event(pawn, fTeleport, p) : 0);
    Vec l = local(v, to), was = local(v, me);
    MT_LOG("seat exit fix: player was dropped at %.1f %.1f %.1f, put by the seat at %.1f %.1f %.1f (boat frame, m)", was.x, was.y, was.z, l.x, l.y, l.z);
    return true;
}
struct Where { uintptr_t veh = 0, seat = 0; bool driving = false; int vi = -1, si = -1; };   // vi/si: object indices, so a despawned vehicle/seat is never called (19 Nov)
static Where whereWas;
static double leftAt;
static Ref leftVeh;
static Vec local(uintptr_t v, Vec w) {
    Vec o = vec(v, fLoc), f = vec(v, fFwd), r = vec(v, fRight), u = vec(v, fUp), d = w + o * -1;
    return {dot(d, f) / 100, dot(d, r) / 100, dot(d, u) / 100};
}
static std::string seatText(uintptr_t c) {
    char b[200];
    if (cSeat && api->is_a(classOf(c), cSeat))
        sprintf_s(b, "%s (seat %d, exit type %d, position type %d)", objName(c).c_str(), oSeatIdx >= 0 ? get<int>(c + oSeatIdx) : -1,
                  oSeatExit >= 0 ? get<uint8_t>(c + oSeatExit) : -1, oSeatPos >= 0 ? get<uint8_t>(c + oSeatPos) : -1);
    else sprintf_s(b, "%s (%s)", objName(c).c_str(), objName(classOf(c)).c_str());
    return b;
}
static void probeSeats(uintptr_t pawn) {
    if ((!kSeatExitFix && !(kInteractProbe && loggingOn())) || !pawn || !fRoot || !fAttachParent || !fCompLoc) return;
    Where w;
    if (api->is_a(classOf(pawn), cVeh)) { w.veh = pawn; w.driving = true; }
    else {
        uintptr_t root = 0; api->process_event(pawn, fRoot, &root);
        uintptr_t par = 0; if (root) api->process_event(root, fAttachParent, &par);
        if (par) { w.seat = par; w.veh = outerOf(par); if (!api->is_a(classOf(w.veh), cVeh)) w.veh = 0; }
    }
    if (w.veh) w.vi = get<int>(w.veh + L().obj_index, -1);
    if (w.seat) w.si = get<int>(w.seat + L().obj_index, -1);
    // the last place may be gone (a boat despawned or a rental ended while seated): forget it rather than call into it
    // 20 Nov 2026 (user: a sub leaving the water despawns, "multiple vehicles"): the plugins destroy nothing, so it is the
    // game -- log where the vehicle was the moment it vanished under the player, to find which of its rules fired
    static Vec wasLoc{}; static std::string wasCls; static double wasT = 0;
    if (whereWas.veh && !alive(Ref{whereWas.vi, whereWas.veh})) {
        Vec me = locOfActor(pawn);
        MT_LOG("vehicle gone under the player: %s, last seen %.1f s ago at %.0f %.0f %.0f; player now at %.0f %.0f %.0f",
               wasCls.c_str(), now_s - wasT, wasLoc.x, wasLoc.y, wasLoc.z, me.x, me.y, me.z);
        whereWas.veh = 0, whereWas.driving = false;
    } else if (whereWas.veh) { wasLoc = locOfActor(whereWas.veh); wasCls = objName(classOf(whereWas.veh)); wasT = now_s; }
    if (whereWas.seat && !alive(Ref{whereWas.si, whereWas.seat})) whereWas.seat = 0;
    if (w.veh != whereWas.veh || w.seat != whereWas.seat || w.driving != whereWas.driving) {
        Vec me = locOfActor(pawn);
        if (w.veh && isBoatClass(classOf(w.veh))) {
            Vec l = local(w.veh, me);
            if (w.driving) MT_LOG("seat probe: driving %s", objName(classOf(w.veh)).c_str());
            else if (w.seat) {
                Vec sw{}; api->process_event(w.seat, fCompLoc, &sw);
                Vec sl = local(w.veh, sw);
                MT_LOG("seat probe: sat in %s on %s; seat at %.1f %.1f %.1f, player at %.1f %.1f %.1f (boat frame, m)", seatText(w.seat).c_str(),
                       objName(classOf(w.veh)).c_str(), sl.x, sl.y, sl.z, l.x, l.y, l.z);
            }
        }
        if (!w.veh && whereWas.veh && isBoatClass(classOf(whereWas.veh)) && api->is_a(classOf(whereWas.veh), cVeh)) {
            Vec l = local(whereWas.veh, me);
            std::string from = whereWas.seat ? seatText(whereWas.seat) : std::string("the driver's seat");
            MT_LOG("seat probe: left %s of %s; player now at %.1f %.1f %.1f (boat frame, m)", from.c_str(), objName(classOf(whereWas.veh)).c_str(), l.x, l.y, l.z);
            quietBoat(whereWas.veh);   // 25 Nov: the game rebuilds the boat's bodies now -- stay off its physics
            leftAt = now_s; leftVeh = {get<int>(whereWas.veh + L().obj_index, -1), whereWas.veh};
            uintptr_t seat = whereWas.seat && cSeat && api->is_a(classOf(whereWas.seat), cSeat) ? whereWas.seat : whereWas.driving ? driverSeat(whereWas.veh) : 0;
            leftSeat = {seat ? get<int>(seat + L().obj_index, -1) : -1, seat};
            if (seat) fixExit(pawn, whereWas.veh, seat);
        }
        whereWas = w;
    }
    if (leftAt > 0 && now_s - leftAt > 1) {
        if (alive(leftVeh)) {
            Vec l = local(leftVeh.o, locOfActor(pawn));
            MT_LOG("seat probe: 1 s after leaving, player at %.1f %.1f %.1f (boat frame, m)", l.x, l.y, l.z);
            if (alive(leftSeat) && !whereWas.veh) fixExit(pawn, leftVeh.o, leftSeat.o);  // the game moved them again
        }
        leftAt = 0;
    }
}

static bool gameFocused() {   // the game's own window is the foreground one
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}
static void probeInteract(uintptr_t pawn) {
    if (!kInteractProbe || !loggingOn() || oIxTarget < 0 || oIxList < 0 || !cCharacter || !pawn || !api->is_a(classOf(pawn), cCharacter)) return;
    struct { uintptr_t data; int num, max; } a = get<decltype(a)>(pawn + oIxTarget + oIxList);
    std::vector<uintptr_t> now;
    for (int i = 0; a.data && i < a.num && i < 16; i++) now.push_back(get<uintptr_t>(a.data + 8ull * i));
    static bool keyWas;
    bool key = gameFocused() && (typing::down('E') || typing::down('F'));
    bool pressed = key && !keyWas;
    keyWas = key;
    if (now != ixWas) { ixWas = now; describeIx("targets changed", pawn); }
    else if (pressed) describeIx("E/F pressed", pawn);
}

// Traction and stability control off while the player drives a boat (the user via Arini, 2026-11-13: the boats fight for
// grip). They are the player's own settings (MotorTownUserSettings.TractionControllStrength / StabilityControllStrength;
// a vehicle has none of its own), so they are set to 0 on boarding and put back on leaving. The values are written to
// boats.ini first ([Boats] AssistsHeld), so a crash on board, or a settings save made while aboard, is undone at the next start.
static uintptr_t userSettings, fGetUserSettings, userSettingsCDO;
// 28 Nov 2026: and the steering assist. The steer probe (Boat_SuperYacht1, hands off the keys) read Steer 0 -> 0.030 -> 0
// -> 0.024 -> -0.007 -> 0.040: the game's assist counter-steering against the hull's rocking, and the SteeringWheel mesh
// is Steer x MaxSteeringWheelAngleDegree (450, Roll), so each blip was a 13 degree twitch. A boat has no tyres to slip.
static int oTcsStr = -1, oEscStr = -1, oSasStr = -1;
static bool kAssistsOff = true, assistsHeld;
static float heldTcs, heldEsc, heldSas;
static uintptr_t settingsObj() {
    if (userSettings && api->object(get<int>(userSettings + L().obj_index, -1)) == userSettings) return userSettings;
    uintptr_t r = 0;
    if (fGetUserSettings && userSettingsCDO) api->process_event(userSettingsCDO, fGetUserSettings, &r);
    return userSettings = r;
}
static void holdAssists(bool boat) {
    if (!kAssistsOff || oTcsStr < 0 || oEscStr < 0 || boat == assistsHeld) return;
    uintptr_t us = settingsObj();
    if (!us) return;
    wchar_t b[64];
    if (boat) {
        heldTcs = get<float>(us + oTcsStr); heldEsc = get<float>(us + oEscStr); heldSas = oSasStr >= 0 ? get<float>(us + oSasStr) : 0;
        swprintf_s(b, L"%g,%g,%g", heldTcs, heldEsc, heldSas);
        iniSet(INI, L"Boats", L"AssistsHeld", b, true);
        float zero = 0;
        wr(us + oTcsStr, &zero, 4); wr(us + oEscStr, &zero, 4);
        if (oSasStr >= 0) wr(us + oSasStr, &zero, 4);
        MT_LOG("aboard: traction control %.2f, stability control %.2f and steering assist %.2f off", heldTcs, heldEsc, heldSas);
    } else {
        wr(us + oTcsStr, &heldTcs, 4); wr(us + oEscStr, &heldEsc, 4);
        if (oSasStr >= 0) wr(us + oSasStr, &heldSas, 4);
        iniSet(INI, L"Boats", L"AssistsHeld", L"", true);
        MT_LOG("ashore: traction control %.2f, stability control %.2f and steering assist %.2f back", heldTcs, heldEsc, heldSas);
    }
    assistsHeld = boat;
}
// At start: a hold left by a crash is put back (only where the setting still reads 0, so a change since stays).
static void restoreHeldAssists() {
    std::wstring h = iniGet(INI, L"Boats", L"AssistsHeld");
    float t, e, sa = -1;   // a hold written before 28 Nov has no steering value
    if (h.empty() || swscanf_s(h.c_str(), L"%f,%f,%f", &t, &e, &sa) < 2) return;
    uintptr_t us = settingsObj();
    if (!us || oTcsStr < 0 || oEscStr < 0) return;
    if (get<float>(us + oTcsStr) == 0) wr(us + oTcsStr, &t, 4);
    if (get<float>(us + oEscStr) == 0) wr(us + oEscStr, &e, 4);
    if (sa >= 0 && oSasStr >= 0 && get<float>(us + oSasStr) == 0) wr(us + oSasStr, &sa, 4);
    iniSet(INI, L"Boats", L"AssistsHeld", L"", true);
    MT_LOG("assists put back from the last session: traction %.2f, stability %.2f, steering %.2f", t, e, sa);
}

static uintptr_t cPlayerCtrl;
static bool simulatesHere(uintptr_t v) {
    uintptr_t pc = 0;
    if (oMoveOwner >= 0) pc = get<uintptr_t>(v + oMoveOwner);
    if (pc) {  // a stale pointer is nobody: calling into it would take the game down
        int ix = get<int>(pc + L().obj_index, -1);
        if (ix < 0 || api->object(ix) != pc) pc = 0;
    }
    // Only a real player controller counts as the movement owner (2026-11-13 18:48: alone on a listen server, a respawned
    // tug's owner field held something that was not the local controller, and the boat was left unfloated).
    if (pc && cPlayerCtrl && !api->is_a(classOf(pc), cPlayerCtrl)) pc = 0;
    if (pc && fIsLocalCtrl) { bool local = false; api->process_event(pc, fIsLocalCtrl, &local); return local; }
    if (!fHasAuth) return true;  // shortcut: function missing (renamed in an update) -> the old single-player behaviour
    bool auth = false; api->process_event(v, fHasAuth, &auth);
    return auth;
}

// The cargo space (2026-11-15: "I can only put a single steel coil in the tug, so the space for cargo is not well
// defined"): the vehicle's own cargo space component -- how many slots it has.
static uintptr_t cCargoSpace;
static int oCargoSize = -1;
static std::unordered_map<uintptr_t, bool> cargoSaid;
static void logCargoSpace(uintptr_t v) {
    if (!fCompsByClass || !cCargoSpace) return;
    if (cargoSaid.count(v)) return;
    cargoSaid[v] = true;
    CompsParm p = {cCargoSpace, 0, 0, 0};
    api->process_event(v, fCompsByClass, &p);
    for (int i = 0; p.data && i < p.num && i < 16; i++) {
        uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
        if (!c) continue;
        int size = oCargoSize >= 0 ? get<int>(c + oCargoSize) : -1;
        MT_LOG("boat %s: the cargo space %s holds %d slot(s)", objName(classOf(v)).c_str(), objName(c).c_str(), size);
    }
}

// Deck and cabin lights (Arini's tug, 2026-11-12): plain UE lights, because the game re-aims every MTVehicleHeadLight
// along the car's beam. QX_DeckLight* follow the headlights, QX_CabinLight* the interior light (the headlights when the
// boat has no interior light). "On" = any of the vehicle's own Headlights / InteriorLights components visible and lit.
static uintptr_t fIsVis;
static int oHeadArr = -1, oInteriorArr = -1;
struct QxLights { std::vector<Ref> deck, cabin; int deckWas = -1, cabinWas = -1; };
static std::unordered_map<uintptr_t, QxLights> qxLights;
static int anyLit(uintptr_t v, int oArr) {  // -1: the vehicle has none of that kind
    if (oArr < 0) return -1;
    uintptr_t arr = get<uintptr_t>(v + oArr);
    int n = get<int>(v + oArr + 8);
    if (!arr || n <= 0) return -1;
    for (int i = 0; i < n && i < 32; i++) {
        uintptr_t c = get<uintptr_t>(arr + 8ull * i);
        if (!c) continue;
        bool vis = false;
        api->process_event(c, fIsVis, &vis);
        if (vis && (oIntensity < 0 || get<float>(c + oIntensity) > 0)) return 1;
    }
    return 0;
}
static void qxSwitch(std::vector<Ref>& list, int on, int& was) {
    if (on == was) return;
    was = on;
    struct { bool vis, kids; } p = {on != 0, false};
    for (auto& r : list) if (alive(r)) api->process_event(r.o, fSetVis, &p);
}
// The interior light's switch: MTVehicle.InteriorLights holds MTVehicleInteriorLight *actors* (not light components),
// each with bLightOn. When that list is empty (Arini's tug: the Kuda's FrontDomeLightSlot carries the dome light as a
// child actor), the MTVehicleInteriorLight actors attached to the boat are used, found once a few seconds.
// -1: the boat has no interior light at all.
static uintptr_t cInteriorLight;
static int oILOn = -1;
static std::unordered_map<uintptr_t, std::pair<DWORD, std::vector<Ref>>> domeLights;
static int interiorOn(uintptr_t v) {
    if (oILOn < 0) return -1;
    std::vector<uintptr_t> ls;
    if (oInteriorArr >= 0) {
        uintptr_t arr = get<uintptr_t>(v + oInteriorArr);
        for (int i = 0, n = get<int>(v + oInteriorArr + 8); arr && i < n && i < 32; i++) if (uintptr_t a = get<uintptr_t>(arr + 8ull * i)) ls.push_back(a);
    }
    if (ls.empty() && fAttachedActors && cInteriorLight) {
        auto& d = domeLights[v];
        DWORD now = GetTickCount();
        bool stale = !d.first || now - d.first > 5000;
        for (auto& r : d.second) stale |= !alive(r);
        if (stale) {
            d.first = now | 1; d.second.clear();
            AttachedParm q = {0, 0, 0, true, true};
            api->process_event(v, fAttachedActors, &q);
            for (int i = 0; q.data && i < q.num && i < 64; i++) {
                uintptr_t a = get<uintptr_t>(q.data + 8ull * i);
                if (a && api->is_a(classOf(a), cInteriorLight)) d.second.push_back({get<int>(a + L().obj_index, -1), a});
            }
        }
        for (auto& r : d.second) if (alive(r)) ls.push_back(r.o);
    }
    if (ls.empty()) return -1;
    for (uintptr_t a : ls) if (get<uint8_t>(a + oILOn) & 1) return 1;
    if (oToggles >= 0 && elsewhere(v)) {   // the switch, as replicated: ToggleFunctions, a bool per EMTVehicleToggleFunction
        const int interior = 3;            // EMTVehicleToggleFunction::InteriorLight
        uintptr_t on = get<uintptr_t>(v + oToggles);
        if (on && get<int>(v + oToggles + 8) > interior && get<uint8_t>(on + interior)) return 1;
    }
    return 0;
}

// The beams apart (22 Nov 2026): bHighBeamOnly only drops a lamp's shadow and fog, the game lights every headlight on
// Low AND High. A high-beam lamp shows on High only; the low beams stay on with it (the user, 22 Nov: "both"). The game
// shows them all again at each change of mode, so this only ever hides. Boats without a high-beam lamp are left to the game.
static int oHeadMode = -1, oHighOnly = -1;
static void beams(uintptr_t v) {
    if (oHeadMode < 0 || oHighOnly < 0 || oHeadArr < 0 || !fIsVis || !fSetVis) return;
    int mode = get<uint8_t>(v + oHeadMode);  // EMTHeadLightMode: 1 Low, 2 High
    if (mode != 1 && mode != 2) return;
    uintptr_t arr = get<uintptr_t>(v + oHeadArr);
    int n = get<int>(v + oHeadArr + 8);
    if (!arr || n <= 0 || n > 32) return;
    uintptr_t lamp[32];
    bool high[32], any = false;
    for (int i = 0; i < n; i++) {
        lamp[i] = get<uintptr_t>(arr + 8ull * i);
        high[i] = lamp[i] && get<uint8_t>(lamp[i] + oHighOnly);
        any |= high[i];
    }
    if (!any || mode != 1) return;
    for (int i = 0; i < n; i++) {
        if (!lamp[i] || !high[i]) continue;
        bool vis = false;
        api->process_event(lamp[i], fIsVis, &vis);
        if (!vis) continue;
        struct { bool vis, kids; } p = {false, true};
        api->process_event(lamp[i], fSetVis, &p);
    }
}

// water3 (25 Dec 2026, the user: the ship spotlights, the yacht's most, go and come back with where the player looks): a
// light component cannot be culled by the view, so something switches them. MTVehicle keeps LOD2/3/4UnregisterComponents
// (Transient, filled by the game) and unregisters those at its vehicle LOD, which UMTVehicleLOD works out each HUD draw --
// a 145 m hull's origin leaves the screen when you look ahead from its bow. A boat's lights stay registered: at LOD0
// (so nothing is dropped while it is unregistered, the game would never register it again) every light component is taken
// out of those lists, once per boat and again if the game refills them. [Boats] KeepLightsRegistered=0: the game's way.
static bool kKeepLights = true;
static uintptr_t fVehLOD;
static int oLodUnreg[3] = {-1, -1, -1};
static void keepLightsRegistered(uintptr_t v) {
    if (!kKeepLights || !fVehLOD || !cLightComp) return;
    unsigned char lod[8] = {0};
    api->process_event(v, fVehLOD, lod);
    if (lod[0] != 0) return;
    static std::unordered_map<uintptr_t, int> told;
    int took = 0, left = 0;
    for (int k = 0; k < 3; k++) {
        if (oLodUnreg[k] < 0) continue;
        uintptr_t arr = get<uintptr_t>(v + oLodUnreg[k]);
        const int n = get<int>(v + oLodUnreg[k] + 8);
        if (!arr || n <= 0 || n > 4096) continue;
        int w = 0;
        for (int i = 0; i < n; i++) {
            const uintptr_t c = get<uintptr_t>(arr + 8ull * i);
            if (c && api->is_a(classOf(c), cLightComp)) { took++; continue; }
            if (w != i) wr(arr + 8ull * w, &c, 8);
            w++;
        }
        if (w != n) wr(v + oLodUnreg[k] + 8, &w, 4);
        left += w;
    }
    if (took && told[v]++ < 3) MT_LOG("boat %s: %d light(s) kept out of its vehicle-LOD unregister lists (%d other component(s) stay)", objName(classOf(v)).c_str(), took, left);
}
static void deckLights(uintptr_t v) {
    keepLightsRegistered(v);
    if (!fIsVis || !fSetVis || !fCompsByClass || !cLightComp) return;
    int idx = get<int>(v + L().obj_index, -1);
    auto it = qxLights.find(v);
    if (it == qxLights.end() || (!it->second.deck.empty() && it->second.deck[0].o && !alive(it->second.deck[0]))) {
        QxLights q;
        CompsParm p = {cLightComp, 0, 0, 0};
        api->process_event(v, fCompsByClass, &p);
        for (int i = 0; p.data && i < p.num && i < 128; i++) {
            uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
            if (!c) continue;
            std::string n = objName(c);
            Ref r{get<int>(c + L().obj_index, -1), c};
            if (n.rfind("QX_DeckLight", 0) == 0) q.deck.push_back(r);
            else if (n.rfind("QX_CabinLight", 0) == 0) q.cabin.push_back(r);
        }
        if (!q.deck.empty() || !q.cabin.empty()) MT_LOG("boat %s #%d: %zu deck light(s), %zu cabin light(s) switched", objName(classOf(v)).c_str(), idx, q.deck.size(), q.cabin.size());
        it = qxLights.insert_or_assign(v, q).first;
    }
    QxLights& q = it->second;
    if (q.deck.empty() && q.cabin.empty()) return;
    int head = anyLit(v, oHeadArr), in = interiorOn(v);
    static std::unordered_map<uintptr_t, int> told;
    if (!told.count(v)) { told[v] = 1; MT_LOG("boat %s: cabin lights %s", objName(classOf(v)).c_str(), in < 0 ? "dark (no interior light found)" : "follow the interior light"); }
    qxSwitch(q.deck, head > 0, q.deckWas);
    // 2026-11-13, the user: cabin lights follow the interior-light switch, not the engine. A boat with no interior light
    // keeps them dark (they used to fall back to the headlights, which come on with the engine).
    qxSwitch(q.cabin, in > 0, q.cabinWas);
}

// A fireboat fills its water tank from the sea (Arini's tug "WaterTank", Brutus_FireEngine's tanker cargo space,
// AllowedFuelTypes [Water]): while the boat floats, an empty or water tank tops up to its DumpVolume in [Boats]
// TankFillSeconds (60). Values are logged once so the units can be checked against the fire engine's own pump.
// shortcut: written where the boat is simulated; the tank's Net_ fields replicate from the server, so on a dedicated
// server without this plugin a client's top-up is overwritten. Fine for single player and a listen-server host.
static int oLoadedType = -1, oLoadedVol = -1, oDumpVol = -1;
static double kTankFill = 60;
static std::unordered_map<uintptr_t, Ref> waterTank;  // vehicle -> its "WaterTank" (o 0 = it has none)
static void fillTank(uintptr_t v) {
    if (!cCargoSpace || oLoadedType < 0 || oLoadedVol < 0 || oDumpVol < 0 || kTankFill <= 0) return;
    auto it = waterTank.find(v);
    if (it == waterTank.end() || (it->second.o && !alive(it->second))) {
        Ref t{-1, 0};
        CompsParm p = {cCargoSpace, 0, 0, 0};
        api->process_event(v, fCompsByClass, &p);
        for (int i = 0; p.data && i < p.num && i < 32; i++) {
            uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
            if (c && objName(c).rfind("WaterTank", 0) == 0) { t = {get<int>(c + L().obj_index, -1), c}; break; }
        }
        if (t.o) MT_LOG("boat %s: water tank found, %.2f of %.2f (type %d)", objName(classOf(v)).c_str(), get<float>(t.o + oLoadedVol), get<float>(t.o + oDumpVol), get<uint8_t>(t.o + oLoadedType));
        it = waterTank.insert_or_assign(v, t).first;
    }
    uintptr_t t = it->second.o;
    if (!t) return;
    uint8_t type = get<uint8_t>(t + oLoadedType);
    if (type != 0 && type != 3) return;  // something else in it: leave it
    float cap = get<float>(t + oDumpVol), vol = get<float>(t + oLoadedVol);
    if (cap <= 0 || vol >= cap) return;
    float nv = (float)(vol + cap * dt / kTankFill);
    nv = nv > cap ? cap : nv;
    const uint8_t water = 3;  // EMTCargoSpaceLoadedItemType::Water
    if (type != water) wr(t + oLoadedType, &water, 1);
    wr(t + oLoadedVol, &nv, sizeof nv);
}

// Cannon probe (Arini, 2026-11-13: the tug's water cannon turns about the wrong point). [Boats] CannonProbe=1: once a
// second while WaterCannon_Yaw turns (its relative rotation changed), log its relative location/rotation, world
// location, the world location of its socket WaterCannon_Yaw, its attach parent, collision and physics state.
// (BodyInstance.WeldParent is not reflected; collision + simulating stand in for "welded".)
static bool kCannonProbe;
static uintptr_t fSocketLoc, fCollEnabled;
static int oRelLoc = -1, pSockName = -1, pSockRet = -1;
static void quayGear(uintptr_t v);   // quay_gear.hpp: the big ships' stairs and ramp rest on what they touch
static void stairs3Gear(uintptr_t v);   // stairs3.hpp: the container ship's stairs as on the tug
#include "hatch_rams.hpp"   // 20 Dec 2026: the trawler hatch lid's rams, aimed every frame
static uint32_t sockName;
struct CannonSeen { Ref c{-1, 0}; bool looked = false; double rot[3] = {1e9, 1e9, 1e9}; Vec dir{9, 9, 9}; double at = 0; };
static uintptr_t fCompFwd;
static std::unordered_map<uintptr_t, CannonSeen> cannons;
// The prop probe runs once per boat: the wheels that carry a propeller, and where their tube sits.
static std::unordered_map<uintptr_t, bool> propsProbed;
static void probePropsOnce(uintptr_t v) {
    if (propsProbed.count(v)) return;
    propsProbed[v] = true;
    probeProps(v, classOf(v));
}

static void probeCannon(uintptr_t v) {
    if (!kCannonProbe || !loggingOn() || !fCompsByClass || !cSceneComp || oRelRot < 0 || oRelLoc < 0) return;
    CannonSeen& cs = cannons[v];
    if (!cs.looked || (cs.c.o && !alive(cs.c))) {
        cs.looked = true; cs.c = {-1, 0};
        CompsParm p = {cSceneComp, 0, 0, 0};
        api->process_event(v, fCompsByClass, &p);
        for (int i = 0; p.data && i < p.num && i < 512; i++) {
            uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
            if (c && objName(c) == "WaterCannon_Yaw") { cs.c = {get<int>(c + L().obj_index, -1), c}; break; }
        }
        MT_LOG("cannon probe on %s: %s", objName(classOf(v)).c_str(), cs.c.o ? "WaterCannon_Yaw found" : "no WaterCannon_Yaw");
    }
    if (!cs.c.o || now_s - cs.at < 1) return;
    double rot[3], loc[3];
    rd(cs.c.o + oRelRot, rot, 24); rd(cs.c.o + oRelLoc, loc, 24);
    // Its facing in the boat's own frame (Arini, r13d: RelativeRotation never changes, so how does the door turn it?):
    // the world forward vector seen from the boat, so the boat rocking on waves is not a turn.
    Vec fw{}; if (fCompFwd) api->process_event(cs.c.o, fCompFwd, &fw);
    Vec bf = vec(v, fFwd), br_ = vec(v, fRight), bu = vec(v, fUp);
    Vec dir{dot(fw, bf), dot(fw, br_), dot(fw, bu)};
    bool turned = fabs(rot[0] - cs.rot[0]) + fabs(rot[1] - cs.rot[1]) + fabs(rot[2] - cs.rot[2]) > 0.05
               || dot(dir + cs.dir * -1, dir + cs.dir * -1) > 0.0001;  // ~0.5 degrees
    memcpy(cs.rot, rot, 24);
    cs.dir = dir;
    if (!turned) return;
    double heading = atan2(dir.y, dir.x) * 57.29578, elev = asin(dir.z > 1 ? 1 : dir.z < -1 ? -1 : dir.z) * 57.29578;
    cs.at = now_s;
    Vec w{}; if (fCompLoc) api->process_event(cs.c.o, fCompLoc, &w);
    Vec sock{};
    if (fSocketLoc && pSockName >= 0 && pSockRet >= 0) {
        alignas(16) unsigned char q[0x40] = {0};
        memcpy(q + pSockName, &sockName, 4);
        api->process_event(cs.c.o, fSocketLoc, q);
        memcpy(&sock, q + pSockRet, 24);
    }
    uintptr_t par = 0; if (fAttachParent) api->process_event(cs.c.o, fAttachParent, &par);
    int coll = -1; if (fCollEnabled) { unsigned char q[0x10] = {0}; api->process_event(cs.c.o, fCollEnabled, q); coll = q[0]; }
    unsigned char sim[0x20] = {0}; if (fIsSim) api->process_event(cs.c.o, fIsSim, sim);
    Vec sl = local(v, sock), wl = local(v, w);
    MT_LOG("cannon: rel loc %.1f %.1f %.1f rot p%.1f y%.1f r%.1f | facing (boat frame) heading %.1f elev %.1f | world (boat frame, m) %.2f %.2f %.2f | socket WaterCannon_Yaw %.2f %.2f %.2f | parent %s | collision %d simulating %d",
           loc[0], loc[1], loc[2], rot[0], rot[1], rot[2], heading, elev, wl.x, wl.y, wl.z, sl.x, sl.y, sl.z, par ? objName(par).c_str() : "none", coll, sim[oSimRet < 0 ? 0 : oSimRet]);
}

// Frame cost (2026-11-13, the user: "consume even less resources for frames", after the performance research):
//  - bookkeeping (lights, assists, idle governor, ownership probe, layout dump) runs 10 times a second per boat,
//    staggered, not every frame; beacons every frame only near a player, the radar only near a player;
//  - a boat nobody drives, settled (under 0.5 m/s) for 5 s and more than [Boats] FarSleepMeters (500) from every
//    player, has its body put to sleep and costs nothing until a player comes near, someone drives it, or it is
//    knocked awake. On a dedicated server with nobody near, every parked boat sleeps.
static std::unordered_map<uintptr_t, std::pair<int, double>> lightestMass;  // boat -> its object index, lightest mass
struct BoatRun {
    double house = 0, settledSince = 0, nearM = 1e9;
    double surfAvg = 0, surfAvgAt = 0;
    double inEase = 0, cvAt = 0, pushA = 0; Vec cvPrev{}; double yawPrev = 0;   // tug2 r3: the eased throttle; the contact clip's last tick   // tug2 r3: the sea's slow mean under the hull (tau 20 s), the level the wave response is cut toward
    bool asleep = false, idling = false, floodRead = false, liftChecked = false;
    double liftAt = -1e9;      // 29 Dec: the last try to put it back on the water
    Vec liftLoc{};             // r16: where the last float tick found it (a jump of 20 m re-arms the lift check)
    const char* why = nullptr;
    double whySaidAt = 0; int flips = 0;   // stopped(): the log of why, rate-limited
    double swY = 0; long long swAt = 0;      // ownSteeringWheel(): the eased steer the wheel shows
    double wakeAt = 0, airAt = 0; bool inAir = false;   // wakeNote(): the trail it leaves
    double propSprayAt = 0, propFoamAt = 0;   // tug2 r7: a screw breaking the surface
    double wakeBorn = 0, fastSince = 0, noteAt = 0; Vec notePt{};   // wake2: the chain
    int chain[6] = {0, 0, 0, 0, 0, 0}, lastSlot[6] = {-1, -1, -1, -1, -1, -1}; Vec lastPt[6] = {};   // r5: one chain per hull; r7: per waterline slot
    int headSlot[6] = {-1, -1, -1, -1, -1, -1};         // r14: each chain's live point at the bow (rewritten every tick)
    // r17: what the wake is laid from, eased over time (frame-rate independent): the way it moves, the share of the hull the
    // surface cuts, and the hull's wet span (front/back contact, in half lengths). -1 share = not started.
    double wkVx = 0, wkVy = 0, wkShare = -1, wkFront = 1, wkBack = -1, wkLeft = -1, wkRight = 1;
    double keySt = 0;                                   // r2: the steer from the keys, ramped
    double engK = 1, engAt = -1; bool engSaid = false;  // engine: installed power over the factory engine's (enginePowerK)
    double ballastT = -1, ballastSaid = -1;             // ships2: tonnes of ballast water held now (eased), last logged
    bool flatHidden = false;                            // r6: its WaterBodies emptied for the game (the flat sea)
    bool sliding = false;                               // r6: laying foam from the leading side too (wakeNote)
    double wlR = -1, wlL = -1, wlAt = 0;
    bool ringBorn = false;                              // r9: its spawn ring was pushed
    bool slipping = false;                              // r11: the clutch held open against a dragged-down engine
    int refills = 0; double refillSaid = 0;             // r11: how often the game listed the sea again (diagnostic)
    double ringSub = 0, ringSubAt = 0, ringAt = 0;      // r10: the slam detector (last share under, when, last ring)                // r8: the hull's half beam AT the drawn waterline, right / left (cm, eased; -1 unknown)
    double engOnAt = 0, thrAt = 0, drownedAt = 0, starterAt = 0, coveredSince = 0; bool drowned = false, wasRunning = false; double deadSince = 0, clutch = 0;   // r2/r4/r5: an engine the game cut
    Vec wantPrev{0, 0, 1}; double wantAt = 0;           // the swell's plane last frame (waves3: the tilt damping follows it)
    double capsizedSince = 0, flood = 0, outSince = 0, lastSub = 0;  // flooding: 0 dry .. 1 full of water
    double floatingSince = 0;  // when this plugin last began floating it without a break (0: not floating it now)
    uint64_t switches = 0;     // its switches as last acted on (switchesOf)
    double water = 0, saidWater = 0;  // overload flooding: the share of its lift lost to water shipped over the deck (0..0.6)
    Vec floatedFrom{};         // where that was: capsize is judged only once it has moved 20 m across from here
    // multiplayer
    int idx = -1;              // who it is: addresses are reused
    uintptr_t cls = 0;
    bool known = false, here = false, floodSaved = false, waterKnown = false;
    Vec loc{}, watchedLoc{};
    Vec odoAt{}; double odoKm = -1;   // odometer(): where it was last counted from, what was written
    double watchSince = 0, watchedAt = 0, sunkSince = 0, steadySince = 0, drawSum = 0, blinkAt = 0, yawWas = 0;
    int drawN = 0;
    double showThr = 0, showSteer = 0;   // a boat simulated elsewhere: what its moving parts show
    double driftSaid = -1e9;             // drift: the wave-drift log line, every 15 s while a player is near
    int showDir = 1, showPlanes = 0;
};
// Flooding (the user, 2026-11-13): a boat that truly capsizes -- past ~100 degrees, in the water, for [Boats]
// CapsizeSeconds (5) straight, not a roll that comes back -- fills with water: its lift drains over [Boats]
// FloodSeconds (60, for a 40 t boat; sqrt of its weight, so the ship ~3 min, a small boat seconds) down to
// FloodedLift (0.6 of its weight), so it goes to the sea floor. No righting help while flooded. It stays flooded --
// saved in boats.ini [Flooded] by Net_VehicleId -- until it is pulled fully out of the water for 3 s; then it drains.
static double kCapsizeSecs = 5, kFloodSecs = 60, kFloodedLift = 0.6, kCapsizeAfterM = 20;
static int oNetVehId = -1;
static std::unordered_map<uintptr_t, BoatRun> runs;
static std::unordered_map<uintptr_t, BoatRun>& runsRef() { return runs; }
// 25 Nov 2026 (the four crashes): when the driver leaves a boat the game stops simulating it and REBUILDS its bodies
// -- the body diag shows the components flip between welded and simulating and some disappear. Chaos is still solving
// with the old shapes, and the game's own tyre code reads a pointer into the vehicle's part data that the rebuild has
// already freed. This plugin writes to that body every frame (the propeller's impulse), so it keeps off the physics for
// a moment after such a change: three seconds covers the rebuild and the solve that follows it.
static std::unordered_map<uintptr_t, double> quietUntil;
static void quietBoat(uintptr_t v) {
    if (!v || !api) return;
    // 26 Nov 2026 review: 3 s was a free fall -- buoyancy and drag are impulses too, gravity is not. The 08:52 log: the
    // Fisher went 19% under -> 100% under at 34 km/h -> 67 km/h (exactly g) in the 3 s after its driver left, then shot
    // back up and slid off astern at 54 km/h. A quarter second (31 cm of fall) still covers the rebuild frame.
    quietUntil[v] = now_s + 0.25;
    MT_LOG("boat %s: its bodies changed -- the plugin leaves its physics alone for 0.25 s", objName(classOf(v)).c_str());
}
static bool quietFor(uintptr_t v) {
    if (!v) return false;
    auto it = quietUntil.find(v);
    return it != quietUntil.end() && now_s < it->second;
}
static std::vector<Vec> players;  // player pawns: the local one on a client, every player's on a server
static double kNearM = 500, kFarSleepM = 500;
static uintptr_t fGetPC, fSleepBody, fBodyAwake;
static int oCtrlPawn = -1;
static void refreshPlayers() {
    static double at;
    if (now_s - at < 0.5 && now_s >= at) return;
    at = now_s;
    players.clear();
    if (!alive(ctxVeh) || !fGetPC || oCtrlPawn < 0) return;
    for (int i = 0; i < 64; i++) {
        struct { uintptr_t ctx; int i; uintptr_t ret; } p = {ctxVeh.o, i, 0};
        api->process_event(gameplayCDO, fGetPC, &p);
        if (!p.ret) break;
        if (uintptr_t pawn = get<uintptr_t>(p.ret + oCtrlPawn)) players.push_back(vec(pawn, fLoc));
    }
}
static double nearestPlayerM(Vec at) {
    double best = 1e9;
    for (auto& p : players) { Vec d = p + at * -1; double m = sqrt(dot(d, d)) / 100; if (m < best) best = m; }
    return best;
}

// Why a boat is not being floated, logged when it changes (2026-11-13 server test: boats sat silent, no reason shown).
static void stopped(uintptr_t v, const char* why) {
    BoatRun& br = runs[v];
    if (why) br.floatingSince = 0;
    if (br.why == why) return;
    br.why = why;
    logCargoSpace(v);
    // 27 Nov round 7: the game flipped a parked coaster's physics on and off 9-10 times a second for a minute (568
    // lines); the flips are counted and said at most every 3 s, with how many there were
    br.flips++;
    if (why && (now_s - br.whySaidAt >= 3 || now_s < br.whySaidAt)) {
        Vec at = vec(v, fLoc);
        MT_LOG("boat %s at %.0f %.0f %.0f: not floated -- %s (%d change(s) in %.1f s)", objName(classOf(v)).c_str(), at.x, at.y, at.z, why,
               br.flips, br.whySaidAt > 0 ? now_s - br.whySaidAt : 0.0);
        br.whySaidAt = now_s; br.flips = 0;
    }
}
// ---- multiplayer: what every machine does with every boat ----
// 22 Nov 2026 (user: "make sure things are syncing up very well in multiplayer"). One machine simulates a boat: the
// driver's, else the server. All the others used to do nothing with it. Nothing is sent by the plugin; they work from
// what the game replicates (read out of the exe's property flags: the vehicle's engine, cold state and seats, its
// Throttle and Steer, the pawn's PlayerState, its movement):
//   show    the lights, beams, beacons, radar, rudders, planes and propellers (boatVisuals)
//   watch   capsize flooding, water shipped over the deck, salvage and a submarine's neutral trim, by the same rules on
//           the same posture and draft, so whoever takes the boat over carries on from the same state (watchBoat)
// shortcut: the watch knows only the sea (a boat on a lake keeps what its driver's machine knows), and who saw nothing
// can only tell a flood from the draft. A replicated value of the plugin's own is the fix if that is not enough.
static const char* kElsewhere = "simulated elsewhere (its driver's machine)";
static bool dedicatedServer() {   // by the exe's name: true from the first call on, no vehicle needed
    static const bool d = [] { wchar_t exe[MAX_PATH] = {0}; GetModuleFileNameW(nullptr, exe, MAX_PATH); return wcsstr(exe, L"MotorTownServer") != nullptr; }();
    return d;
}
// Setting a client-cooked mesh crashed the dedicated server (16 Nov 2026); nothing we put on a boat or a crane needs one there.
static uintptr_t setMeshFn() { return dedicatedServer() ? 0 : api->find_object("Function", "SetStaticMesh", "StaticMeshComponent"); }
// Everything kept by a boat's address. Remote boats come and go with net relevancy, so addresses are reused all the time.
static void forgetBoat(uintptr_t v) {
    ballast.erase(v); subTank.erase(v); subHoldZ.erase(v); subPitch.erase(v); lightestMass.erase(v); notHere.erase(v);
    ignitionWas.erase(v); boosted.erase(v); qxLights.erase(v); domeLights.erase(v);
    beacons.erase(v); beaconWas.erase(v); beaconGreen.erase(v); radars.erase(v); partsOf.erase(v);
    waterTank.erase(v); cannons.erase(v); propsProbed.erase(v); surfCache.erase(v); hulls.erase(v); centred.erase(v);
    quietUntil.erase(v);
}
// The boat's state; a fresh one for a new actor at a reused address, none for what is no longer a vehicle (the list is
// up to 5 s old).
static BoatRun* boatRun(uintptr_t v) {
    const int idx = get<int>(v + L().obj_index, -1);
    const uintptr_t cls = classOf(v);
    auto it = runs.find(v);
    if (it != runs.end() && it->second.idx == idx && it->second.cls == cls) return &it->second;
    if (idx < 0 || !cls || !api->is_a(cls, cVeh)) return nullptr;
    forgetBoat(v);
    BoatRun& br = runs[v];
    br = BoatRun{};
    br.idx = idx; br.cls = cls;
    br.house = now_s - 0.1 + (idx % 10) * 0.01;   // so many boats do not all do their housekeeping in one frame
    return &br;
}
// Who simulates it has changed. What was learnt stays.
static void handover(uintptr_t v, BoatRun& br, bool here) {
    const bool first = !br.known;
    br.known = true; br.here = here;
    notHere[v] = !here;
    br.asleep = br.idling = false;
    br.settledSince = 0;
    if (here) {
        // watched for a while, the boat itself said what state it is in: that beats this machine's own saved [Flooded]
        if (!first && br.watchSince > 0 && now_s - br.watchSince > 5) {
            br.floodRead = br.waterKnown = true;
            MT_LOG("boat %s: taken over here as it was seen -- flood %.0f%%, shipped water %.0f%%", objName(br.cls).c_str(), 100 * br.flood, 100 * br.water);
        }
        br.watchSince = 0;
    } else {
        br.watchSince = now_s; br.watchedAt = br.sunkSince = br.steadySince = 0;
        if (br.why != kElsewhere) {
            br.why = kElsewhere;
            MT_LOG("boat %s: not floated -- %s", objName(br.cls).c_str(), kElsewhere);
        }
    }
}
// The boat's own weight, the same on every machine when [Boats.<class>] LightMassT gives it (whole tonnes do not matter:
// it is never more than the boat weighs now). Without it, the lightest this machine has seen it.
static double ownWeight(uintptr_t v, double m) {
    auto& lm = lightestMass[v];
    const int vi = get<int>(v + L().obj_index, -1);
    if (lm.first != vi || lm.second <= 0 || m < lm.second) lm = {vi, m};  // a new boat at a reused address starts afresh
    const double lightKg = classNum(classOf(v), L"LightMassT", 0) * 1000;
    return lightKg > 0 ? (lightKg < m ? lightKg : m) : lm.second;
}
static void saveFlood(uintptr_t v, BoatRun& br, bool on) {
    br.floodSaved = on;
    long long id = oNetVehId >= 0 ? get<long long>(v + oNetVehId) : 0;
    if (id > 0) iniSet(INI, L"Flooded", std::to_wstring(id).c_str(), on ? L"1" : L"", true);
}
// save: only the simulating machine writes [Flooded]
static void capsize(uintptr_t v, BoatRun& br, Vec loc, double uz, double m0, double step, bool save) {
    double mx = loc.x - br.floatedFrom.x, my = loc.y - br.floatedFrom.y;
    bool settledIn = sqrt(mx * mx + my * my) > kCapsizeAfterM * 100;
    if (br.flood < 1) {
        bool over = settledIn && uz < -0.17 && br.lastSub > 0.2;  // past ~100 degrees (its own up vector), in the water
        const double secs = kFloodSecs * sqrt(m0 / 40000 > 0.01 ? m0 / 40000 : 0.01);
        if (br.flood > 0) br.flood += step / secs;  // once started it keeps filling
        else if (over) {
            if (br.capsizedSince == 0) br.capsizedSince = now_s;
            if (now_s - br.capsizedSince > kCapsizeSecs) {
                br.flood = 1e-6;
                MT_LOG("boat %s: capsized -- flooding over ~%.0f s; it will sink", objName(br.cls).c_str(), secs);
            }
        } else br.capsizedSince = 0;
        if (br.flood > 1) br.flood = 1;
    }
    if (save && br.flood > 0 && !br.floodSaved) saveFlood(v, br, true);
}
// salvage: flooded and pulled fully out of the water for 3 s -> drained, floats again
static void salvage(uintptr_t v, BoatRun& br, double sub) {
    if (sub < 0.02) {
        if (br.outSince == 0) br.outSince = now_s;
        if (now_s - br.outSince > 3) {
            br.flood = 0; br.capsizedSince = 0; br.outSince = 0;
            saveFlood(v, br, false);
            MT_LOG("boat %s: pulled out of the water -- drained, it floats again", objName(br.cls).c_str());
        }
    } else br.outSince = 0;
}
// Overload flooding (22 Nov 2026, user: "a low chance to sink at high load if it tilts too much"). Only for a hull with
// [Boats.<class>] DesignLoadT (tonnes of cargo it is built for). Over that load AND tilted past FloodHeelDeg (heel and
// pitch together, from its up vector) or with the deck edge under, it ships water: up to 0.6 of its lift is lost, at
// FloodRate per second x how far past the angle (full 10 deg past it) x how far over the load (full at +20%). Back
// under either line the pumps win, at half that rate, so a heel caught early recovers; a deep one runs away and sinks.
static void shipWater(BoatRun& br, double dl, double m, double m0, double uz, int deckUnder, double sub, double step) {
    double load = (m - m0) / 1000, over = load / dl - 1;
    double tilt = acos(uz > 1 ? 1 : uz < -1 ? -1 : uz) * 57.2957795, thr = classNum(br.cls, L"FloodHeelDeg", 18);
    double rate = classNum(br.cls, L"FloodRate", 0.01);
    double sev = (tilt - thr) / 10; sev = sev < 0 ? 0 : sev > 1 ? 1 : sev;
    if (deckUnder && sev < 0.5) sev = 0.5;
    double ov = over / 0.2; ov = ov < 0 ? 0 : ov > 1 ? 1 : ov;
    double was = br.water;
    if (sev > 0 && ov > 0) br.water += rate * sev * ov * step;
    else br.water -= rate * 0.5 * step;
    br.water = br.water < 0 ? 0 : br.water > 0.6 ? 0.6 : br.water;
    if ((was == 0) != (br.water == 0) || fabs(br.water - br.saidWater) >= 0.05) {
        br.saidWater = br.water;
        MT_LOG("ship %s: %s -- lift lost %.0f%%, load %.0f t of %.0f t design (%+.0f%%), tilt %.1f deg (flood past %.0f), deck edge under at %d of 6, %.0f%% under",
               objName(br.cls).c_str(), br.water > was ? (was == 0 ? "shipping water" : "flooding") : (br.water == 0 ? "pumped dry" : "pumping out"),
               100 * br.water, load, dl, 100 * over, tilt, thr, deckUnder, 100 * sub);
    }
}
static double yawOf(Vec f) { return atan2(f.y, f.x); }
// Ten times a second near a player, once a second far from all of them.
static void watchBoat(uintptr_t v, BoatRun& br) {
    const Vec loc = br.loc;
    double step = br.watchedAt > 0 ? now_s - br.watchedAt : 0;
    if (step < 0 || step > 3) step = 0;
    const Vec was = br.watchedLoc, moved = loc + was * -1;
    br.watchedAt = now_s; br.watchedLoc = loc;
    if (step > 0 && dot(moved, moved) > 10000.0 * 10000.0) {
        // 100 m in one look is the game putting it somewhere (a summon, a respawn): a fresh boat, as on the machine that asked
        br.flood = br.water = br.capsizedSince = 0;
        br.floatedFrom = loc;
        br.sunkSince = br.steadySince = 0;
        step = 0;
    }
    const Vec vel = step > 0 ? moved * (1 / step) : Vec{};
    const double speed = sqrt(dot(vel, vel));
    const bool sub = classNum(br.cls, L"Submarine", 0) > 0;
    const bool driven = oPawnPS >= 0 && get<uintptr_t>(v + oPawnPS) != 0;
    const bool needFwd = sub && br.nearM < kNearM;
    const Tune T = tuneFor(br.cls);
    const double k = T.buoy * kBuoyScale * T.scale;
    if (sub && driven) {
        // somebody else has the helm: its tanks and planes are theirs, so whoever is next here starts in trim
        subTank.erase(v); subPitch.erase(v);
        ballast[v] = 1.0 / (k > 0.01 ? k : 0.01);             // once driven, undriven it hovers (as on the driver's machine)
    }
    Vec f{};
    if (needFwd) {   // under water the game passes no pedal and no steering: shown from the way it moves
        api->process_event(v, fFwd, &f);
        const double ahead = dot(vel, f), yaw = yawOf(f);
        double turn = step > 0 ? yaw - br.yawWas : 0;
        if (turn > 3.14159265) turn -= 2 * 3.14159265; else if (turn < -3.14159265) turn += 2 * 3.14159265;
        br.yawWas = yaw;
        br.showThr = fabs(ahead) > 50 ? (fabs(ahead) < 500 ? fabs(ahead) / 500 : 1) : 0;
        br.showDir = ahead < 0 ? -1 : 1;
        const double rate = step > 0 ? turn / step / 0.15 : 0;
        br.showSteer = rate > 1 ? 1 : rate < -1 ? -1 : rate;
        br.showPlanes = vel.z > 40 ? -1 : vel.z < -40 ? 1 : 0;
    } else if (!sub && br.nearM < kNearM) {
        br.showThr = oThrottle >= 0 ? fabs(get<float>(v + oThrottle)) : 0;
        br.showSteer = oSteer >= 0 ? get<float>(v + oSteer) : 0;
        const double lev = helm::lever(v); if (br.showThr < 0.05) br.showThr = fabs(lev);
        double ahead = 0;
        if (speed > 50) { api->process_event(v, fFwd, &f); ahead = dot(vel, f); }
        br.showDir = fabs(ahead) > 50 ? (ahead < 0 ? -1 : 1) : lev != 0 ? (lev < 0 ? -1 : 1) : br.showThr > 0 ? gearDir(v) : 1;
    }

    if (!T.hull || !sea::base || fabs(loc.z - sea::base) > 20000) return;
    const uintptr_t waters = get<uintptr_t>(v + oWater);
    if (waters && get<int>(v + oWater + 8) > 0 && alive(oceanRef) && get<uintptr_t>(waters) != oceanRef.o) return;   // a lake or river
    if (!needFwd) api->process_event(v, fFwd, &f);
    Vec r{};
    api->process_event(v, fRight, &r);
    const Vec u{f.y * r.z - f.z * r.y, f.z * r.x - f.x * r.z, f.x * r.y - f.y * r.x};     // forward x right
    const Vec c = (T.lo + T.hi) * 0.5, e = (T.hi + T.lo * -1) * 0.5;
    double under = 0, topUnder = 1e18;
    int deckUnder = 0;
    for (double xs : {0.8, 0.0, -0.8})                        // the six columns sail() lifts by
        for (double ys : {0.8, -0.8}) {
            const Vec base = loc + f * (c.x + e.x * xs) + r * (c.y + e.y * ys) + u * c.z;
            Vec a = base + u * -e.z, b = base + u * e.z;
            if (a.z > b.z) std::swap(a, b);
            const double sz = sea::base + swell(base.x, base.y);
            double d = b.z - a.z > 1 ? (sz - a.z) / (b.z - a.z) : (sz > a.z ? 1 : 0);
            d = d < 0 ? 0 : d > 1 ? 1 : d;
            under += d / 6;
            if (d >= 0.999) deckUnder++;
            topUnder = sz - b.z < topUnder ? sz - b.z : topUnder;
        }
    if (br.floatingSince == 0 && under > 0) { br.floatingSince = now_s; br.floatedFrom = loc; }
    if (sub) {
        if (!driven && under >= 0.999 && topUnder > 50) ballast[v] = 1.0 / (k > 0.01 ? k : 0.01);   // it holds a depth: so it was driven
        br.lastSub = under;
        return;
    }
    uintptr_t root = 0;
    api->process_event(v, fRoot, &root);
    if (!root || !api->is_a(classOf(root), cPrim)) return;
    struct { float ret; } mass = {0};
    api->process_event(root, fMass, &mass);
    if (mass.ret <= 100) return;
    const double m = mass.ret, m0 = ownWeight(v, m), lift = m0 * k * ballastOf(v);
    const double dl = classNum(br.cls, L"DesignLoadT", 0);
    if (step > 0 && br.floatingSince > 0) {
        capsize(v, br, loc, u.z, m0, step, false);
        if (dl > 0) shipWater(br, dl, m, m0, u.z, deckUnder, under, step);
    }
    if (br.flood > 0) salvage(v, br, under);
    br.lastSub = under;
    if (step <= 0) return;
    // For who arrived after it happened, the draft tells. Lying still with its whole box 3 m under, which a hull with
    // lift left cannot do: flooded.
    if (br.flood == 0 && br.water < 0.1 && topUnder > 300 && speed < 30 && m < lift) {
        if (br.sunkSince == 0) br.sunkSince = now_s;
        if (now_s - br.sunkSince > 8) {
            br.flood = 1;
            MT_LOG("boat %s: lies sunk -- taken as flooded", objName(br.cls).c_str());
        }
    } else br.sunkSince = 0;
    // An overloaded ship lying steady lower than its load explains: the rest is water shipped.
    if (dl > 0 && !br.waterKnown && (m - m0) / 1000 > dl && under > 0.02 && under < 0.999 && u.z > 0.9 && speed < 200) {
        if (br.steadySince == 0) { br.steadySince = now_s; br.drawSum = 0; br.drawN = 0; }
        br.drawSum += under; br.drawN++;
        if (now_s - br.steadySince > 5) {
            double fuel = 0;
            if (double ft = fFuelRatio ? classNum(br.cls, L"FuelT", 0) : 0; ft > 0) {
                struct { float ret; } q = {0};
                api->process_event(v, fFuelRatio, &q);
                if (q.ret > 0) fuel = ft * 1000 * (q.ret < 1 ? q.ret : 1);
            }
            const double lost = 1 - (m + fuel) / (lift * br.drawSum / br.drawN);
            if (lost > 0.08 && lost > br.water) {
                br.water = lost > 0.6 ? 0.6 : lost;
                MT_LOG("ship %s: lies %.0f%% lower in lift than its load explains -- taken as water shipped", objName(br.cls).c_str(), 100 * br.water);
            }
            br.waterKnown = true;
        }
    } else br.steadySince = 0;
}
// The switches, every frame (22 Nov 2026, user: "whenever I'm pressing like the interior light, I gotta wait ... with like
// other vehicle, it's like instant"): until now they were looked at 10 times a second, and only where the boat was
// simulated. switchesOf is memory reads alone, so every boat can be asked twice a frame: in the tick, and again when the
// camera updates (after the game's own switching, before the frame is drawn).
static int oVisByte = -1, oCompIgn = -1;
static uint64_t switchesOf(uintptr_t v) {
    uint64_t h = 14695981039346656037ull;
    auto add = [&](uint64_t x) { h = (h ^ x) * 1099511628211ull; };
    if (oHeadMode >= 0) add(get<uint8_t>(v + oHeadMode));
    if (oNetIgn >= 0) add(get<uint8_t>(v + oNetIgn));
    if (oEngComp >= 0 && oCompIgn >= 0)
        if (uintptr_t e = get<uintptr_t>(v + oEngComp)) add(get<uint8_t>(e + oCompIgn));
    if (oToggles >= 0) {
        uintptr_t on = get<uintptr_t>(v + oToggles);
        int n = get<int>(v + oToggles + 8);
        add(0x100 | (uint32_t)n);
        for (int i = 0; on && i < n && i < 16; i++) add(get<uint8_t>(on + i));
    }
    if (oHeadArr >= 0) {
        uintptr_t arr = get<uintptr_t>(v + oHeadArr);
        int n = get<int>(v + oHeadArr + 8);
        add(0x200 | (uint32_t)n);
        for (int i = 0; arr && i < n && i < 32; i++) {
            uintptr_t c = get<uintptr_t>(arr + 8ull * i);
            if (!c) continue;
            if (oVisByte >= 0) add(get<uint8_t>(c + oVisByte));
            if (oIntensity >= 0) add(get<float>(c + oIntensity) > 0);
        }
    }
    if (oILOn >= 0) {
        uintptr_t arr = oInteriorArr >= 0 ? get<uintptr_t>(v + oInteriorArr) : 0;
        int n = arr ? get<int>(v + oInteriorArr + 8) : 0;
        add(0x300 | (uint32_t)n);
        for (int i = 0; i < n && i < 32; i++)
            if (uintptr_t a = get<uintptr_t>(arr + 8ull * i)) add(get<uint8_t>(a + oILOn) & 1);
        auto d = domeLights.find(v);
        if (d != domeLights.end())
            for (auto& r : d->second.second) if (alive(r)) add(get<uint8_t>(r.o + oILOn) & 1);
    }
    return h;
}
static void applySwitches(uintptr_t v, BoatRun& br) {
    const bool ign = lightsWithEngine(v);
    if (ign) qxLights.erase(v);
    // 23 Dec 2026: a switch press or the ignition's ToggleLightComponents may have flipped any part: re-apply them all.
    // ships2 (24 Dec 2026, the user: a shadow on cargo beside the ship flickers on/off constantly): boatVisuals calls this on
    // every bookkeeping tick (10 a second), not only on a press, so the forget below forced a SetVisibility on the tail lamps
    // (with what hangs off them), the reverse spots and the beacons ten times a second against the game's own light updates.
    // Only a real change (a press, or the ignition's flip) forgets them now; ramShow's 0.5 s IsVisible check covers the rest.
    if (ign || switchesOf(v) != br.switches) {
        if (auto r = ramsOf.find(v); r != ramsOf.end()) r->second.revWas = r->second.tailWas = -1;   // (the nav lenses are meshes: untouched)
        beaconWas.erase(v);
    }
    beams(v);
    deckLights(v);
    br.switches = switchesOf(v);   // after: what this changed is not a change to act on
}
static void ownSteeringWheel(uintptr_t v, BoatRun& br);   // below sail()
static void wakeNote(uintptr_t v, BoatRun& br, Vec mid, Vec f, Vec vel, int pierce, double sub, double halfLen, double halfBeam, double wash,
                     double front = 1, double back = -1, double left = -1, double right = 1, double yawRate = 0);   // with the wave zones
static void wakeRemote(uintptr_t v, BoatRun& br);
// r17 (20 Dec 2026, the user: bow foam should come from where the hull meets the water): the hull's wet span along its
// length. D = mean depth of the box bottom under the surface at the stations +0.8, 0, -0.8 half lengths (in hull heights,
// > 0 = under), extended linearly to the ends; front/back = the foremost/aftmost point where the bottom is under, in half
// lengths (+1 = the box's bow). Nothing under: the whole box (1, -1). A planing speedboat with its bow up: front ~0.3.
static void wetSpan(const double D[3], double& front, double& back) {
    const double xs[5] = {1, 0.8, 0, -0.8, -1};
    const double f[5] = {D[0] + 0.25 * (D[0] - D[1]), D[0], D[1], D[2], D[2] + 0.25 * (D[2] - D[1])};
    front = 1; back = -1;
    int i = 0; while (i < 5 && f[i] <= 0) i++;
    if (i == 5) return;
    if (i > 0) front = xs[i - 1] + (xs[i] - xs[i - 1]) * (-f[i - 1]) / (f[i] - f[i - 1]);
    int j = 4; while (j >= 0 && f[j] <= 0) j--;
    if (j < 4) back = xs[j + 1] + (xs[j] - xs[j + 1]) * (-f[j + 1]) / (f[j] - f[j + 1]);
}
static double yawNow(uintptr_t root) {   // r7: the hull's turn rate, rad/s (+ = to the right, x toward y)
    if (!fAngVel || !root) return 0;
    unsigned char q[0x40] = {0};
    api->process_event(root, fAngVel, q);
    Vec om; memcpy(&om, q + 8, 24);
    return om.z;
}
static bool inTick, inLate;
struct Busy {
    bool& b;
    Busy(bool& f) : b(f) { b = true; }
    ~Busy() { b = false; }
};
// PlayerCameraManager.BlueprintUpdateCamera: in the frame after physics and the input, before the scene is sent to draw.
// No lock is held while the engine is called: a queued tick can be drained inside such a call, and it takes the lock.
static int onLateFrame(uintptr_t, uintptr_t, void*, void*) {
    if (inTick || inLate || dedicatedServer()) return 0;
    Busy busy(inLate);
    static std::vector<Ref> now;
    { std::lock_guard<std::mutex> g(lock); now = listed; }
    for (auto& r : now) {
        if (!alive(r)) continue;
        auto it = runs.find(r.o);
        if (it == runs.end() || !it->second.known || it->second.idx != r.idx || it->second.cls != classOf(r.o)) continue;   // the tick has not met it yet
        if (switchesOf(r.o) != it->second.switches) applySwitches(r.o, it->second);
        if (it->second.nearM < kNearM) ownSteeringWheel(r.o, it->second);   // after the game's own steering-wheel update
    }
    static bool said;
    if (!said) { said = true; MT_LOG("switches: followed within the frame (the camera's update is watched)"); }
    return 0;
}
// What a boat looks like, on every machine that draws it. here: this one simulates it (it then moves the parts itself).
static void boatVisuals(uintptr_t v, BoatRun& br, bool here, bool house) {
    if (!here && dedicatedServer()) return;
    if (house || switchesOf(v) != br.switches) applySwitches(v, br);   // a press: now, for any boat at any range
    if (house) boostHeadlights(v);
    const bool isNear = br.nearM < kNearM;
    if (isNear || now_s - br.blinkAt >= 0.1 || now_s < br.blinkAt) {   // far: still ten a second, a flash is 0.1 s
        br.blinkAt = br.blinkAt == 0 ? now_s - 0.1 * ((v >> 6) % 89) / 89.0 : now_s;   // perf4: far boats' beacons on their own frames
        blinkBeacons(v);
    }
    if (!isNear) return;
    spinRadar(v);
    hatchRams(v);
    if (!here && br.watchedAt > 0) animateParts(v, br.showSteer, br.showThr, br.showDir, br.showPlanes);
}
// A submarine's battery (22 Nov 2026, user: "it just goes indefinitely"). The game's EV drains by the power its motor
// makes, and it kills the motor under water (the revs fall to 0) while this plugin pushes the boat from the keys, so
// nothing was ever used. The drain is this plugin's, out of the game's own tank field (what the engine's own consumption
// writes, on the machine that simulates the boat), so the gauge, the save and the chargers are the game's.
// [Boats.<class>] BatteryMinutes: flat out on a full battery (0 = no drain); BatteryIdleMinutes (180): air and systems,
// driven. Space (blowing the tanks) costs a third of full power. Flat: no propulsion; the tanks still blow, so it can
// always surface.
// shortcut: the share of the full battery per second is fixed, so a bigger tank part lasts no longer; scale by the
// capacity if battery parts ever ship for it.
static double batteryLeft(double left, double load, double mins, double idleMins, double secs) {
    double used = (load / mins + (idleMins > 0 ? 1 / idleMins : 0)) * secs / 60;
    return left > used ? left - used : 0;
}
static bool battery(uintptr_t v, uintptr_t cls, double load, bool driven) {
    if (!fFuelRatio || oTankFuel < 0) return true;
    double mins = classNum(cls, L"BatteryMinutes", 0);
    if (mins <= 0) return true;
    float fuel = get<float>(v + oTankFuel, -1.0f);
    if (fuel == 0) return false;
    struct { float ret; } q = {0};
    api->process_event(v, fFuelRatio, &q);
    if (!(fuel > 0) || !(q.ret > 0)) return true;   // unreadable: never strand it
    if (!driven) return true;
    double left = batteryLeft(q.ret, load, mins, classNum(cls, L"BatteryIdleMinutes", 180), dt);
    float now = (float)(fuel * (left / q.ret));
    if (nanguard::okF("battery", &now, 1)) wr(v + oTankFuel, &now, 4);
    if ((int)(left * 10) != (int)(q.ret * 10) || left == 0)
        MT_LOG("sub %s: battery %.0f%%%s", objName(cls).c_str(), 100 * left, left == 0 ? " -- flat: no propulsion, no dive or rise until it is charged" : "");
    return left > 0;
}

// Flat (23 Nov 2026, user: "battery empty => the sub must not move"): no thrust and no tank work, Space included, until
// it is charged again. Read from the same tank field battery() writes, so a charger lifts it at once.
static bool batteryFlat(uintptr_t v, uintptr_t cls) {
    return fFuelRatio && oTankFuel >= 0 && classNum(cls, L"BatteryMinutes", 0) > 0 && get<float>(v + oTankFuel, -1.0f) == 0;
}
// Depth hold (23 Nov 2026, user: no slow sinking or surfacing with no dive/rise key): a critically damped spring on the
// depth it was at when the keys came up, SubHold the rate. Only fully under water; a jump of over 10 m (a teleport) re-aims it.
static double depthHold(uintptr_t v, double z, double vz, double hold, bool keys) {
    auto it = subHoldZ.find(v);
    if (keys || it == subHoldZ.end() || fabs(z - it->second) > 1000) { subHoldZ[v] = z; return keys ? 0 : -hold * vz; }
    double dz = z - it->second;
    dz = dz < -300 ? -300 : dz > 300 ? 300 : dz;
    return -hold * vz - hold * hold / 4 * dz;   // an acceleration, cm/s2
}

static double floatZ(uintptr_t cls, const Tune& T);
// 28 Nov 2026: the steer the boats act on, and the steering wheel they show. Steer flicked 0.03-0.09 with the keys
// untouched (steer probe, two sessions, the steering assist ruled out), and the game turns the SteeringWheel mesh by
// Steer x MaxSteeringWheelAngleDegree (450) about Roll, so each flick was a 13-40 degree twitch. Under 0.1 counts as
// none (rescaled, so full lock stays full); the wheel mesh is then set from that, eased over ~80 ms, after the game's
// own update ([Boats] OwnSteeringWheel, 1).
// Native boat systems (next MT version, mh.boat.*; docs/NATIVE_BOATS_PLAN.md): each overlapping half of ours has its own
// switch, all on = today's behaviour. [Boats] Propulsion=0 leaves thrust/rudder/squat/bank to the game, Wake=0 stops every
// wake and splash ring we feed the water material ([WaveZones] Spray is the spray's switch).
static bool kPropulsion = true, kWake = true;
static bool kOwnWheel = false;   // 30 Nov 2026 (the user: the wheel "keeps resetting", a small judder): off unless asked for
static float steerDead(float st, float dz = 0.1f) { return fabsf(st) < dz ? 0.0f : (st - copysignf(dz, st)) / (1 - dz); }
static void ownSteeringWheel(uintptr_t v, BoatRun& br) {
    static int oSW = cVeh ? off(cVeh, "SteeringWheel") : -1, oMaxSW = cVeh ? off(cVeh, "MaxSteeringWheelAngleDegree") : -1;
    // 18 Dec 2026 sub3 (the user: the submarine's wheel shakes): the game sets the wheel's roll to Steer x
    // MaxSteeringWheelAngleDegree (450) itself, every frame (steer probe 28 Nov: steer 0.030 -> R13.64, -0.095 -> R-42.87), and
    // Steer flicks by 0.03-0.3 with the keys untouched, so the wheel jumps tens of degrees. Writing over it (the old
    // OwnSteeringWheel) only fought the game's own write (30 Nov "keeps resetting"): the camera-update hook meant to run after
    // it never fires (an actor event, see waterPick). For a submarine the plugin takes the wheel away from the game instead --
    // the vehicle's SteeringWheel pointer is cleared (a vehicle with no wheel, like any trailer, is normal to the game) -- and
    // turns it alone, from the drive keys the sub really steers by (subDrive, A/D), eased.
    // boats4 (the user, after the sub: "apply the same patch to the other ships as well"): every boat now. A surface boat's
    // wheel follows the game's Steer (what its driver, a remote one through replication, or the AI is steering), through the
    // 0.15 dead zone and eased, at the game's own lock (MaxSteeringWheelAngleDegree) about the same roll axis it used.
    const bool isSub = classNum(classOf(v), L"Submarine", 0) > 0;
    if (oSW < 0 || oMaxSW < 0 || oRelRot < 0 || !fSetRelRot || pRotIn < 0) return;
    static std::unordered_map<uintptr_t, std::pair<Ref, int>> takenWheel;   // vehicle -> (its wheel, the vehicle's index)
    uintptr_t sw = get<uintptr_t>(v + oSW);
    {
        auto& tw = takenWheel[v];
        const int vi = get<int>(v + L().obj_index, -1);
        if (sw) { tw = {{get<int>(sw + L().obj_index, -1), sw}, vi}; uintptr_t none = 0; wr(v + oSW, &none, 8); }
        else if (tw.second == vi && alive(tw.first)) sw = tw.first.o;
    }
    if (!sw) return;
    LARGE_INTEGER q; QueryPerformanceCounter(&q);
    double dts = br.swAt ? (double)(q.QuadPart - br.swAt) / hz.QuadPart : 0;
    br.swAt = q.QuadPart;
    dts = dts < 0 ? 0 : dts > 0.1 ? 0.1 : dts;
    // 28 Nov neutralturn (the user: the yacht's wheel still drifts a little, slowly): 0.15 and ~120 ms for the mesh only
    double want = steerDead(get<float>(v + oSteer), 0.15f);
    if (isSub) {
        const LONG kd = oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl) ? subDrive : 0;
        want = (kd & 4) ? -1 : (kd & 8) ? 1 : 0;   // as sail() steers it: A -1, D +1
        want *= 0.25;                              // a quarter turn of the 450 deg lock: 112 deg, a helm, not a spin
    }
    br.swY += (want - br.swY) * (1 - exp(-dts / (isSub ? 0.25 : 0.15)));
    double rot[3];
    rd(sw + oRelRot, rot, 24);
    double roll = br.swY * get<float>(v + oMaxSW);
    if (fabs(rot[2] - roll) < 0.05) return;
    setRelRot(sw, rot[0], rot[1], roll);
}
// The odometer (18 Dec 2026, user: a ship clocks no km). The game counts NetLC_VehicleState.OdoMeterKm from its
// wheels, and a boat in the water has none on the ground. Here, on the machine that simulates it (the same field
// and the same rule as battery()), the distance it moved across is added. Sample-and-hold over 2 m, so bobbing at
// anchor counts nothing; a jump over 500 m in a tenth of a second is a teleport, not sailing. If the value changed
// since our last write the game is counting itself (wheels on land, a load): resync, never add on top.
static double odoStep(Vec a, Vec b) { double dx = b.x - a.x, dy = b.y - a.y; return sqrt(dx * dx + dy * dy); }
static void odometer(uintptr_t v, BoatRun& br) {
    if (oOdo < 0) return;
    double cur = get<double>(v + oOdo, -1.0);
    if (!(cur >= 0)) return;
    if (br.odoKm < 0 || cur != br.odoKm) { br.odoKm = cur; br.odoAt = br.loc; return; }
    double d = odoStep(br.odoAt, br.loc);
    if (d < 200) return;                                  // cm
    br.odoAt = br.loc;
    if (d > 50000) return;
    br.odoKm = cur + d / 100000;
    if (nanguard::okD("odometer", &br.odoKm, 1)) wr(v + oOdo, &br.odoKm, 8);
}
// 29 Dec 2026: a boat put back on the water, whatever the game's room check says. K2_TeleportTo tests the hull as a box round it as it
// lies NOW: the trawler saved standing on its stern was 41 m tall to that check, hit the shallow harbour's bottom and was refused.
// So it is levelled where it is first; if the game still refuses, it is set there without the check. Its jointed parts (gangways)
// are bodies of their own and stay behind on a move: each goes back to its place on the hull. 1 the game took it, 2 set, 0 not moved.
static uintptr_t findFn(const char* name, const char* owner);
static int putAfloat(uintptr_t v, const Vec& to, double yaw) {
    static uintptr_t fSet = findFn("K2_SetActorLocationAndRotation", "Actor"), fSetC = findFn("K2_SetWorldLocationAndRotation", "SceneComponent"),
        fCAt = findFn("K2_GetComponentLocation", "SceneComponent"), fCF = findFn("GetForwardVector", "SceneComponent"), fCU = findFn("GetUpVector", "SceneComponent"),
        cSM = api->find_object("Class", "StaticMeshComponent", "/Script/Engine"), fXZ = findFn("MakeRotFromXZ", "KismetMathLibrary"),
        km = api->find_object("KismetMathLibrary", "Default__KismetMathLibrary", "/Script/Engine");
    auto place = [](uintptr_t o, uintptr_t fn, const Vec& at, const Vec& rot) {
        if (!fn || off(fn, "NewLocation") < 0 || off(fn, "NewRotation") < 0 || off(fn, "bTeleport") < 0) return;
        alignas(16) unsigned char q[0x200] = {0};
        memcpy(q + off(fn, "NewLocation"), &at, 24); memcpy(q + off(fn, "NewRotation"), &rot, 24); q[off(fn, "bTeleport")] = 1;
        if (nanguard::okD("rescue", (const double*)&at, 3)) api->process_event(o, fn, q);
    };
    struct Part { uintptr_t c; Vec at, x, z; };                      // in the hull's frame
    std::vector<Part> parts;
    auto frame = [&](Vec* a) { a[0] = vec(v, fFwd); a[1] = vec(v, fRight); a[2] = vec(v, fUp); return vec(v, fLoc); };
    auto in = [](const Vec* a, const Vec& w) { return Vec{dot(w, a[0]), dot(w, a[1]), dot(w, a[2])}; };
    auto out = [](const Vec* a, const Vec& l) { return a[0] * l.x + a[1] * l.y + a[2] * l.z; };
    Vec a[3]; Vec o = frame(a);
    if (cSM && fCompsByClass && fSetC && fCAt && fCF && fCU && fXZ && km) {
        CompsParm q = {cSM, 0, 0, 0}; api->process_event(v, fCompsByClass, &q);
        for (int i = 0; q.data && i < q.num && i < 512; i++) if (const uintptr_t c = get<uintptr_t>(q.data + 8ull * i))
            parts.push_back({c, in(a, vec(c, fCAt) + o * -1), in(a, vec(c, fCF)), in(a, vec(c, fCU))});
    }
    const Vec level{0, yaw, 0};
    place(v, fSet, o, level);
    alignas(16) unsigned char p[0x40] = {0};
    memcpy(p, &to, 24); memcpy(p + 24, &level, 24);
    if (nanguard::okD("teleport", (const double*)p, 6)) api->process_event(v, fTeleport, p);
    const bool took = p[48];
    if (!took) place(v, fSet, to, level);
    o = frame(a);
    int moved = 0;
    for (int pass = 0; pass < 2; pass++) for (const Part& t : parts) {   // twice: a part hung on a jointed one moves again with it
        const Vec want = o + out(a, t.at), d = vec(t.c, fCAt) + want * -1;
        if (dot(d, d) < 50.0 * 50.0) continue;                       // it came along with the hull
        const Vec x = out(a, t.x), z = out(a, t.z);
        alignas(16) unsigned char m[0x80] = {0}; memcpy(m + off(fXZ, "X"), &x, 24); memcpy(m + off(fXZ, "Z"), &z, 24);
        api->process_event(km, fXZ, m);
        Vec rot; memcpy(&rot, m + off(fXZ, "ReturnValue"), 24);
        place(t.c, fSetC, want, rot); moved += !pass;
    }
    const Vec d = o + to * -1;
    MT_LOG("boat %s: %s; %d jointed part(s) brought along; now at %.0f %.0f %.0f", objName(classOf(v)).c_str(),
           took ? "levelled, and the game found room for it" : "no room by the game's check, set there without it", moved, o.x, o.y, o.z);
    return took ? 1 : dot(d, d) < 300.0 * 300.0 ? 2 : 0;
}
static void sail(uintptr_t v) {
    struct Scope { uintptr_t v; Scope(uintptr_t x) : v(x) { gSailing = x; } ~Scope() { gSailing = 0; } } scope(v);
    BoatRun* run = boatRun(v);
    if (!run) return;
    BoatRun& br = *run;
    const bool here = simulatesHere(v);
    if (!br.known || here != br.here) handover(v, br, here);
    // ten times a second; a boat simulated elsewhere and far from this machine's players once a second
    const bool house = now_s - br.house >= (here || br.nearM < kNearM ? 0.1 : 1.0) || now_s < br.house;
    if (house) {
        // perf3: the first housekeeping is put at a phase of its own per boat, so 23 boats no longer all do it in one frame
        br.house = br.house == 0 ? now_s - 0.1 * ((v >> 6) % 97) / 97.0 : now_s;
        br.loc = vec(v, fLoc);
        br.nearM = nearestPlayerM(br.loc);
    }
    // r15f (21-22 Dec 2026 multiplayer test: a ship stopped when its player left it): the keep-awake mark used to come after
    // the "simulated elsewhere" return and after the on-the-sea checks, so while the game handed an empty boat between
    // machines (23:30:54 left the seat, 23:30:58 elsewhere, 23:31:04 back here and frozen, 6 flips in 14 s) nothing marked
    // it and the vehicle LOD froze it. Now every owned boat near a player is marked on every machine, whoever simulates it.
    if (house) {
        if (kAwakeM > 0 && !(oSeller >= 0 && get<uintptr_t>(v + oSeller))) {
            // r15d: ships (hull 40 m and longer) stay awake -- and so registered and drawn -- out to ShipAwakeMeters (5000)
            const Tune Tl = tuneFor(classOf(v));
            double lenCm = Tl.hull ? Tl.hi.x - Tl.lo.x : 0;
            if (lenCm <= 0) { auto hh = hulls.find(v); if (hh != hulls.end() && hh->second.ok) lenCm = 2 * hh->second.e.x; }
            const double awake = lenCm >= 4000 ? (std::max)(kAwakeM, kShipAwakeM) : kAwakeM;
            if (br.nearM < awake) boatAwakeMark(v);
            boatDrawDistance(v, lenCm);
        }
    }
    boatVisuals(v, br, here, house);
    quayGear(v);
    stairs3Gear(v);
    if (br.nearM < kNearM) ownSteeringWheel(v, br);
    if (!here) {
        if (house) watchBoat(v, br);
        if (house && br.nearM < kNearM && !(dedicatedServer())) wakeRemote(v, br);   // r5: everyone sees every wake
        return;
    }
    if (house) {
        noTcs(v);
        odometer(v, br);
        probeOwner(v);
        dumpLayout(v);
    }
    // The idle governor: checked 10 times a second; only while the revs sag under idle does it push every frame (the
    // game sets the engine's throttle from the pedal each frame, so a push 10x a second barely lands). Engine off, or
    // revs above idle -- most of the time -- it costs nothing per frame.
    if (house || br.idling) br.idling = idleGovernor(v);
    bool isNear = br.nearM < kNearM;
    if (isNear && house) probeCannon(v);
    if (br.asleep) {  // stays asleep until a player comes near, someone drives it, or its body is woken
        if (!house) return;
        bool driven = crewed(v);
        uintptr_t rt = 0; api->process_event(v, fRoot, &rt);
        bool awake = false;
        if (rt && fBodyAwake) { unsigned char q[0x10] = {0}; api->process_event(rt, fBodyAwake, q); awake = q[off(fBodyAwake, "ReturnValue")] != 0; }
        if (br.nearM > kFarSleepM && !driven && !awake) return;
        br.asleep = false; br.settledSince = 0;
        MT_LOG("boat %s: awake again (%s)", objName(classOf(v)).c_str(), driven ? "driven" : awake ? "knocked" : "a player came near");
    }
    const Tune T = tuneFor(classOf(v));
    double kTilt = T.tilt, kUp = T.up;
    // A submarine's depth is its ballast: fully under, lift = Buoyancy x its own weight x ballast, so ballast 1/Buoyancy
    // hovers. The driver's keys set it light (rise) or heavy (dive); let go and it is neutral again, the vertical drag
    // stops it where it is. Not driven, it keeps the last setting (it waits where it was left).
    // 22 Nov 2026 d: once driven, undriven too: neutral for the default tune (Buoyancy 3.5) is 0.41 of the weight on the row's
    // (1.43), so a sub left while its row was still to come dropped to the sea floor and lay there tilted.
    if (classNum(classOf(v), L"Submarine", 0) > 0 && ((oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl)) || ballast.count(v))) {
        double neutral = 1.0 / (T.buoy * kBuoyScale * T.scale > 0.01 ? T.buoy * kBuoyScale * T.scale : 0.01);
        LONG k = subKeys;
        // 20 Nov 2026 v2 (user: "Space lifts the back side ... W also takes it down, very janky"): the hull's columns
        // stay neutral and the rise/dive is a pure force at the centre of mass (the ballast tanks below), so it has no pitch in it
        ballast[v] = neutral;
        (void)k;
    }
    const double kBuoy = T.buoy * kBuoyScale * T.scale * ballastOf(v), kRight = T.right, kThrust = T.thrust, kReverse = T.reverse, kRudder = T.rudder, kFwd = T.fwd,
                 kSide = T.side, kTurn = T.turn;
    // in water at all? the game keeps the water bodies a vehicle overlaps
    uintptr_t arr = get<uintptr_t>(v + oWater);
    int n = get<int>(v + oWater + 8);
    uintptr_t body = arr && n > 0 ? get<uintptr_t>(arr) : 0, bodyComp = 0;
    // r6 (20 Dec 2026, the speedboat "stall"): the game keeps the water bodies a vehicle overlaps in WaterBodies and judges
    // them by ITS sea, which is flat (-22374; its waves are only drawn). 23:41 log: the engine went off at full revs IN
    // NEUTRAL (23:45:17, 4622 rpm, gear 0 -- no gearbox, so no stall), and restarted four times in one second it was cut
    // again each time (23:48:12, idling, 33% under, our intake 67-70 cm over the DRAWN sea): the game cuts any engine that
    // sits under its flat level, and in a swell's trough a boat riding the drawn sea drops metres below it (23:45:18 the
    // driver, still at the seat 2.1 m over the hull's origin, was at -22478: the hull ~3.1 m under the flat level). So a
    // surface boat on the sea is listed in NO water body for the game: the flat sea can no longer cut, starve or eject
    // anything. This plugin floats it on the drawn sea from the ocean it already knows; lakes and rivers stay listed (their
    // water is flat anyway), submarines too (the game's under-water motor rule is theirs). [Boats] HideFlatWater (1).
    // r12 (21 Dec 2026, 14:29 log: "the game listed the sea again 741 time(s) in 10 s" -- every frame): the game REBUILDS
    // WaterBodies from the vehicle's overlaps each frame and uses it in the same tick, so emptying it (r6) never reached
    // its water logic: that is what still dragged the propeller wheels (r11's revs falling on every trough) and cut the
    // engines. The rebuild comes from the ocean's collision (profile WaterBodyCollision: query only, Overlap to Vehicle).
    // So the ocean's own components now IGNORE the Vehicle channel: no vehicle overlaps the flat sea, and the game's flat
    // water logic never sees a boat at all. Lakes and rivers keep theirs. Cars lose the game's own in-sea reaction too
    // (the Water Physics half and the splash still see them). [Boats] OceanIgnoresVehicles (1).
    if (kOceanIgnoresVehicles && alive(oceanRef)) {
        static uintptr_t done;
        if (done != oceanRef.o) {
            done = oceanRef.o;
            static uintptr_t fResp = api->find_object("Function", "SetCollisionResponseToChannel", "PrimitiveComponent");
            static uintptr_t cPrimC = api->find_object("Class", "PrimitiveComponent", "/Script/Engine");
            const int pCh = fResp ? off(fResp, "Channel") : -1, pRe = fResp ? off(fResp, "NewResponse") : -1;
            int nComp = 0;
            if (fResp && cPrimC && pCh >= 0 && pRe >= 0 && fCompsByClass) {
                CompsParm cp = {cPrimC, 0, 0, 0};
                api->process_event(oceanRef.o, fCompsByClass, &cp);
                for (int i = 0; cp.data && i < cp.num && i < 64; i++) {
                    uintptr_t c = get<uintptr_t>(cp.data + 8ull * i);
                    if (!c) continue;
                    unsigned char q[0x10] = {0}; q[pCh] = 6; q[pRe] = 0;   // ECC_Vehicle -> ECR_Ignore
                    api->process_event(c, fResp, q);
                    nComp++;
                }
            }
            MT_LOG("ocean: %d collision component(s) set to ignore vehicles -- the game's flat sea no longer reaches any boat", nComp);
        }
    }
    if (kHideFlatWater && body && alive(oceanRef) && body == oceanRef.o && n > 0 && classNum(classOf(v), L"Submarine", 0) <= 0) {
        int none = 0;
        wr(v + oWater + 8, &none, 4);
        if (!br.flatHidden) { br.flatHidden = true; MT_LOG("boat %s: taken off the game's flat sea (its WaterBodies emptied) -- only the drawn sea counts", objName(classOf(v)).c_str()); }
        else { br.refills++; if (now_s - br.refillSaid > 10) { if (br.refillSaid > 0) MT_LOG("boat %s: the game listed the sea again %d time(s) in %.0f s (emptied each time)", objName(classOf(v)).c_str(), br.refills, now_s - br.refillSaid); br.refillSaid = now_s; br.refills = 0; } }
    }
    if (!body) {  // a dealer display or a parked boat may overlap nothing: fall back to the sea (2026-11-11, Daza)
        body = alive(oceanRef) ? oceanRef.o : 0;
        static DWORD told;
        if (!br.flatHidden && loggingOn() && GetTickCount() - told > 3000) {
            told = GetTickCount();
            Vec at = vec(v, fLoc);
            MT_LOG("boat %s at %.0f %.0f %.0f: the game lists no water around it, %s", objName(classOf(v)).c_str(), at.x, at.y, at.z, body ? "using the sea" : "no sea loaded");
        }
        if (!body) return;
        // 2026-11-12: a dealer's preview boat sits at the world origin, 220 m over the sea; it is not afloat, leave it
        Vec at = vec(v, fLoc), sea = vec(body, fLoc);
        if (at.z - sea.z > 3000 && br.flood > 0) salvage(v, br, 0);    // hoisted out
        // r15g (22 Dec 2026, the ships agent: subs below 30 m dropped out of the float since OceanIgnoresVehicles left every
        // boat on this fallback): only far ABOVE the sea is "not afloat"; a dive is fine, down to 2 km (the game parks hidden
        // previews 10 km under the map: those stay out)
        if (at.z - sea.z > 3000 || sea.z - at.z > 200000) { stopped(v, at.z > sea.z ? "over 30 m above the sea level (on land, or a dealer preview)" : "far under the sea (a hidden preview)"); return; }
    }
    if (!body || !api->is_a(classOf(body), cWaterBody)) { stopped(v, "no water body"); return; }
    api->process_event(body, fBodyComp, &bodyComp);
    if (!bodyComp || !api->is_a(classOf(bodyComp), cWaterBodyComp)) { stopped(v, "no water component"); return; }
    fillTank(v);
    uintptr_t root = 0;
    api->process_event(v, fRoot, &root);
    if (!root || !api->is_a(classOf(root), cPrim)) { stopped(v, "no physics root"); return; }
    unsigned char sim[0x20] = {0};
    api->process_event(root, fIsSim, sim);
    // A body the game holds is kinematic: it stays exactly where it is, it cannot sink. The 26 Nov "sinks to the bottom
    // after I get out" was the 3 s quiet window above (no buoyancy, full gravity), not the hold, so the hold is left to
    // the game again; forcing SimulatePhysics back on fought its parking twice a second (review, 26 Nov 2026).
    if (!sim[oSimRet]) { stopped(v, "its body is not simulating physics (the game holds it)"); return; }
    struct { float ret; } mass = {0};
    api->process_event(root, fMass, &mass);
    if (mass.ret <= 0) { stopped(v, "mass 0"); return; }
    Vec loc = vec(v, fLoc), f = vec(v, fFwd), r = vec(v, fRight), u = vec(v, fUp), vel = vec(v, fVel);
    Hull h = hullOf(v, root, T, loc, f, r, u);
    if (!h.ok) { stopped(v, "no hull box yet"); return; }
    stopped(v, nullptr);
    probePropsOnce(v);
    // Damping that suits the hull: heave and pitch are a spring of stiffness Buoyancy*g/height, so a 1 m hull bobs four
    // times as fast as a 17 m one and needs that much more damping. At least kDampRatio of critical, whatever the row says.
    {
        double om = sqrt(kBuoy * 980 / (2 * h.e.z > 50 ? 2 * h.e.z : 50)), floor = 2 * kDampRatio * om;
        if (kUp < floor) kUp = floor;
        if (kTilt < floor) kTilt = floor;
    }
    centreMass(v, root, loc, r, f, h);
    auto world = [&](double x, double y, double z) { return loc + f * x + r * y + u * z; };
    const double g = 980, m = mass.ret;
    // Lift comes from the hull, not from what is aboard (2026-11-13: lift was m*g*k with m the body's current mass,
    // cargo included, so a load lifted itself and never sank the boat deeper, while cargo resting on deck as its own
    // actor was not counted at all). m0: the lightest the boat has been -- its own weight -- so a load sits it lower,
    // and the reserve is (Buoyancy - 1) x its own weight: about 34 t for the tug, several hundred for the ship.
    // [Boats.<class>] LightMassT: the bare boat's tonnes. With it every machine lifts alike, so a change of driver cannot
    // refloat a loaded ship (until 22 Nov 2026 each used the lightest it had seen itself).
    const double m0 = ownWeight(v, m);
    if (kFarSleepM > 0 && fSleepBody && br.nearM > kFarSleepM && !crewed(v)
        && sqrt(vel.x * vel.x + vel.y * vel.y) < 50) {
        if (br.settledSince == 0) br.settledSince = now_s;
        if (now_s - br.settledSince > 5) {
            unsigned char q[0x10] = {0};  // BoneName None
            api->process_event(root, fSleepBody, q);
            br.asleep = true; br.floatingSince = 0;  // on waking it gets its 10 s again before any capsize is judged
            MT_LOG("boat %s: settled, nobody within %.0f m -- asleep", objName(classOf(v)).c_str(), kFarSleepM);
            return;
        }
    } else br.settledSince = 0;
    api->process_event(root, fWake, nullptr);
    // flooding: read once per boat (a flooded boat stays flooded across a reload), then fill while capsized
    if (!br.floodRead) {
        br.floodRead = true;
        long long id = oNetVehId >= 0 ? get<long long>(v + oNetVehId) : 0;
        if (id > 0 && !iniGet(INI, L"Flooded", std::to_wstring(id).c_str()).empty()) {
            br.flood = 1; br.floodSaved = true;
            MT_LOG("boat %s #%lld: still flooded from before -- it stays down until pulled out of the water", objName(classOf(v)).c_str(), id);
        }
    }
    // Judged only after 10 s of being floated without a break (2026-11-13 18:01: a tug that had just loaded read as
    // upside down while it rose off the sea floor, was flagged flooded and spent the whole session sunk).
    // Not by time but by distance (the user, 2026-11-13): judged only once it has moved more than [Boats]
    // CapsizeAfterMeters (20) across -- forwards, back or sideways; rising or sinking does not count -- from where the
    // plugin began floating it. A boat that loads lying wrong, or rises off the sea floor, is not "capsized".
    if (br.floatingSince == 0) { br.floatingSince = now_s; br.floatedFrom = loc; }
    // 28 Dec 2026 (the user: a newly spawned ferry ends where nobody can use it). A boat with a jointed ramp gets one kick from its
    // joints when the game lets its body go: the ferry in most sessions read 65 km/h ahead in its first tick (28 Dec 11:11:43 it
    // ran 47 m along the moored ship), the container ship 18 km/h astern until its ramp became a door. A boat let go with
    // nobody at the wheel starts at rest: its first second takes no speed across the water.
    if (now_s - br.floatingSince < 1 && fSetVel && !crewed(v) && vel.x * vel.x + vel.y * vel.y > 100.0 * 100.0) {
        MT_LOG("boat %s: let go at %.0f km/h with nobody aboard -- held at rest", objName(classOf(v)).c_str(), sqrt(vel.x * vel.x + vel.y * vel.y) * 0.036);
        vel.x = vel.y = 0;
        unsigned char q[0x30] = {0}; memcpy(q, &vel, 24);
        api->process_event(root, fSetVel, q);
    }
    // 26 Nov 2026 (the user: a speedboat spawned and sank straight to the bottom). The Sea log: it was never sunk, it
    // APPEARED down there -- 15:40:38 two dealer copies spawned on the one speedboat bay at once and one came out 23 m
    // under (pitch +26, roll -22); 19:22:13 an owned speedboat appeared at its diving driver, 31 m under. A boat that is
    // first floated more than 3 m under the height it floats at is put there (not a submarine, not a flooded wreck).
    // r16 (19 Dec 2026, the user: "a ship has barely spawned and then it's literally going underwater"): the check ran once
    // per boat, at 3 m. 18 Dec 16:11 and 19:23 a speedboat came in 0.7-1.2 m under its float height -- 100% under, pitch -12
    // -- inside the 3 m and so left to bob up through the sea; and a boat the game moves later (a respawn, a summon onto a
    // boat already floated) was never checked again. Now the line is half the hull's height, at most 3 m (the speedboat
    // 55 cm, ships keep 3 m: a loaded ship sits metres under its light float height), and a jump of 20 m between two
    // float ticks checks again.
    if (br.liftLoc.x != 0 || br.liftLoc.y != 0) { Vec j = loc + br.liftLoc * -1.0; if (dot(j, j) > 2000.0 * 2000.0) br.liftChecked = false; }
    br.liftLoc = loc;
    if (!br.liftChecked && (now_s - br.liftAt > 3 || now_s < br.liftAt)) {
        br.liftChecked = true;
        const double fz0 = floatZ(classOf(v), T), hh = T.hull ? T.hi.z - T.lo.z : 600, line = (std::min)(300.0, (std::max)(40.0, 0.5 * hh));
        const double fz = fz0 != 0 ? fz0 + kWaveScale * sea::swellHeight(loc.x, loc.y, sea::zoneClock) : 0;   // r16: in a trough, not under it
        if (fz != 0 && loc.z < fz - line && br.flood <= 0 && classNum(classOf(v), L"Submarine", 0) <= 0 && fTeleport && fRot) {
            const int did = putAfloat(v, {loc.x, loc.y, fz}, vec(v, fRot).y);
            br.liftAt = now_s;
            if (!did) br.liftChecked = false;                        // tried again in 3 s
            if (fSetVel) { unsigned char q[0x30] = {0}; api->process_event(root, fSetVel, q); }
            MT_LOG("boat %s appeared %.1f m under the sea: put back on the water (%.0f -> %.0f)%s", objName(classOf(v)).c_str(),
                   ((sea::base ? sea::base : -22374) - loc.z) / 100, loc.z, fz, did ? "" : " -- it did not move, again in 3 s");
            return;
        }
    }
    capsize(v, br, loc, u.z, m0, dt, true);
    const double liftK = (kBuoy * (1 - br.flood) + kFloodedLift * br.flood) * (1 - br.water);
    // boats4 (the user: the coasters with ~60 containers, ~1,500 t, sat so low the sea reached the deck, at ~10 km/h): the
    // lift was linear in the hull BOX's submerged share, so every tonne aboard sank the hull m0 / light draft deep -- the
    // coaster 391 t per metre (1,125 t over its 2.9 m light draft), where a 68 x 16 m waterplane carries ~840 t per metre.
    // A real hull, closed up to its deck, sinks only until it displaces its total weight: above the light waterline each
    // metre of draft lifts rho x waterplane (L x B x [Boats.<class>] Waterplane, 0.75). Ships only (1,000 t and up: the
    // coasters, the container ship, the bulk carriers, the tanker), and never less than the old slope; empty, nothing moves
    // (the dealer bays' float height stays). Coaster loaded +1,500 t: ~2 m higher than before, ~4 m of freeboard.
    double wpK = 0;   // lift per unit of box share above the light waterline, in light-ship weights (0: the plain box)
    if (m0 >= 1.0e6 && kBuoy > 0) {
        const double cwp = classNum(classOf(v), L"Waterplane", 0.75);
        const double k = 1.025e-3 * (2 * h.e.x) * (2 * h.e.y) * cwp * (2 * h.e.z) / m0;   // kg/cm3 x cm3 / kg
        if (cwp > 0 && k > kBuoy) wpK = k;
        // water5 (25 Dec 2026, the user: the container ship with 330 containers, ~4,800 t, sat "so powerfully buoyant", far too
        // high -- the 21:31 log: 10,581 t on a 5,751 t hull, 29% -> 33% of its box under). The waterplane slope above (the
        // row's 145 x 32.6 m hull box x 0.75: ~3,600 t per metre) sank it only ~1.3 m, while round 8 (27 Nov) had tuned it to
        // ~55% of the box at that load. A hull with [Boats.<class>] DesignLoadT now sinks to its load line instead: the slope is
        // chosen so the design cargo puts LoadLineShare (0.8) of the box under, linear in between (the container ship +4,800 t
        // ~49%, ~4 m deeper than empty; 12,000 t 80%, the deck still clear). Empty, nothing moves (the dealer bays' float height).
        const double dlT = classNum(classOf(v), L"DesignLoadT", 0), ll = classNum(classOf(v), L"LoadLineShare", 0.8);
        if (dlT > 0 && ll > 1 / kBuoy + 0.05) wpK = dlT * 1000 / m0 / (ll - 1 / kBuoy);
    }
    const double s0 = kBuoy > 0 ? 1 / kBuoy : 1, liftShare = kBuoy > 0 ? liftK / kBuoy : 0;   // the light share; flooding's cut
    auto colLift = [&](double d) { return liftShare * (wpK > 0 && d > s0 ? 1 + wpK * (d - s0) : kBuoy * d); };
    double sub = 0;
    int deckUnder = 0;  // columns with water over their top (the deck edge)
    int pierce = 0;     // columns the surface cuts through (wet below, dry above): the hull meets the water there
    // Six columns through the whole box, floor to roof. Each lifts by the share of it under the surface, at the middle
    // of that submerged part: as the hull heels, the lift moves to the low side and rights it (2026-11-11: lifting at
    // floor points only floated a car upside down just as happily as upright).
    static const double X[3] = {0.8, 0, -0.8}, Y[2] = {0.8, -0.8};
    // the six surface samples first, so at speed each can be pulled toward their mean (WaveRide)
    double szs[6], zks[6]; bool got[6]; int ng = 0; double szMean = 0, zkMean = 0;
    {
        int k = 0;
        for (double xs : X)
            for (double ys : Y) {
                Vec a = world(h.c.x + h.e.x * xs, h.c.y + h.e.y * ys, h.c.z - h.e.z);
                Vec b = world(h.c.x + h.e.x * xs, h.c.y + h.e.y * ys, h.c.z + h.e.z);
                got[k] = fabs(b.z - a.z) >= 1 && cachedSurface(v, bodyComp, world(h.c.x, h.c.y, h.c.z), (a + b) * 0.5, szs[k]);
                zks[k] = 0;
                if (got[k]) { Vec mp = (a + b) * 0.5; zks[k] = kWaveScale * sea::swellHeight(mp.x, mp.y, sea::zoneClock); szMean += szs[k]; zkMean += zks[k]; ng++; }
                k++;
            }
        if (ng) { szMean /= ng; zkMean /= ng; }
    }
    const double vAhead = fabs(dot(vel, f)), vTop = T.thrust * 980 / (T.fwd > 0.01 ? T.fwd : 0.01);   // cm/s, top speed from the tune
    const double speedShare = vTop > 1 ? (vAhead / vTop < 1 ? vAhead / vTop : 1) : 0;
    // round 2 (the user: on a zone swell the boat tilts back on the face and never tips over the crest) and waves3 (then it
    // rocked to every short wave as well): a hull answers the surface averaged over its own length and beam. So the zone's
    // long swells reach each column exactly, the ocean's short waves are bridged as they always were (WaveRide), the
    // righting turns the hull toward the swell's plane over its length and beam (zoneWant), and the tilt damping, at full
    // strength again, works against turning AWAY from that plane rather than against following it.
    const double zg = sea::zoneGainAt(loc.x, loc.y);
    const double ride = classNum(classOf(v), L"WaveRide", kWaveRide) * speedShare;
    Vec zoneWant{0, 0, 1}, swellSpin{0, 0, 0};
    if (zg > 0) {
        const double L = h.e.x > 100 ? h.e.x : 100, B = h.e.y > 100 ? h.e.y : 100, t0 = sea::zoneClock;
        const Vec fh = Vec{f.x, f.y, 0} * (1 / (sqrt(f.x * f.x + f.y * f.y) + 1e-9)), rh{-fh.y, fh.x, 0};
        const double sf = (sea::swellHeight(loc.x + fh.x * L, loc.y + fh.y * L, t0) - sea::swellHeight(loc.x - fh.x * L, loc.y - fh.y * L, t0)) / (2 * L);
        const double sr = (sea::swellHeight(loc.x + rh.x * B, loc.y + rh.y * B, t0) - sea::swellHeight(loc.x - rh.x * B, loc.y - rh.y * B, t0)) / (2 * B);
        Vec n = Vec{0, 0, 1} + fh * (-sf) + rh * (-sr);
        zoneWant = n * (1 / sqrt(dot(n, n)));
        if (br.wantAt > 0 && now_s > br.wantAt && now_s - br.wantAt < 0.5) {   // how fast the swell's plane turns (rad/s)
            const Vec& p = br.wantPrev;
            swellSpin = Vec{p.y * zoneWant.z - p.z * zoneWant.y, p.z * zoneWant.x - p.x * zoneWant.z, p.x * zoneWant.y - p.y * zoneWant.x} * (1 / (now_s - br.wantAt));
        }
        br.wantPrev = zoneWant; br.wantAt = now_s;
    } else br.wantAt = 0;
    // tug2 r3 (25 Dec 2026, the user: "ships rock far too much, even in calm shallow water" -- small boats should move some,
    // big ships barely at all). A hull answers a wave by how long the wave is against the hull (the response operator: a
    // wave shorter than the hull lifts one end while the other sits in a trough, the forces cancel; heave and pitch RAOs fall
    // from ~1 at lambda >> L to ~0 at lambda < L) and by how much water it must move (a heavy displacement has the inertia
    // and the added mass to average the sea out). The six columns sampled points, so a 145 m ship followed every 100 m swell
    // as a 6 m boat follows a ripple. size = the larger of (length - 20 m) / 100 m and (log10 tonnes - 2) / 2.3, 0..1
    // (speedboat/tender/trawler ~0, tug 0.29, coasters ~0.5, the 145 m ships 1). Each column's surface is pulled toward the
    // hull's mean (spatial bridging, up to 0.85) and the whole response toward the sea's slow mean (heave gain 1 - 0.75 size),
    // and the tilt and heave damping grow by (1 + 2 size). [Boats.<class>] WaveSize overrides size (0 = as before).
    const double tonnes = m0 / 1000, sizeK = (std::max)(0.0, (std::min)(1.0, classNum(classOf(v), L"WaveSize",
        (std::max)((2 * h.e.x - 2000) / 10000, (log10(tonnes > 1 ? tonnes : 1) - 2) / 2.3))));
    const double bridgeK = (std::max)(ride, 0.85 * sizeK), heaveK = 1 - 0.75 * sizeK;
    if (sizeK > 0 && zg > 0) {   // the swell's plane the righting and the tilt damping follow: flattened the same way
        Vec n2 = Vec{0, 0, 1} + (zoneWant + Vec{0, 0, -1}) * heaveK;
        zoneWant = n2 * (1 / sqrt(dot(n2, n2)));
        swellSpin = swellSpin * heaveK;
    }
    if (ng) {
        if (br.surfAvgAt <= 0 || now_s - br.surfAvgAt > 2 || now_s < br.surfAvgAt) br.surfAvg = szMean;
        else br.surfAvg += (szMean - br.surfAvg) * (1 - exp(-(now_s - br.surfAvgAt) / 20.0));
        br.surfAvgAt = now_s;
    }
    int k6 = -1;
    double colD[3] = {0, 0, 0}; int colN[3] = {0, 0, 0};   // r17: each station's mean depth under the surface (hull heights), for the wet span
    double colDS[3][2] = {{-9, -9}, {-9, -9}, {-9, -9}};   // r5: each station's depth per side (+0.8 / -0.8 of the half beam)
    for (double xs : X)
        for (double ys : Y) {
            k6++;
            Vec a = world(h.c.x + h.e.x * xs, h.c.y + h.e.y * ys, h.c.z - h.e.z);
            Vec b = world(h.c.x + h.e.x * xs, h.c.y + h.e.y * ys, h.c.z + h.e.z);
            if (a.z > b.z) std::swap(a, b);
            double span = b.z - a.z;
            if (!got[k6]) continue;
            double sz = (szs[k6] - zks[k6]) + ((szMean - zkMean) - (szs[k6] - zks[k6])) * ride + zks[k6];   // only the ocean's short waves bridged
            if (sizeK > 0) { sz += (szMean - sz) * bridgeK; sz = br.surfAvg + (sz - br.surfAvg) * heaveK; }   // tug2 r3: by hull size
            double d = (sz - a.z) / span;
            colD[k6 / 2] += d; colN[k6 / 2]++; colDS[k6 / 2][k6 % 2] = d;
            d = d < 0 ? 0 : d > 1 ? 1 : d;
            sub += d / 6;
            if (d >= 0.999) deckUnder++;
            if (d > 0.001 && d < 0.999) pierce++;
            if (d > 0) impulse(root, {0, 0, m0 * g * colLift(d) / 6}, a + (b + a * -1) * (d / 2));
        }
    static std::unordered_map<uintptr_t, DWORD> toldAt;  // per boat: with one shared clock only the first boat was ever logged
    DWORD& told = toldAt[v];
    if (kStatusLog && loggingOn() && GetTickCount() - told > 1000) {
        told = GetTickCount();
        double lim = 0, rpm = rpmNow(v, &lim);
        MT_LOG("boat %s: %.0f%% under, %.0f km/h (ahead %.1f), throttle %.2f brake %.2f steer %.2f, mass %.0f kg, gear %+d, prop %.2f, engine %s %.0f/%.0f rpm, pump %s %.2f; game surface z %.0f..%.0f; pitch %+.1f roll %+.1f deg", objName(classOf(v)).c_str(),
               100 * sub, sqrt(dot(vel, vel)) * 0.036, dot(vel, f) * 0.036, get<float>(v + oThrottle), get<float>(v + oBrake), get<float>(v + oSteer), m, gearDir(v), propShare(v),
               engineRunning(v) ? "on" : "off", rpm, lim, oPtoOn >= 0 && get<uint8_t>(v + oPtoOn) ? "ON" : "off", oPtoThr >= 0 ? get<float>(v + oPtoThr) : -1.0f, gameLo, gameHi,
               asin(f.z > 1 ? 1 : f.z < -1 ? -1 : f.z) * 57.2957795, asin(r.z > 1 ? 1 : r.z < -1 ? -1 : r.z) * 57.2957795);
        gameLo = 1e18; gameHi = -1e18;
    }
    if (br.nearM < kNearM) {   // wake3: from the hull's contact, with the propeller wash for the centre streak
        double front = 1, back = -1;
        double left = -1, right = 1;
        // r5 (20 Dec 2026, the user on the trawler heeled in a hard turn: the bow foam "sized like the whole big ship"): the
        // span along the hull from each station's WETTER side (heeled, the mean of both sides read dry while the low side was
        // in), and the span across from each side's deepest station, the same way (+0.8 right, -0.8 left)
        if (colN[0] && colN[1] && colN[2]) {
            const double D[3] = {(std::max)(colDS[0][0], colDS[0][1]), (std::max)(colDS[1][0], colDS[1][1]), (std::max)(colDS[2][0], colDS[2][1])};
            wetSpan(D, front, back);
            const double R = (std::max)({colDS[0][0], colDS[1][0], colDS[2][0]}), Lf = (std::max)({colDS[0][1], colDS[1][1], colDS[2][1]});
            if (R > 0 || Lf > 0) {   // the depth across, linear through the two sides (y = +0.8 R, -0.8 L), clipped to the box
                const double k = (R - Lf) / 1.6, at0 = Lf + k * 0.8;   // depth(y) = at0 + k y
                auto clip = [](double y) { return y < -1 ? -1.0 : y > 1 ? 1.0 : y; };
                if (fabs(k) < 1e-6) { left = -1; right = 1; }
                else { const double y0 = clip(-at0 / k); if (k > 0) { left = y0; right = 1; } else { left = -1; right = y0; } }
                if (right - left < 0.2) { const double m = 0.5 * (left + right); left = m - 0.1; right = m + 0.1; }
            }
        }
        // r8 (21 Dec 2026, the user: the foam on the sides is too thick, the ship's whole width is used -- hulls flare out
        // over the waterline): the beam the water actually meets, measured. Five times a second, at three stations (+0.6,
        // 0, -0.6 half lengths), a line from 1.3 half beams out toward the centreline at the DRAWN sea's height there, on
        // the hull's own collision (complex): where it hits is the waterline's half width on that side. The widest station
        // per side, eased (0.3 s), narrows the depth-based span above (never widens it). No hit: the span above stands.
        {
            static uintptr_t fTrace = api->find_object("Function", "K2_LineTraceComponent", "PrimitiveComponent");
            static const int pS = fTrace ? off(fTrace, "TraceStart") : -1, pE = fTrace ? off(fTrace, "TraceEnd") : -1, pC = fTrace ? off(fTrace, "bTraceComplex") : -1,
                             pH = fTrace ? off(fTrace, "HitLocation") : -1, pR = fTrace ? off(fTrace, "ReturnValue") : -1;
            if (fTrace && pS >= 0 && pE >= 0 && pC >= 0 && pH >= 0 && pR >= 0 && now_s - br.wlAt > 0.2) {
                const bool first = br.wlAt <= 0 || now_s - br.wlAt > 2;
                const double dtw = first ? 0 : now_s - br.wlAt;
                br.wlAt = now_s;
                double hr = -1, hl = -1;
                for (double xs : {0.6, 0.0, -0.6})
                    for (int side : {1, -1}) {
                        const Vec c0 = world(h.c.x + h.e.x * xs, h.c.y, h.c.z);
                        const double zs = sea::surface(c0.x, c0.y, sea::base);
                        Vec s0 = world(h.c.x + h.e.x * xs, h.c.y + side * 1.3 * h.e.y, h.c.z), e0 = world(h.c.x + h.e.x * xs, h.c.y, h.c.z);
                        s0.z += zs - c0.z; e0.z += zs - c0.z;   // level, at the drawn sea there
                        alignas(16) unsigned char q[0x400] = {0};
                        memcpy(q + pS, &s0, 24); memcpy(q + pE, &e0, 24); q[pC] = 1;
                        api->process_event(root, fTrace, q);
                        if (!q[pR]) continue;
                        Vec hit; memcpy(&hit, q + pH, 24);
                        const double dAcross = fabs(dot(hit + c0 * -1.0, r));   // its distance from the centreline, across the hull
                        double& m = side > 0 ? hr : hl;
                        if (dAcross > m) m = dAcross;
                    }
                auto easeW = [&](double& x, double want) { if (want <= 0) return; if (x <= 0 || first) x = want; else x += (want - x) * (1 - exp(-dtw / 0.3)); };
                easeW(br.wlR, hr); easeW(br.wlL, hl);
            }
            if (br.wlR > 0 && h.e.y > 1) right = (std::min)(right, (std::min)(1.0, br.wlR / h.e.y));
            if (br.wlL > 0 && h.e.y > 1) left = (std::max)(left, -(std::min)(1.0, br.wlL / h.e.y));
            if (right - left < 0.2) { const double m2 = 0.5 * (left + right); left = m2 - 0.1; right = m2 + 0.1; }
        }
        wakeNote(v, br, world(h.c.x, h.c.y, h.c.z), f, vel, pierce, sub, h.e.x, h.e.y,
                 fabs((double)get<float>(v + oThrottle)) * (gearDir(v) != 0 ? 1.0 : 0.0), front, back, left, right, yawNow(root));
    }
    if (double dl = classNum(classOf(v), L"DesignLoadT", 0); dl > 0) shipWater(br, dl, m, m0, u.z, deckUnder, sub, dt);
    // boatfx (24 Dec 2026, the user on a 2,000 hp speedboat: off a crest at speed the nose tips down in the air; a planing
    // hull keeps flying level or bow-up -- a backflip is likelier than a nose dive). The 24 Dec 12:56 log: 0% under at pitch
    // -10, then -36 and -58 deg a second later. A small hull (< 25 m, < 1,000 t, not a sub) over 8 m/s and clear of the
    // water (under 2%): the air under its flat bottom eases its pitch toward the flight path + AirNoseUpDeg (4) at
    // [Boats] AirPitch (3/s) x the speed share (full from 25 m/s). A nose-DOWN turn beyond that is taken out; a nose-UP turn
    // keeps its momentum unless the bow is already 15 deg over that attitude. Gravity has no lever about the mass centre,
    // and nothing else of ours acts in the air (the return below), so this is the hull's whole flight. AirPitch=0: off.
    if (sub <= 0.02 && kAirPitch > 0 && m0 < 1.0e6 && 2 * h.e.x < 2500 && fAngVel && fAngImp && u.z > 0.3 && classNum(classOf(v), L"Submarine", 0) <= 0) {
        const double vh = sqrt(vel.x * vel.x + vel.y * vel.y);
        if (vh > 800) {
            unsigned char p[0x40] = {0};
            api->process_event(root, fAngVel, p);
            Vec om; memcpy(&om, p + 8, 24);
            const double pitch = asin(f.z > 1 ? 1 : f.z < -1 ? -1 : f.z), path = atan2(vel.z, vh);
            const double want = (std::max)(-0.05, (std::min)(0.25, path)) + kAirNoseDeg * 3.14159265358979 / 180;   // falling, never below ~level: it lands stern first
            const double wp = dot(om, r);                        // the turn about the hull's right: + = nose down (f x r = u)
            double e = -1.5 * (want - pitch) - wp;               // the turn wanted (+ nose down) minus the turn it has
            if (e > 0 && pitch < want + 0.26) e = 0;             // turning nose-up faster than wanted: momentum kept (to 15 deg over)
            if (e != 0) {
                Vec dv = r * (e * (std::min)(1.0, kAirPitch * (std::min)(1.0, (vh - 800) / 1700) * dt));
                unsigned char q[0x40] = {0};
                memcpy(q, &dv, 24);
                q[32] = 1;
                angImpulse(root, q);
            }
        }
    }
    if (sub <= 0) {          // clear of the water: what salvage is (22 Nov 2026: this return came first, so it never drained)
        br.lastSub = 0;
        if (br.flood > 0) salvage(v, br, 0);
        return;
    }
    Vec mid = world(h.c.x, h.c.y, h.c.z);
    Vec com = mid;   // tug2: the hull's centre of mass (the contact clip, the drift, the engine's extra power, the side drag's height)
    if (fGetCom && pComRet >= 0) {
        unsigned char c[0x40] = {0};
        api->process_event(root, fGetCom, c);
        Vec cm{}; memcpy(&cm, c + pComRet, 24);
        if (cm.x || cm.y || cm.z) com = cm;
    }
    // tug2 r3 (25 Dec 2026, the user: ships are shoved violently by small impacts -- bumping another ship, cargo sacks landing
    // on the trawler's deck pushed it back hard): the solver resolves an overlap (a sack spawned into the deck, two hulls
    // touching) with a velocity kick, and a hull 20 t and up took it in full. Per tick, the gain in horizontal speed is held
    // to what our own push gave last tick plus ContactAccel (4 m/s2 x (1 - 0.7 size): the trawler ~3.4, the ships 1.2), and
    // the gain in yaw rate to 0.4 x (1 - 0.6 size) rad/s2; any more is taken back. Losses (a hull stopping on a pier) pass.
    // [Boats.<class>] ContactAccel (cm/s2, 0 = off).
    if (m0 >= 20000 && fAngVel && fAngImp) {
        const double tNow = now_s, dtc = tNow - br.cvAt;
        unsigned char p[0x40] = {0};
        api->process_event(root, fAngVel, p);
        Vec om; memcpy(&om, p + 8, 24);
        if (br.cvAt > 0 && dtc > 0 && dtc < 0.25) {
            const double aMax = classNum(classOf(v), L"ContactAccel", 0);
            if (aMax > 0) {
                const double s0h = sqrt(br.cvPrev.x * br.cvPrev.x + br.cvPrev.y * br.cvPrev.y), s1h = sqrt(vel.x * vel.x + vel.y * vel.y);
                const double allow = (br.pushA + aMax) * dtc, gain = s1h - s0h;
                if (gain > allow && s1h > 1) {
                    const double cut = gain - allow;
                    impulse(root, Vec{-vel.x / s1h, -vel.y / s1h, 0} * (m * cut / dt), com);
                    vel = vel + Vec{-vel.x / s1h, -vel.y / s1h, 0} * cut;
                }
                const double yAllow = 0.4 * (1 - 0.6 * sizeK) * dtc, yGain = fabs(om.z) - fabs(br.yawPrev);
                if (yGain > yAllow) {
                    unsigned char q[0x40] = {0};
                    Vec dv{0, 0, -(om.z > 0 ? 1 : -1) * (yGain - yAllow)};
                    memcpy(q, &dv, 24); q[32] = 1;
                    angImpulse(root, q);
                    om.z += dv.z;
                }
            }
        }
        br.cvPrev = vel; br.yawPrev = om.z; br.cvAt = tNow;
    }
    // [Boats.<class>] FuelT: tonnes of fuel in a full tank. The game's fuel weighs nothing (22 Nov 2026: a ship's mass never
    // moved with 1,000,000 l aboard or burnt), so it presses down at the hull's middle and sits the ship lower.
    if (double ft = fFuelRatio ? classNum(classOf(v), L"FuelT", 0) : 0; ft > 0) {
        struct { float ret; } q = {0};
        api->process_event(v, fFuelRatio, &q);
        if (q.ret > 0) impulse(root, {0, 0, -ft * 1000 * g * (q.ret < 1 ? q.ret : 1)}, mid);
    }
    // ships2: ballast water. An empty ship pumps in sea water to sit deeper and trimmed by the stern, so its screw stays
    // under in a seaway; as cargo comes aboard it pumps it out. [Boats.<class>] BallastT (tonnes held with no cargo;
    // default 0.35 x DesignLoadT, 0 = off), less the cargo aboard, eased over ~40 s, pressing at BallastAft (0.4) of the
    // half length aft of the middle, low in the hull. A force, not mass: a load at or over BallastT sits exactly as before.
    if (double dl = m0 >= 1.0e6 ? classNum(classOf(v), L"DesignLoadT", 0) : 0; dl > 0 && br.flood <= 0 && !(oSeller >= 0 && get<uintptr_t>(v + oSeller))) {   // dealer ships keep their bay's waterline
        const double full = classNum(classOf(v), L"BallastT", 0.35 * dl), want = (std::max)(0.0, full - (m - m0) / 1000);
        br.ballastT = br.ballastT < 0 ? 0 : br.ballastT + (want - br.ballastT) * (dt / 40 > 1 ? 1 : dt / 40);
        if (br.ballastT > 1) impulse(root, {0, 0, -br.ballastT * 1000 * g}, world(h.c.x - h.e.x * classNum(classOf(v), L"BallastAft", 0.4), h.c.y, h.c.z - h.e.z * 0.8));
        if (fabs(br.ballastT - br.ballastSaid) > 250 || (br.ballastSaid > 0 && br.ballastT < 1)) {
            br.ballastSaid = br.ballastT;
            MT_LOG("boat %s: ballast %.0f t (cargo %.0f t, empty %.0f t)", objName(classOf(v)).c_str(), br.ballastT, (m - m0) / 1000, full);
        }
    }
    {   // PlaneLift: going ahead fast the water holds the hull up, a share of its weight growing with speed squared, a
        // little forward of the middle (it lifts the bow onto the plane). Only while it is in the water at all.
        double pl = classNum(classOf(v), L"PlaneLift", kPlaneLift);
        if (pl > 0 && dot(vel, f) > 0 && speedShare > 0.05) {
            double share = speedShare * speedShare, wet = sub * 3 < 1 ? sub * 3 : 1;
            impulse(root, {0, 0, m0 * g * pl * share * wet}, world(h.c.x + h.e.x * 0.2, h.c.y, h.c.z - h.e.z * 0.5));
        }
    }
    Vec rel = vel;  // the water's own vertical motion is not drag: damp the hull against the moving surface
    // 18 Dec 2026 (the user: winched cargo under the sub goes crazy while lifting): the swell's motion dies away with depth
    // (deep water: e^-kz, ~32 m e-fold for the 200 m swell). Damped against the SURFACE rate, a sub 100 m down heaved and
    // rocked with every wave (16:26-16:28 15 Dec log: parked, nobody aboard, 0-8 km/h, pitch/roll +-7 deg at 107 m), and
    // the winch rope yanked the hanging cargo with it. So the reference fades with the hull top's depth under the surface.
    const double topUnder = ng ? szMean - (mid.z + h.e.z) : 0, swellReach = topUnder > 0 ? exp(-topUnder / 3200) : 1;
    // boats4 (the user: the speedboat "too buoyant" in some places, "not buoyant against the waves" in others; 16:11 log at
    // 50-65 km/h: 0-12% under, then 89-100%, again and again): the heave was damped against how fast the water rises at a
    // FIXED point, but a hull running at 17 m/s sees the surface rise at that plus its speed times the slope (the
    // material rate). Climbing a wave face it was held down (ploughed in, 100% under), down its back held up (launched,
    // 0%). The slope term follows the wave the way the hull crosses it; a ship's slow way makes it tiny.
    {
        const double dl = h.e.x > 40 ? h.e.x : 40;   // over the hull's own length: a chop shorter than the hull averages out
        const double sx = (swell(mid.x + dl, mid.y) - swell(mid.x - dl, mid.y)) / (2 * dl), sy = (swell(mid.x, mid.y + dl) - swell(mid.x, mid.y - dl)) / (2 * dl);
        rel.z -= (swellRate(mid.x, mid.y) + vel.x * sx + vel.y * sy) * swellReach;
    }
    swellSpin = swellSpin * swellReach;
    // 27 Nov 2026 (a loaded coaster, 1.5 deg bow-up, crept astern at 1-2 km/h in neutral): the heave damping was along the
    // hull's up, so on a trimmed hull it had a fore-aft part, and with LandDamp braking the fall harder than the rise it
    // no longer averaged out over the swell -- a steady push aft (bow up) or ahead (bow down). It is along the world's up.
    double vf = dot(vel, f), vs = dot(vel, r), vu = rel.z;
    // boatfx: a planing hull leaving the water off a crest (mostly out, rising off the surface, over 8 m/s ahead): the
    // swell's turn and the righting no longer pitch its nose down, and its nose-up turn is not damped -- it takes off the
    // way it climbed the face (the air rule above takes over once it is clear)
    const bool launching = kAirPitch > 0 && m0 < 1.0e6 && 2 * h.e.x < 2500 && sub < 0.35 && vu > 30 && vf > 800;
    const double rhl = sqrt(r.x * r.x + r.y * r.y) + 1e-9;
    const Vec rh{r.x / rhl, r.y / rhl, 0};                       // the hull's right, level: the pitch axis (+ = nose down)
    double w = sub > 0.5 ? 1 : sub * 2;  // the drag of a hull that sits in the water, not of one barely touching it
    // ships2 (24 Dec 2026, the user: an empty ship "struggles to pick up speed" and pitches its screws out of the water): a
    // ship's light waterline is ~0.23-0.29 of its box (s0), so empty it sat at w ~0.25-0.6 -- push, heave, pitch and roll
    // damping all halved and flapping with every swell. A ship (1,000 t and up) counts as fully wet from 0.8 of its light
    // share, so empty = laden here; less only when it really rises out. Laden (sub > 0.5) is unchanged.
    if (m0 >= 1.0e6 && s0 < 0.6) w = sub >= 0.8 * s0 ? 1 : sub / (0.8 * s0);
    // r17 (20 Dec 2026, the user: "steering now has a delay in some instances"): the rudder push and the yaw damping were
    // both x w, the hull's wet share. Since boats4 a planing hull rides at 5-35% under on the spectrum swell (the 20 Dec
    // 19:13 log: 5% at 60 km/h several times), so w fell to 0.1-0.7 and the turn's time constant 1 / (DragTurn x w) grew to
    // ~7 s: a held steer took seconds to bite whenever the hull was light. The rudder and the skeg sit at the bottom and stay
    // in the water (the rudder already fades with its own depth, propWet), so the turn uses at least half a hull's worth
    // while the hull touches the water at all. Rudder and yaw damping scale together: the steady turn rate is unchanged.
    const double wTurn = sub > 0 ? (std::max)(w, 0.5) : 0;
    // r7 (21 Dec 2026, the user: "ships turn far too easily ... spins them around with no momentum"): the turn's damping was
    // a rate change of DragTurn per second (1/s) whatever the hull, so every boat, the 145 m freighter as much as the 6 m
    // speedboat, reached its turn rate and lost it again within ~1 s -- and r2's full key lock tripled the rudder. Now the
    // yaw has momentum by size: turnInertia = hull length / 25 m, 1..6 ([Boats.<Class>] TurnInertia overrides). The turn's
    // damping and the rudder are both divided by it, so the time to build or lose a turn grows with the hull (the trawler
    // ~1.7 s, a coaster ~2.8 s, the freighter ~5.8 s; the speedboat stays at 1 s); the rudder is also divided by its square
    // root, so a big ship's steady turn is slower too, and the propeller's wash over the rudder counts less on a big ship.
    // r11 (21 Dec 2026, the user: the trawler, 41 m and 105 t, turns way too fast at 1.7): the larger of length / 25 m and
    // the cube root of the light weight in tonnes / 1.6 -- trawler 2.9, superyacht 3.4, tug ~4.8, ferry 5.6, coasters and up
    // the cap of 8; the speedboat, tender and fishing boat stay at 1
    const double turnInertia = (std::max)(1.0, classNum(classOf(v), L"TurnInertia",
        (std::min)(8.0, (std::max)({1.0, 2 * h.e.x / 2500.0, cbrt(m0 / 1000.0) / 1.6}))));
    // Towed (the user, 2026-11-13: "it's all water", a tug should pull a boat easily): nobody aboard driving it and its
    // engine off, its fore-and-aft drag is [Boats] TowedDrag of the usual (0.3). Side drag stays: that is what makes it follow.
    double fwdDrag = kFwd;
    if (kTowedDrag < 1 && !crewed(v) && !engineRunning(v)) fwdDrag *= kTowedDrag;
    fwdDrag *= fishing::dragScale(v);   // fishing.hpp: a net out drags the boat, more as it fills
    double upDrag = kUp * (1 + 2 * sizeK);   // tug2 r3: a big displacement heaves sluggishly
    if (vu < 0) upDrag *= 1 + classNum(classOf(v), L"LandDamp", kLandDamp);   // falling into the water: brake it harder (jumps)
    // boats4: the way through the water was braked in proportion to the whole mass, cargo included, against a push sized
    // for the light ship, so a coaster carrying 1.3 x its own weight made 0.43 of its speed (24 -> ~10 km/h). A hull's
    // resistance grows with its wetted surface, which a deeper draft adds to far more slowly than the load: (m / m0)^0.25,
    // ~1.23 for the loaded coaster (L x (B + 2 draft) goes 20 -> 24), so it keeps ~80% of its speed, ~10.5 kn.
    const double mFwd = m > m0 && m0 > 0 ? m0 * pow(m / m0, 0.25) : m;
    // engine (23 Dec 2026): k = installed power / factory power (enginePowerK). Above the stock top speed -- the tune's
    // thrust over this drag, with the propeller and the load, or TopKmh if lower -- a stronger engine meets drag growing
    // with speed squared, so its top speed is stock x sqrt(k) and the push x k shows as acceleration. k = 1: untouched.
    // tug2 r3 (25 Dec 2026, the user: the tug with a big engine is "far too fast, gains and loses speed too quickly"): a
    // displacement hull (50 t and up) cannot use what a planing hull does with more power. Its drag past hull speed grows
    // ~v^6 (the bow wave it climbs), not v^2, and the screw it can swing absorbs only part of the extra power at low speed.
    // So engK here = 1 + (installed / factory - 1) x [Boats.<class>] PowerUse (0.25) and the drag over the stock top speed
    // grows as (v / stock top)^(PowerExp - 1) (6): the 13,098 hp tug (x5.0) pushes x2.0 and tops out ~x1.12, ~29 km/h, not
    // 58. Planing hulls keep x engK and v^2.
    const double engRaw = enginePowerK(v, br.engK, br.engAt), displ = m0 >= 50000 ? 1 : 0;
    const double pExp = classNum(classOf(v), L"PowerExp", displ ? 6.0 : 2.0);
    const double engK = engRaw > 1 && displ ? 1 + (engRaw - 1) * classNum(classOf(v), L"PowerUse", 0.25) : engRaw;
    double engKnee = 0;   // cm/s, the stock top speed through the water
    if (engK > 1 && vTop > 1 && mFwd > 0) {
        engKnee = vTop * propFactor(v) * (m0 > 0 ? m0 / mFwd : 1);
        const double tk = classNum(classOf(v), L"TopKmh", 0) / 0.036;
        if (tk > 1 && tk < engKnee) engKnee = tk;
        const double over = fabs(vf) / engKnee;
        if (over > 1) fwdDrag *= pow(over, pExp - 1);
    }
    if (!br.engSaid && oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl)) {   // one line per boat, when first driven
        br.engSaid = true;
        std::string key;
        const double hp = enginePowerHp(v, key);
        const std::string cn = objName(classOf(v));
        const double st = iniNum(INI, L"EngineStock", std::wstring(cn.begin(), cn.end()).c_str(), 0);
        MT_LOG("boat %s: engine %s %.0f hp, factory %s -> power x%.2f, thrust x%.2f, top speed x%.2f%s", cn.c_str(), key.empty() ? "(blueprint's)" : key.c_str(), hp,
               st > 0 ? (std::to_string((int)(st + 0.5)) + " hp").c_str() : "not known yet (no boat of this class seen with its factory engine)",
               engRaw, engK, engK > 1 ? topK(engK, pExp) : engK, engKnee > 0 ? (" (stock top " + std::to_string((int)(engKnee * 0.036 + 0.5)) + " km/h)").c_str() : "");
    }
    // drift (23 Dec 2026, the user: "ships drift with the waves since there's no anchor"): the hull is dragged against the
    // WATER, which moves -- the Stokes drift of the swell (sea::current), at the hull's mean wet depth (the drift dies as
    // e^-2kd, so a sub deep down feels none). A floating hull then drifts at the water's speed with the waves; a driven one
    // makes its way relative to it. That is the push on the hull: drag x drift, x the wet share w (exposure), and the drift
    // grows with the square of the wave height, so it is ~1 cm/s in a calm 1 m sea and tens of cm/s in a rough zone.
    // [Boats] WaveDrift (1 = physical, 0 = off). Dealer boats never drift off their bays.
    Vec cur{0, 0, 0};
    if (kWaveDrift > 0 && !(oSeller >= 0 && get<uintptr_t>(v + oSeller))) {
        double ox, oy, sx, sy;
        sea::current(mid.x, mid.y, (topUnder > 0 ? topUnder : 0) + h.e.z * (sub < 1 ? sub : 1), sea::zoneClock, ox, oy, sx, sy);
        const double k = kWaveDrift * kWaveScale * kWaveScale;
        cur = {sx * k, sy * k, 0};
        BtWeather bw;   // leeway: 2 % of the wind (the Storm Weather plugin's, when installed) on a hull at the surface
        if (topUnder <= 0 && btWeather(loc.x, loc.y, loc.z, bw)) cur = cur + Vec{bw.wind[0] * 0.02, bw.wind[1] * 0.02, 0};
        if (br.nearM < kNearM && (now_s - br.driftSaid > 15 || now_s < br.driftSaid)) {
            br.driftSaid = now_s;
            const double sp = sqrt(cur.x * cur.x + cur.y * cur.y), push = m * w * sqrt(pow(dot(cur, f) * fwdDrag * mFwd / m, 2) + pow(dot(cur, r) * kSide, 2));
            MT_LOG("wave drift: %s %.1f cm/s toward %.0f deg, waves %.1f of it, the rest wind (orbital %.0f cm/s now, wet %.0f%%), push %.1f kN = %.4f g", objName(classOf(v)).c_str(),
                   sp, atan2(cur.y, cur.x) * 57.29577951308232, sqrt(sx * sx + sy * sy) * k, sqrt(ox * ox + oy * oy) * kWaveScale, w * 100, push / 100000, push / (m * g));
        }
    }
    // tug2 (24 Dec 2026, the user: a tug "drifts/steers to the left"): the hull's centre of mass, for the pushes that must
    // not turn it -- the drift and the engine's extra power. mid is the hull box's middle, which on the tug sits 24 cm fore
    // of the mass centre, so the drift's side push there yawed the hull.
    // (com: the mass centre, read where mid is set)
    // the hull's drag on its own way through the water at mid, as before; the drift's share of it (drag x the water's own
    // speed) at the mass centre, so the water carries the hull along without turning it (tug2)
    // tug2 r3 (the user: the tug "tilts oddly when steering", a hull should lean only mildly): the side drag acted at the
    // box's middle, 1.6 m under the tug's mass centre, so every sideslip in a turn heeled it hard outward. It now acts 70% of
    // the way up to the mass centre's height (a mild outward heel, as real hulls show); fore/aft and heave stay at mid.
    const Vec sideAt = mid + u * (dot(com + mid * -1, u) * 0.7);
    impulse(root, f * (-mFwd * fwdDrag * w * vf) + Vec{0, 0, -m * upDrag * w * vu}, mid);
    impulse(root, r * (-m * kSide * w * vs), sideAt);
    if (cur.x || cur.y) impulse(root, f * (mFwd * fwdDrag * w * dot(cur, f)) + r * (m * kSide * w * dot(cur, r)), com);
    anchor::pull(v, root, m, vel, loc, f, r, u, cur);
    if (fAngVel && fAngImp) {
        unsigned char p[0x40] = {0};
        api->process_event(root, fAngVel, p);
        Vec om; memcpy(&om, p + 8, 24);
        // 26 Nov 2026 (the user: the hull hums): writing the angular velocity every frame, even by a hair, overwrites
        // what the solver just decided and the hull fights itself. Below a whisker of rotation it is left alone.
        if (dot(om, om) < 1e-4) {   // 0.01 rad/s
            unsigned char q0[0x40] = {0};
            (void)q0;
        } else {
        unsigned char q[0x40] = {0};
        Vec yaw{0, 0, om.z}, tilt{om.x - swellSpin.x, om.y - swellSpin.y, 0};  // roll and pitch damped harder than turning; in a zone, relative to the swell
        if (launching) { const double tp = dot(tilt, rh); if (tp < 0) tilt = tilt + rh * -tp; }   // boatfx: no nose-down push off a crest
        Vec dv = yaw * (-kTurn * wTurn * dt / turnInertia) + tilt * (-kTilt * (1 + 2 * ride + 2 * sizeK) * w * dt);   // at speed the rocking dies faster (WaveRide); tug2 r3: and on a big hull
        memcpy(q, &dv, 24);
        q[32] = 1;  // bVelChange: a rate, whatever the mass
        angImpulse(root, q);
        }
    }
    // A driven submarine (22 Nov 2026, user: Ctrl dives far too slowly, holding it must keep it on the seabed, left alone it
    // drifts up; "model it like a real sub"). Ballast tanks: Ctrl floods them, Space blows them with compressed air, and
    // while a key is held (23 Nov 2026: let go and they trim neutral, the depth hold keeps it there). From -1 (flooded) to +1 (blown), with a trim band
    // around 0 where the sub is neutral and holds its depth (SubHold damps its vertical speed, which also cancels the slow
    // rise the game itself gives a body under water). Flooded it sinks with [Boats.<class>] SubDive of its weight and keeps
    // pressing on the floor; blown it rises with SubRise and floats out at the surface.
    // Under way ahead (W held, over PlanesFrom of TopKmh) Space/Ctrl ALSO work the dive planes: the nose goes up / down
    // to PitchDeg x the speed share, and SubLevel holds it at that pitch (level with the keys up). 22 Nov 2026 b (user:
    // "yes"): the tanks blow / flood with them, so Space+W is a powered climb nose-up and Ctrl+W a dive nose-down.
    if (classNum(classOf(v), L"Submarine", 0) > 0 && oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl)) {
        Vec com = mid;
        if (fGetCom && pComRet >= 0) {
            unsigned char c[0x40] = {0};
            api->process_event(root, fGetCom, c);
            Vec cm{}; memcpy(&cm, c + pComRet, 24);
            if (cm.x || cm.y || cm.z) com = cm;
        }
        uintptr_t cls = classOf(v);
        const bool flat = batteryFlat(v, cls);
        LONG k = flat ? 0 : subKeys, kd = flat ? 0 : subDrive;
        double top = classNum(cls, L"TopKmh", 0) / 0.036;
        if (top <= 1) top = vTop;
        double share = top > 1 ? vf / top : 0;
        share = share < 0 ? 0 : share > 1 ? 1 : share;
        (void)kd;
        bool planes = helm::lever(v) > 0.05 && share > classNum(cls, L"PlanesFrom", 0.25);
        double& b = subTank[v];
        if (k) {
            double was = b;
            b += (k == 1 ? classNum(cls, L"BlowRate", 0.5) : -classNum(cls, L"FloodRate", 0.8)) * dt;
            b = b < -1 ? -1 : b > 1 ? 1 : b;
            static std::unordered_map<uintptr_t, double> saidB;
            if (fabs(b - saidB[v]) >= 0.25 || ((b == -1 || b == 1) && was != b)) {
                saidB[v] = b;
                MT_LOG("sub %s: ballast %+.2f (%s%s)", objName(cls).c_str(), b, b <= -0.99 ? "flooded" : b >= 0.99 ? "blown" : k == 1 ? "blowing" : "flooding",
                       planes ? (k == 1 ? ", planes nose up" : ", planes nose down") : "");
            }
        }
        {   // the keys up: logged once per release
            static std::unordered_map<uintptr_t, LONG> keyWas;
            if (keyWas[v] && !k) MT_LOG("sub %s: keys up at ballast %+.2f -- trimmed neutral, holding %.1f m", objName(cls).c_str(), b,
                                       sea::base ? (sea::base - loc.z) / 100 : 0.0);
            keyWas[v] = k;
        }
        if (!k) b = 0;   // 23 Nov 2026: no key, no tank change -- neutral, and the depth hold below keeps it where it is
        const double band = classNum(cls, L"TrimBand", 0.15);
        double eff = fabs(b) <= band ? 0 : (b - (b > 0 ? band : -band)) / (1 - band);
        double lift = eff * (eff > 0 ? classNum(cls, L"SubRise", 0.5) : classNum(cls, L"SubDive", 1.0));
        if (lift != 0) impulse(root, {0, 0, m0 * g * lift * w}, com);
        double hold = classNum(cls, L"SubHold", 3.0) * (1 - fabs(eff));
        if (hold > 0 && sub > 0.95) impulse(root, {0, 0, m * depthHold(v, loc.z, vel.z, hold, k != 0)}, mid);
        else subHoldZ.erase(v);
        // dive planes: a pitch target that eases in, so a tap does not kick the hull
        double want = planes ? (k == 1 ? 1 : k == 2 ? -1 : 0) * classNum(cls, L"PitchDeg", 20) * share : 0;
        double& pt = subPitch[v];
        double step = classNum(cls, L"PitchRate", 15) * dt;
        pt += want > pt + step ? step : want < pt - step ? -step : want - pt;
        double lv = classNum(cls, L"SubLevel", 3.0);
        if (fAngImp && lv > 0 && u.z > 0) {
            double fl = sqrt(f.x * f.x + f.y * f.y);
            Vec fh = fl > 1e-3 ? Vec{f.x / fl, f.y / fl, 0} : Vec{1, 0, 0};
            double pr = pt * 3.14159265358979 / 180;
            Vec d = Vec{0, 0, cos(pr)} + fh * (-sin(pr));    // the up the hull should have: tipped back = nose up
            Vec ax{u.y * d.z - u.z * d.y, u.z * d.x - u.x * d.z, u.x * d.y - u.y * d.x};   // u x d turns u toward d
            unsigned char q[0x40] = {0};
            Vec dv = ax * (lv * w * dt);
            memcpy(q, &dv, 24);
            q[32] = 1;
            angImpulse(root, q);
        }
    }
    // 21 Nov 2026 (user: out of the sub it drifts slowly upwards): nobody driving and under water, it holds its depth
    if (classNum(classOf(v), L"Submarine", 0) > 0 && !(oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl)) && sub > 0.95)
        impulse(root, {0, 0, m * depthHold(v, loc.z, vel.z, classNum(classOf(v), L"SubHold", 3.0), false)}, mid);
    // the little help the user asked for: a pull back upright while in the water, stronger the further it leans --
    // but only while it is still upright-ish. Full to 60 degrees of heel, fading to nothing at 90; a capsized boat
    // stays capsized (the user, 2026-11-13: "it doesn't automatically come back by itself ... you have to figure it
    // out"). The old roll-it-over-when-on-its-roof branch is gone.
    // 25 Nov 2026 (the user: "sometimes they capsize"): the righting help faded to nothing at 90 deg, so a boat knocked
    // past 60 deg rolled over and stayed there. It now keeps half its strength from 60 to 90 deg: a leaning boat is
    // pushed back up, a boat on its roof (past 90 deg) stays there, as the user wanted on 13 Nov.
    double fade = u.z <= 0 ? 0 : u.z >= 0.5 ? 1 : 0.5 + 0.5 * (u.z / 0.5);
    br.lastSub = sub;
    if (br.flood > 0) {
        salvage(v, br, sub);
        fade = 0;  // no righting help for a flooded boat
    }
    const bool subDriven = classNum(classOf(v), L"Submarine", 0) > 0 && oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl);
    if (fAngImp && kRight > 0 && fade > 0 && !subDriven) {
        const Vec want = zoneWant;   // the sky; in a wave zone the swell's plane over the hull's length and beam
        Vec ax{u.y * want.z - u.z * want.y, u.z * want.x - u.x * want.z, u.x * want.y - u.y * want.x};   // up x want: turns the hull's up toward it
        if (launching) { const double ap = dot(ax, rh); if (ap > 0) ax = ax + rh * -ap; }   // boatfx: the righting never noses it down off a crest
        unsigned char q[0x40] = {0};
        Vec dv = ax * (kRight * w * dt * fade);
        memcpy(q, &dv, 24);
        q[32] = 1;
        angImpulse(root, q);
    }
    // propeller and rudder at the stern, a third of the hull's height under the deck line's bottom
    float thr = get<float>(v + oThrottle), st = get<float>(v + oSteer);
    // 28 Nov 2026: a deadzone of 0.1 on the steer the rudder and the stern push use, rescaled so full lock stays full.
    // The steer probe read Steer flicking 0.03-0.09 with the keys untouched (not the assist: still there with it off).
    st = steerDead(st);
    const bool isSub = classNum(classOf(v), L"Submarine", 0) > 0;
    if (isSub && oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl)) {
        LONG kd = batteryFlat(v, br.cls) ? 0 : subDrive;
        double lev; if (kd & 3) thr = (kd & 1) ? 1.0f : -1.0f;
        if (helm::drive(v, &lev)) thr = batteryFlat(v, br.cls) ? 0.0f : (float)lev;   // 29 Dec 2026: W / S move the lever, it stays
        if (kd & 12) st = (kd & 4) ? -1.0f : 1.0f;
    }
    // r2 (20 Dec 2026, the user: the ships steer too weakly -- at speed, the steer key held fully, "a force pushes the
    // steering back toward centre"): the game's own Steer shrinks at speed (the 20 Dec 19:13 log: 0.30-0.39 at most at 60
    // km/h with the key held; MTVehicle.LimitSteeringByLateralG and its keyboard steer speed are car logic), and the 0.1
    // dead zone took a third of what was left -- ~0.3 of the rudder. A boat the local player drives now steers from the
    // keys (A/D or the arrows) itself, ramped to full lock in ~0.25 s; with no key down the game's Steer counts as before
    // (a pad, a remote driver, the AI). [Boats] KeySteer=0: the game's Steer only.
    if (!isSub && kKeySteer && v == gLocalPawn && oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl)) {
        const LONG kd = subDrive;
        const double want = ((kd & 8) ? 1.0 : 0.0) - ((kd & 4) ? 1.0 : 0.0), step = (want != 0 ? 4.0 : 8.0) * dt;
        br.keySt += (std::max)(-step, (std::min)(step, want - br.keySt));
        if (want != 0 || fabs(br.keySt) > fabs((double)st)) st = (float)br.keySt;
        else br.keySt = st;
    } else br.keySt = st;
    const bool unmanned = helm::alone(v);   // 29 Dec 2026: nobody at the wheel, the lever left where it was (ship_helm.hpp)
    if (unmanned) {
        Vec spin{}; if (fAngVel) { unsigned char q[0x40] = {0}; api->process_event(root, fAngVel, q); memcpy(&spin, q + 8, 24); }   // rad/s
        st = (float)helm::rudderNow(v, atan2(f.y, f.x), spin.z);
        if (isSub) thr = (float)helm::lever(v);
    } else if (v == gLocalPawn) helm::steered(v, st);
    if (isSub) {
        const bool driven = crewed(v);
        double load = fabs((double)thr) + (driven && !unmanned && subKeys == 1 ? 0.33 : 0);
        if (!battery(v, br.cls, load, driven)) { thr = 0; st = 0; }   // flat: nothing turns the screw, so nothing steers
    }
    Vec stern = world(h.c.x - h.e.x * 0.9, h.c.y, h.c.z - h.e.z * 0.6);
    // 26 Nov 2026 (the user: the speedboat still drives with its propeller out of the water): the screw and the rudder
    // bite only as deep as they sit under the drawn wave surface there -- none 10 cm clear of it, full 10 cm under.
    double propWet = 1, propDepth = 1e9; Vec propAt{};   // tug2 r7: how deep the screw is under the drawn sea (cm)
    if (!isSub) {
        double sz;
        // 23 Dec 2026 (user: a big ship's throttle "going crazy"; the 22:08/22:36 logs: Ship_OreCarrier1_C at 13-33% under,
        // screw wet flipping 0.01 <-> 1.00 every few seconds, the governed engine throttle 0.0..0.65 and the revs 520..596
        // with the pedal held): the sample sat 20% of the hull's height over the keel -- on an 18 m ship in ballast ~0.5 m
        // under the waterline, out of the water on every swell. A screw sits near the keel: at most 1 m over it.
        const Vec prop = world(h.c.x - h.e.x * 0.9, h.c.y, h.c.z - h.e.z + (std::min)(0.4 * h.e.z, 100.0));
        if (cachedSurface(v, bodyComp, mid, prop, sz)) { propWet = (sz - prop.z + 10) / 20; propWet = propWet < 0 ? 0 : propWet > 1 ? 1 : propWet; propDepth = sz - prop.z; propAt = Vec{prop.x, prop.y, sz}; }
    }
    // the gearbox picks the way the propeller turns: a reverse gear (negative ratio) backs as hard as ahead, neutral
    // idles (2026-11-11: throttle in R drove it forwards). The brake does nothing -- a boat has none; you stop by
    // going astern. The user, same day: "reverse should literally be the same", "brakes that do nothing".
    int dir = gearDir(v);
    if (double lev; !isSub && helm::drive(v, &lev)) { thr = (float)fabs(lev); if (lev != 0) dir = lev < 0 ? -1 : 1; }   // the lever or W / S, whatever the gearbox is in
    if (isSub) dir = thr < 0 ? -1 : 1;   // the game stops a motor under water: no gear -- the keys decide ahead or astern
    {
        LONG kk = isSub && oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl) && !batteryFlat(v, br.cls) ? subKeys : 0;
        animateParts(v, st, thr, dir, kk == 1 ? -1 : kk == 2 ? 1 : 0);   // 21 Nov: Ctrl (dive) tilts them UP (user)
    }
    // The push follows the driver's pedal, not the engine's revs (2026-11-15: "the fishing boat doesn't grab any grip
    // whatsoever"). On a boat the game's revs are the drivetrain's -- the propeller's -- so a boat whose engine is geared
    // to the prop can never pull away: the fishing boat's engine sat at its idle (1047 of 5500 rpm) at full throttle
    // while the tender's reached its limit (5454) and the tender went. The revs are still read and logged, and they
    // still tell us the pump has taken the power, but they do not decide the push any more.
    // The push: the driver's pedal, with the idle creep as the floor (0.25 -- idling in gear read 0.21), in the way
    // the gear picks. Not the engine's revs: on a boat those are the drivetrain's, so a boat geared to its propeller
    // can never pull away -- the fishing boat's engine sat at its idle (1047 of 5500 rpm) at full throttle while the
    // tender's reached its limit (5454) and the tender went (2026-11-15: "it doesn't grab any grip whatsoever").
    double mag = fabs((double)thr);
    // 25 Nov 2026 (the user: "all the wheels on submarines and ships are shaking"): the idle creep was a quarter of the
    // thrust on EVERY boat in the world, driven or not -- an anchored boat was pushed ahead at a quarter throttle every
    // frame, and the propeller's wheels fought it. It belongs to a boat somebody is driving.
    const bool helmed = crewed(v);
    // r2 (20 Dec 2026, the user: "boats move with no engine power", from neutral / just starting up): the idle creep pushed
    // every helmed boat at a quarter throttle in gear with the pedal up, engine running or not. Gone: no pedal, no push.
    // r2 (the user: the speedboat's engine "stops working" in big waves): the game stops a motor whose engine sits under its
    // own FLAT sea level (its waves are only drawn) -- 20 Dec 20:43 log: 59% under in a trough, revs 586 -> 93, engine off.
    // A surface boat pushes only with its engine running, but an engine the game cut while the boat was under way (pedal
    // down within 0.6 s, hull partly in the water, not flooded) counts as running: it keeps pushing, from the pedal or, for
    // the local driver, from W/S if the game zeroed the pedal, and the starter is turned to bring it back. Only a boat
    // fully under (98%) or flooded, or one its driver left, loses that.
    bool engOn = isSub || engineRunning(v) || !fIgnition || oEngComp < 0 || !get<uintptr_t>(v + oEngComp);   // no engine to ask: as before
    // r4 (20 Dec 2026, the user: the speedboat's engine still cuts in big waves -- the game judges "under water" by its
    // FLAT sea, 21:33 log: 42% under, idling, revs 805 -> 6, off): our own judgement, from the drawn sea (sea::surface:
    // the spectrum, the levels, the shore, as the material), at the engine's intake -- the engine component or, if that
    // sits lower, a point a third of the hull aft of the middle at the hull box's mid height. Covered for 0.4 s on end =
    // truly submerged: no push (it snorkels only when the drawn water is over it). Not covered: an engine the game cut is
    // started again (the starter every 0.5 s) the moment the driver asks for thrust (pedal, or W/S for the local driver),
    // and pushes meanwhile. A driver who switches the engine off and asks for nothing keeps it off.
    if (!isSub) {
        const double tNow = now_s;
        // r15d (the user: a snorkel model -- the engine cuts only when its air intake is really under the drawn sea; small
        // boats basically never drown): the intake is the hull box's top at its aft third ([Boats.<class>] IntakeShare, the
        // share of the half height over the box's middle, 0.9), and it must stay covered SnorkelSeconds (1.0) on end.
        Vec ip = world(h.c.x - h.e.x * 0.6, h.c.y, h.c.z + h.e.z * classNum(classOf(v), L"IntakeShare", 0.9));
        if (oEngComp >= 0 && fCompLoc) if (uintptr_t ec = get<uintptr_t>(v + oEngComp)) { const Vec e = vec(ec, fCompLoc); if (e.z > ip.z) ip = e; }
        const bool wetNow = sea::base && sea::surface(ip.x, ip.y, sea::base) > ip.z;
        br.coveredSince = wetNow ? (br.coveredSince > 0 ? br.coveredSince : tNow) : 0;
        const bool covered = br.coveredSince > 0 && tNow - br.coveredSince > classNum(classOf(v), L"SnorkelSeconds", 1.0);
        const bool local = v == gLocalPawn;
        const bool wants = mag > 0.05 || (local && (subDrive & 3));
        if (oEngComp >= 0) engineKeepMark(get<uintptr_t>(v + oEngComp), !covered && br.flood <= 0 && sub < 0.98);   // r14: the stall detour's list
        // r5 (20 Dec 2026, 23:08 log, the user: the speedboat "still dies the moment the waves are big"): no submerged rule
        // fired -- each death came with the pedal UP, in gear, on a swell (23:16:16 the trawler idling at 784 rpm, 58% under,
        // intake ~1.3 m over the drawn sea; 23:23:25 the speedboat at 38 km/h, 27% under, 1402 rpm): the engine STALLED. The
        // game's propeller "wheels" meet its FLAT water (its collision sits at the flat sea level, under a crest the hull
        // drops into it in every trough) and drag the revs down through the gearbox below the stall speed, and the game
        // switches the ignition off. r4 only restarted when thrust was asked. Now, read every frame (not the 0.1 s cache):
        // an engine that goes off while in gear, helmed, in the water and with the drawn sea NOT over its intake is
        // started again at once and pushes meanwhile ([Boats] EngineKeepAlive, 1). To switch it off for good, go to neutral
        // first (or leave the seat).
        const bool runNow = fIgnition && oEngComp >= 0 ? engineRunningNow(v) : true;
        if (kKeepAlive && br.wasRunning && !runNow && !br.drowned && helmed && !covered && gearDir(v) != 0 && sub > 0.02 && sub < 0.98 && br.flood <= 0) {
            br.drowned = true; br.drownedAt = tNow; br.starterAt = 0;
            MT_LOG("boat %s: the engine stalled in gear on the water (%.0f%% under, intake %.0f cm over the drawn sea, the game's flat sea over its engine) -- kept running",
                   objName(classOf(v)).c_str(), 100 * sub, ip.z - sea::surface(ip.x, ip.y, sea::base));
        }
        br.wasRunning = runNow;
        // r11 (21 Dec 2026, 13:11 log: the stalls left now are REAL stalls): at full throttle, in gear, 35-50 km/h, the revs
        // fall steadily over ~3 s -- 4015, 2658, 1547, 631 rpm, off (13:12:59-13:13:02), again 4476 -> 2 (13:13:09-14) -- and
        // come back on the next crest (4929 at 13:13:07), on the swell's period. The game's propeller wheels are braked to a
        // stop whenever the hull rides down below its flat water (the wheel's own water drag), and through the gearbox they
        // drag the engine under its stall speed. The push is this plugin's and needs no drivetrain, so while the revs sag the
        // clutch is held open (MTVehicle.Clutch = 1): the engine runs free, the braked wheel cannot pull it down. Opened under
        // 0.3 of the rev limit with the pedal down (or under 0.15 at all), closed again over 0.55. [Boats] ClutchSlip (1).
        // r13 (21 Dec 2026, 15:23 log, the user: still loses drive in big waves, the fishing boat too -- and r11's slip is
        // janky): the drag is not the flat-sea overlap (no "listed the sea again" any more, the ocean ignores vehicles) and
        // not this plugin's intake rule (no "covered" anywhere; the fishing boat's intake 109-151 cm over the drawn sea).
        // At full throttle in gear the revs follow how deep the hull sits: the fishing boat 15-20% under 3588 rpm, 38-43%
        // under 1515-2548 (15:26:20-43) -- the game's propeller wheels are braked by the water around them, through its
        // own wheel code, and through the gearbox that pulls the engine down. A slip that opened and closed with the revs
        // flapped (15:25:17: open/closed 12 times in a second, the revs unreadable at -1). Now the engine is simply never
        // coupled to those wheels on the water: while helmed, in gear and in the water the clutch stays open, every frame,
        // with no on/off -- the engine revs with the pedal and can never be dragged down; the push (this plugin's, from the
        // pedal) is what drives the boat. [Boats] FreeEngine (1; 0 = the r11 slip if ClutchSlip=1, else coupled).
        // r15: the clutch is opened in the game's own input step (hookEngineClutch); writing MTVehicle.Clutch here never reached it
        if (kFreeEngine && helmed && dir != 0 && sub > 0.02 && oEngComp >= 0) {   // r15d: the anti-stall coupling
            double lim = 0, rpmC = rpmNow(v, &lim);
            if (lim <= 0) { propShare(v); rpmC = rpmNow(v, &lim); }
            double tgt = 0;
            if (br.drowned) tgt = 1;   // cranking: no load on the starter
            else if (lim > 0 && rpmC >= 0) {
                const double lo = classNum(classOf(v), L"IdleShare", kIdleShare) * lim, hi = lo + classNum(classOf(v), L"CouplingBand", 0.2) * lim;
                tgt = (hi - rpmC) / (hi - lo); tgt = tgt < 0 ? 0 : tgt > 1 ? 1 : tgt;
            }
            br.clutch += (tgt - br.clutch) * (dt / 0.3 > 1 ? 1 : dt / 0.3);
            if (br.clutch > 0.01) clutchSet(v, (float)br.clutch);
            br.slipping = false;
        }
        else if (kClutchSlip && oClutch >= 0 && runNow && helmed && dir != 0) {
            double lim = 0, rpm = rpmNow(v, &lim);
            const double share = lim > 0 && rpm >= 0 ? rpm / lim : 1;
            if (!br.slipping && ((share < 0.3 && mag > 0.1) || share < 0.15)) { br.slipping = true; MT_LOG("boat %s: revs down to %.0f/%.0f in gear on the water -- the clutch opens", objName(classOf(v)).c_str(), rpm, lim); }
            else if (br.slipping && share > 0.55) { br.slipping = false; MT_LOG("boat %s: revs back at %.0f -- the clutch closes", objName(classOf(v)).c_str(), rpm); }
        } else br.slipping = false;
        if (br.slipping) { float one = 1; wr(v + oClutch, &one, 4); }
        // r15 (21 Dec 2026, 19:18 log: the trawler "on" at 0/1600 rpm for its whole drive): the starter was let go the frame
        // the ignition read on, before the crank had turned; with the stall patched the engine then stayed "on" with a dead
        // crank for good (the speedboat too, 19:20:08, after braking in gear). The starter is now held until the crank
        // reaches crankRpm, and an engine whose ignition is on but whose crank has stopped is cranked again.
        const double crank = runNow ? crankRpm(v) : 0;
        double rpmLim = 0;
        const double rpm = runNow ? rpmNow(v, &rpmLim) : 0;
        const bool cranked = !runNow || rpm < 0 || rpm >= crank;
        if (runNow && !cranked && !br.drowned && helmed && !covered && sub > 0.02 && sub < 0.98 && br.flood <= 0 && rpm < 0.5 * crank) {
            if (br.deadSince <= 0) br.deadSince = tNow;
            else if (tNow - br.deadSince > 0.5) {
                br.drowned = true; br.drownedAt = tNow; br.starterAt = 0; br.deadSince = 0;
                MT_LOG("boat %s: ignition on but the crank stopped (%.0f rpm, needs %.0f) -- cranking it", objName(classOf(v)).c_str(), rpm, crank);
            }
        } else br.deadSince = 0;
        if (runNow && (cranked || !br.drowned)) {
            br.engOnAt = tNow;
            if (br.drowned) { br.drowned = false; engineStarter(v, false); MT_LOG("boat %s: the engine runs again (%.0f rpm)", objName(classOf(v)).c_str(), rpm); }
        } else if (runNow) {
            br.engOnAt = tNow;   // cranking: the starter (below) stays on until the crank is up
        } else if (!br.drowned && fIgnition && oEngComp >= 0 && helmed && wants && !covered && sub > 0.02 && sub < 0.98 && br.flood <= 0) {
            br.drowned = true; br.drownedAt = tNow; br.starterAt = 0;
            MT_LOG("boat %s: engine off in the water (%.0f%% under, intake %.0f cm over the drawn sea) -- thrust asked: starting it", objName(classOf(v)).c_str(),
                   100 * sub, ip.z - sea::surface(ip.x, ip.y, sea::base));
        }
        if (br.drowned && (!helmed || sub >= 0.98 || br.flood > 0 || (tNow - br.drownedAt > 60 && !wants))) {
            br.drowned = false; engineStarter(v, false);
            MT_LOG("boat %s: the engine stays off (%s)", objName(classOf(v)).c_str(), !helmed ? "no driver" : br.flood > 0 ? "flooded" : sub >= 0.98 ? "under the water" : "nothing asked");
        }
        if (br.drowned) {
            engOn = !covered;
            if (local && mag < 0.05 && (subDrive & 3)) mag = 1.0;   // the game zeroed the pedal: the keys
            if (!covered && tNow - br.starterAt > 0.5) { br.starterAt = tNow; engineStarter(v, true); }
            if (!covered) crankMark(v);   // r15b: held every frame through the game's starter-key read (hookStarterKey)
        }
        if (covered && !engineRunning(v)) engOn = false;   // the drawn sea over the intake: it snorkels
        if (local) engDiag(v, br.drowned, crank);
        if (!engOn) mag = 0;
    }
    // tug2 r3 (the user: the tug's throttle response is snappy): a heavy hull's screw and engine take time to come up to
    // power -- the push follows the pedal with a time constant of 0.3 s + 3 s x size (tug ~1.2 s, the 145 m ships ~3.3 s,
    // small boats as before); [Boats.<class>] ThrottleLag overrides (s).
    const double lag = classNum(classOf(v), L"ThrottleLag", 0.3 + 3 * sizeK);
    br.inEase += (dir * mag - br.inEase) * (1 - exp(-dt / (lag > 0.01 ? lag : 0.01)));
    if (fabs(br.inEase) < 1e-4 && mag == 0) br.inEase = 0;
    double input = lag > 0.05 ? br.inEase : dir * mag;
    double push = input * kThrust * propFactor(v) * m0 * g * w * engK;  // the engine does not grow with the load; engK: its power over the factory engine's
    {   // 21 Nov 2026 (user: the tanker reached 50 km/h in no time, the sub 46 underwater): [Boats.<class>] TopKmh, the push
        // fades over the last 15% to that speed through the water, in the way it pushes. 23 Dec: it is the STOCK top speed,
        // and moves with the engine (x sqrt(k), as the drag above it), so a stronger engine is not held at the stock figure
        double top = classNum(classOf(v), L"TopKmh", 0) / 0.036 * topK(engK, pExp);
        if (top > 0 && input * vf > 0) { double k = (top - fabs(vf)) / (0.15 * top); push *= k < 0 ? 0 : k > 1 ? 1 : k; }
    }
    // Where the push goes in. By default it is at the stern, below the hull's centre line, so a
    // light hull with one outboard pitches with every push and rocks like a shaking propeller
    // (2026-11-16). [Boats.<class>] ThrustAtCentre=1 puts it at the centre of mass instead, where
    // there is no moment at all -- it changes how the boat surges, so it is off unless asked for.
    // tug2 (24 Dec 2026, the user: a tug with a 13,000 hp engine, floored, "tilts back far too much" and pulls to one side):
    // the stern point sits on the box's centre line, below the mass centre. Sideways it is now put in line with the mass
    // centre (along the hull's right), so the push never yaws or rolls the hull -- a heeled hull (prop roll, a turn) swung
    // the low point sideways and the push turned it, x engK. And only the factory engine's share pushes at the stern: the
    // extra of a stronger engine (push x (1 - 1/engK)) goes in at the mass centre, so the bow-up moment, the squat the hull
    // was tuned for, does not grow 5-fold with the engine. ThrustAtCentre=1 still puts all of it there.
    Vec at = stern + r * dot(com + stern * -1, r);
    if (classNum(classOf(v), L"ThrustAtCentre", 0) > 0) at = com;
    push *= propWet;
    if (push != 0) push *= anchor::engineShare(v, vel, loc, f, r, u, f * (push > 0 ? 1.0 : -1.0));   // 27 Dec 2026: at anchor the engine cannot leave the chain's circle
    // tug2 r7 (25 Dec 2026, the user: a propeller coming out of the water as the stern lifts in waves should throw much
    // more foam/spray as it breaks the surface): a turning screw (in gear, pedal down, engine on) within 40 cm of the drawn
    // surface, up to 80 cm clear of it, thrashes the water: the game's water spray at the screw (every 0.12 s, size by the
    // pedal, how close to breaking it is and the hull's size) and a foam ring there every 0.5 s. Only near a player.
    if (dir != 0 && mag > 0.15 && engOn && propDepth < 40 && propDepth > -80 && br.nearM < kNearM && !isSub) {
        const double e = propDepth > 0 ? (40 - propDepth) / 40 : propDepth > -40 ? 1.0 : (80 + propDepth) / 40;   // 0..1, full from the surface to 40 cm out
        const double hullK = (std::max)(0.5, (std::min)(1.0, h.e.x / 1500));
        const double k = (std::min)(1.0, mag * e * hullK * 1.2);
        propThrash(br.propSprayAt, br.propFoamAt, propAt, r, h.e.y, k);
    }
    if (!kPropulsion) return;   // [Boats] Propulsion=0: thrust, squat, prop roll, turn bank and rudder are the game's
    br.pushA = m > 0 ? fabs(push) / m : 0;   // the contact clip allows what our own push adds
    if (push != 0) {
        const double extra = engK > 1 ? push * (1 - 1 / engK) : 0;
        impulse(root, f * (push - extra), at);
        if (extra != 0) impulse(root, f * extra, com);
    }
    // Squat: a pitch push, bow up, under throttle. Rate = Squat x the boat's thrust (in g) x the pedal x a speed share,
    // shrunk for heavy hulls; the hull's buoyancy springs it back, so the bow settles at an angle rather than flipping.
    // Speedboat (0.69 g, 1 t): ~5 deg at speed; tug ~2; a 6000 t ship well under 1. Propeller roll: the same, a fifth of
    // it, about the fore-aft axis -- a lean to starboard going ahead, to port astern.
    if (fAngImp && fade > 0 && mag > 0.01 && propWet > 0 && dir != 0) {   // 28 Nov: no squat in neutral (no thrust, no prop wash)
        double sq = classNum(classOf(v), L"Squat", kSquat), pr = classNum(classOf(v), L"PropRoll", kPropRoll);
        double heavy = 1.0 / sqrt(1.0 + m0 / 20000.0);
        double sqShare = 0.4 + 0.6 * (fabs(vf) / 1500 < 1 ? fabs(vf) / 1500 : 1);
        double base = kThrust * propFactor(v) * mag * heavy * w * dt;
        Vec dv = r * (-sq * base * sqShare * (dir < 0 ? 0.5 : 1.0)) + f * (-pr * base * dir);   // -r: bow up; -f: lean to starboard
        if (dv.x || dv.y || dv.z) {
            unsigned char q[0x40] = {0};
            memcpy(q, &dv, 24);
            q[32] = 1;
            angImpulse(root, q);
        }
    }
    // 21 Nov 2026 (user: "why can a boat turn with no speed?"): the rudder bites only on water flowing past it -- the
    // propeller's wash (throttle) or the boat's own way. Standing still with no throttle it does nothing.
    // 28 Nov 2026 (the user: a ship still turns in neutral): the pedal only washes the rudder in gear -- in neutral the
    // screw does not turn, so only the hull's own way through the water steers, and standing still it does not turn at all
    double bite = ((dir != 0 ? mag * sqrt(engK > 1 ? engK : 1.0) / sqrt(turnInertia) : 0.0) + fabs(vf) / 1500) * propWet;   // r2: the wash only from a turning screw; r7: less on a big ship; tug2: more from a stronger screw (x sqrt engK)
    // TurnBank ([Boats.<class>] degrees, 0 = off; 26 Nov 2026, the user: the speedboat has too little tilt): a planing
    // hull leans INTO its turn. The bank aimed at grows with the turn rate (full at 0.6 rad/s) and the speed share, and is
    // eased in at BankRate against the hull's own righting, like the submarine's planes.
    if (double bank = classNum(classOf(v), L"TurnBank", 0); bank > 0 && fAngImp && fade > 0 && fAngVel) {
        unsigned char q[0x40] = {0};
        api->process_event(root, fAngVel, q);
        Vec om; memcpy(&om, q + 8, 24);
        double turn = om.z / 0.6; turn = turn < -1 ? -1 : turn > 1 ? 1 : turn;
        double want = bank * turn * speedShare * 3.14159265358979 / 180;   // + = starboard down, into a right turn (om.z > 0)
        double fl = sqrt(f.x * f.x + f.y * f.y);
        if (fl > 1e-3) {
            Vec rh{-f.y / fl, f.x / fl, 0};                                  // the level right, fore-and-aft axis turned out
            Vec d = Vec{0, 0, cos(want)} + rh * sin(want);                   // the up the hull should have: its mast leans to the low side
            Vec ax{u.y * d.z - u.z * d.y, u.z * d.x - u.x * d.z, u.x * d.y - u.y * d.x};
            double ar = dot(ax, f);                                          // roll only: pitch is Squat's
            Vec dv = f * (ar * classNum(classOf(v), L"BankRate", 4) * w * dt);
            memset(q, 0, sizeof q); memcpy(q, &dv, 24); q[32] = 1;
            angImpulse(root, q);
        }
    }
    // The rudder's bite reverses with the gear: in reverse the propeller's wash runs over the rudder the
    // other way, so steering left turns the bow to the RIGHT -- as it should (the user, 2026-11-18: "when
    // I'm steering left and going into reverse, my front of the boat goes to the left. Instead of going to
    // the right. This is definitely reversed").
    double rudderSign = dir < 0 ? -1.0 : 1.0;
    // tug2 r3: the rudder's side push 70% of the way up to the mass centre's height too (mild lean), still at the stern (the turn)
    if (st != 0) impulse(root, r * (-st * rudderSign * kRudder * m0 * g * wTurn * bite / (turnInertia * sqrt(turnInertia))), stern + u * (dot(com + stern * -1, u) * 0.7));
}

// Launch point: Ctrl+Shift+F<Hotkey> saves where the vehicle you drive is (once, afloat in a harbour), Ctrl+Alt+F<Hotkey>
// puts the vehicle you drive there, 3 m up, facing the saved way, still, and in boat mode -- how a boat that spawns on
// land at a dealer gets to the sea.
// No beeps (the user, 2026-11-17: "remove the beeps for like boats and shit like that"): the log says what happened.
// Launch points, one per harbour: [BoatLaunchPoints] P1..P20 = x,y,z,yaw. Saving within 300 m of a saved point moves
// that one, anywhere else adds one; Ctrl+Alt and a summon use the point nearest to where the vehicle (or the player)
// is. The older single LaunchX/Y/Z/Yaw is taken over as P1.
struct LPoint { Vec at; double yaw; };
static std::wstring rawIni(const wchar_t* sec, const wchar_t* key) {
    wchar_t b[160] = {0};
    GetPrivateProfileStringW(sec, key, L"", b, 160, iniPath(INI).c_str());
    return b;
}
static std::vector<LPoint> points() {
    std::vector<LPoint> out;
    for (int i = 1; i <= 20; i++) {
        wchar_t k[8]; swprintf_s(k, L"P%d", i);
        std::wstring v = rawIni(L"BoatLaunchPoints", k);
        LPoint p{};
        if (!v.empty() && swscanf_s(v.c_str(), L"%lf,%lf,%lf,%lf", &p.at.x, &p.at.y, &p.at.z, &p.yaw) == 4) out.push_back(p);
    }
    if (out.empty()) {
        std::wstring x = rawIni(L"Boats", L"LaunchX"), y = rawIni(L"Boats", L"LaunchY"), z = rawIni(L"Boats", L"LaunchZ"), w = rawIni(L"Boats", L"LaunchYaw");
        if (!x.empty() && !y.empty() && _wtof(x.c_str()) != 0) out.push_back({{_wtof(x.c_str()), _wtof(y.c_str()), _wtof(z.c_str())}, _wtof(w.c_str())});
    }
    return out;
}
static void savePoints(const std::vector<LPoint>& ps) {
    for (int i = 1; i <= 20; i++) {
        wchar_t k[8], v[128]; swprintf_s(k, L"P%d", i);
        if (i <= (int)ps.size()) swprintf_s(v, L"%.0f,%.0f,%.0f,%.0f", ps[i - 1].at.x, ps[i - 1].at.y, ps[i - 1].at.z, ps[i - 1].yaw);
        else v[0] = 0;
        if (v[0] || !rawIni(L"BoatLaunchPoints", k).empty()) iniSet(INI, L"BoatLaunchPoints", k, v, true);
    }
}
static double dist2(Vec a, Vec b) { return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y); }
static bool nearestPoint(Vec from, LPoint& out) {
    auto ps = points();
    if (ps.empty()) return false;
    out = ps[0];
    for (auto& p : ps) if (dist2(p.at, from) < dist2(out.at, from)) out = p;
    return true;
}

// The height a boat floats at (25 Nov 2026, the ship-stairs agent's measurement): the row's own relation -- the
// waterline in the boat's frame is wl = hull zmin + (zmax - zmin)/Buoyancy -- and the origin sits at sea - wl. The
// old placement (the launch point + 3 m, then the hull's own centre z) put the big ships 10-19 m too low: their origin
// is high up (the tower), so the hull's centre offset sank them under the sea, stern stairs under the hull and the bow
// in the sea floor. The float model itself lifts a boat to zmin + h/(Buoyancy x the scales), so the same relation is
// used here: the boat starts where it would float, not where the point is.
static double floatZ(uintptr_t cls, const Tune& T) {
    if (!T.hull || T.buoy <= 0.01) return 0;
    const double h = T.hi.z - T.lo.z;
    // the float model's own equilibrium (25 Nov 2026): the waterline in the boat's frame is zmin + height/(Buoyancy x
    // the scales) -- the same fraction the row's waterline stands for (the tug: 52% under, the row: 54%) -- and the
    // origin sits at sea - that. The boat starts where it would float, not where the point is.
    const double k = T.buoy * kBuoyScale * T.scale;
    if (h <= 1 || k <= 0.01) return 0;
    const double wl = T.lo.z + h / k;                  // the waterline in the boat's frame
    return (sea::base ? sea::base : -22374) - wl;      // so the origin floats that far over the sea
}
static void launch(uintptr_t v, bool save) {
    Vec here = vec(v, fLoc);
    if (save) {
        Vec rot = vec(v, fRot);
        auto ps = points();
        size_t i = 0;
        while (i < ps.size() && dist2(ps[i].at, here) > 30000.0 * 30000.0) i++;
        if (i == ps.size()) {
            if (ps.size() >= 20) { MT_LOG("launch points: 20 saved already"); return; }
            ps.push_back({});
        }
        ps[i] = {here, rot.y};
        savePoints(ps);
        MT_LOG("launch point %zu of %zu saved: %.0f %.0f %.0f, yaw %.0f", i + 1, ps.size(), here.x, here.y, here.z, rot.y);
        return;
    }
    LPoint lp;
    if (!nearestPoint(here, lp)) { MT_LOG("launch: no launch point saved yet (Ctrl+Shift+F8 afloat in a harbour)"); return; }
    Tune T = tuneFor(classOf(v));
    Vec to = lp.at;
    // 25 Nov 2026: the height it floats at, not the point's height (the big ships' origin is high up, so the old
    // "+3 m and the hull's centre" put them 10-19 m too low).
    const double fz = floatZ(classOf(v), T);
    to.z = fz != 0 ? fz : lp.at.z + 300;
    // The hull, not the origin: the ship's actor origin sits in its tower (2026-11-15), so teleporting the origin to
    // the point would put the hull 55 m away. The offset is the hull's own centre in the boat's frame, turned by the
    // saved heading.
    if (T.hull) {
        Vec c = (T.lo + T.hi) * 0.5;
        double a = lp.yaw * 3.14159265358979 / 180.0, cs = cos(a), sn = sin(a);
        to.x += c.x * cs - c.y * sn;
        to.y += c.x * sn + c.y * cs;
    }
    unsigned char p[0x40] = {0};
    Vec rot{0, lp.yaw, 0};
    memcpy(p, &to, 24); memcpy(p + 24, &rot, 24);
    (nanguard::okD("teleport", (const double*)p, 6) ? api->process_event(v, fTeleport, p) : 0);
    uintptr_t root = 0;
    api->process_event(v, fRoot, &root);
    if (root && fSetVel && api->is_a(classOf(root), cPrim)) { unsigned char q[0x30] = {0}; api->process_event(root, fSetVel, q); }
    marked[v] = get<int>(v + L().obj_index, -1);
    MT_LOG("launch: %s to %.0f %.0f %.0f (%s)", objName(classOf(v)).c_str(), to.x, to.y, to.z, p[48] ? "ok" : "the game refused");
}

// Summoning a boat (2026-11-11: the 26 m Harbor Tug never found room near the player -- "seat already occupied" at
// every spot): the spawn request carries where; for a vehicle whose key names a boat it is moved to the launch point,
// 3 m above the water, facing the saved way. MotorTownPlayerController.ServerSpawnVehicle(MTVehicleSpawnParams).
static int oSpKey = -1, oSpLoc = -1, oSpRot = -1;
static volatile DWORD armedUntil;  // Ctrl+Alt+F<Hotkey> on foot (2026-11-11: the tug's summon never reached ServerSpawnVehicle)
static bool takeArmed() {
    DWORD a = armedUntil;
    if (!a || (int)(a - GetTickCount()) < 0) return false;
    armedUntil = 0;
    return true;
}
// ClientSpawnVehicle(VehicleId, Location, Rotation, Cost, RequesterCharacterId): the other half of a summon
// 23 Dec 2026 (0.7.21, the first time this fires): the parameters were read at fixed +0/+8/+32. They are looked up on the
// UFunction now, and the sizes checked from the gaps (an int64 id, then FVector and FRotator of doubles); anything else and
// the watcher does nothing at all for that function.
static int onClientSpawn(uintptr_t, uintptr_t func, void* parms, void*) {
    static uintptr_t lf; static int oId = -1, oLoc = -1, oRot = -1;
    if (func != lf) {
        lf = func;
        const int id = off(func, "VehicleId"), loc = off(func, "Location"), rot = off(func, "Rotation"), cost = off(func, "Cost");
        const bool ok = id >= 0 && loc >= id + 8 && rot == loc + 24 && cost >= rot + 24;
        oId = ok ? id : -1; oLoc = ok ? loc : -1; oRot = ok ? rot : -1;
        MT_LOG("ClientSpawnVehicle: VehicleId +%d, Location +%d, Rotation +%d, Cost +%d -- %s", id, loc, rot, cost,
               ok ? "layout ok" : "UNEXPECTED layout, summons and flood clearing left alone");
    }
    if (oId < 0) return 0;
    unsigned char* P = (unsigned char*)parms;
    Vec at; memcpy(&at, P + oLoc, 24);
    bool armed = takeArmed();
    if (loggingOn()) MT_LOG("client spawn request vehicle %lld at %.0f %.0f %.0f%s", *(long long*)(P + oId), at.x, at.y, at.z, armed ? " (armed)" : "");
    // A spawn or summon is a fresh boat (the user, 2026-11-13: a spawned boat went straight to the bottom -- it was
    // still marked flooded from sinking earlier). Its flooding is cleared, as if pulled out of the water.
    if (long long id = *(long long*)(P + oId); id > 0 && !iniGet(INI, L"Flooded", std::to_wstring(id).c_str()).empty()) {
        iniSet(INI, L"Flooded", std::to_wstring(id).c_str(), L"", true);
        MT_LOG("vehicle %lld spawned again: its flooding is cleared", id);
    }
    if (long long id = *(long long*)(P + oId); id > 0 && oNetVehId >= 0)  // the same boat moved rather than respawned
        for (auto& [k, br] : runs)
            if (get<long long>(k + oNetVehId) == id && br.flood > 0) { br.flood = 0; br.floodSaved = false; br.capsizedSince = 0; br.outSince = 0; }
    if (!armed) return 0;
    LPoint lp;
    if (!nearestPoint(at, lp)) { MT_LOG("summon armed, but no launch point saved"); return 0; }
    Vec to = lp.at; to.z += 300;
    Vec rot{0, lp.yaw, 0};
    memcpy(P + oLoc, &to, 24); memcpy(P + oRot, &rot, 24);
    MT_LOG("summon moved to the launch point %.0f %.0f %.0f", to.x, to.y, to.z);
    return 0;
}
// What is in the way of a spawn (25 Nov 2026, the user: "the big ships still fail with 'failed to spawn' while the
// dealer's preview is fine -- the game refuses the player's copy"): the vehicles around the spawn point, their class
// and their distance, and which of them is the dealer's own stock -- the copy the seller shows, which stands on the
// very slot the bought copy has to appear in.
static void logNear(Vec at, const char* what) {
    int n = api->num_objects(), said = 0;
    for (int i = 0; i < n && said < 24; i++) {
        uintptr_t o = api->object(i);
        if (!o || isCDO(o) || !api->is_a(classOf(o), cVeh)) continue;
        Vec p = vec(o, fLoc);
        double d = sqrt((p.x - at.x) * (p.x - at.x) + (p.y - at.y) * (p.y - at.y) + (p.z - at.z) * (p.z - at.z));
        if (d > 30000) continue;
        bool stock = oSeller >= 0 && get<uintptr_t>(o + oSeller);
        said++;
        MT_LOG("%s at %.0f %.0f %.0f: %s, %.0f m away%s", what, at.x, at.y, at.z, objName(classOf(o)).c_str(), d / 100,
               stock ? " -- the dealer's own stock" : "");
    }
    if (!said) MT_LOG("%s at %.0f %.0f %.0f: no vehicle within 300 m", what, at.x, at.y, at.z);
}
// "Failed to load" on summoning an owned ship (26 Nov 2026): the game's spawn-params check (the one both
// ServerSpawnVehicle and ServerChangeVehicle run, exe 0x56a9ce0) refuses any OwnerSetting.LevelRequirementsToDrive
// entry over 1000 ("LevelRequirement=%d") and shows the Error/FailedToLoad text. The big ships (2000) and coasters
// (2050/2500) were bought with their row's level, so every summon of them failed; the tug/yacht (500) passed. The rows
// are capped at 1000 now (build_vehicles._level_args); this clamps the copies already owned, in the request itself.
// 26 Nov 17:38 test: no "capped" line at all, so this now says, once per summon request, what reached it (key and
// levels) and what the game's own check makes of it -- the check (exe 0x56a9ce0, bool(params, FString* why)) is
// called here on the request as it will be checked, and its reason is logged. Only if the code there is still that
// function's start (a game update moves it).
using ValidFn = bool (*)(void*, void*);
static ValidFn validTramp;   // the spawn check's own start, once hookValidator() detoured it
static void capLevels(unsigned char* sp, const char* via) {
    static int oOwn = -2, oLv = -1, oKey = -1;
    if (oOwn == -2) {
        uintptr_t st = api->find_object("ScriptStruct", "MTVehicleSpawnParams", "/Script/MotorTown"),
                  os = api->find_object("ScriptStruct", "MTVehicleOwnerSetting", "/Script/MotorTown");
        oOwn = st ? off(st, "OwnerSetting") : -1;
        oLv = os ? off(os, "LevelRequirementsToDrive") : -1;
        oKey = st ? off(st, "VehicleKey") : -1;
        if (oOwn < 0 || oLv < 0) MT_LOG("spawn levels: OwnerSetting/LevelRequirementsToDrive not found -- not capped");
    }
    if (oOwn < 0 || oLv < 0) return;
    // 23 Dec 2026: with the spawn check detoured (validTramp), validDetour clamps and logs refusals on the game's own call;
    // here only the request is logged, so nothing is clamped or checked twice.
    const bool own = !validTramp;
    unsigned char* arr = sp + oOwn + oLv;
    int32_t* data = *(int32_t**)arr;
    int n = *(int*)(arr + 8);
    std::string lv;
    for (int i = 0; data && i < n && i < 16; i++) {
        int v = get<int32_t>((uintptr_t)(data + i));
        lv += (i ? "," : "") + std::to_string(v);
        if (v > 1000 && own) {
            int c = 1000;
            api->write((uintptr_t)(data + i), &c, 4);
            MT_LOG("spawn levels: level %d (skill %d) over the game's 1000 limit -- capped, or the spawn fails to load", v, i);
        }
    }
    std::string key = oKey >= 0 ? name(*(uint32_t*)(sp + oKey)) : "?";
    std::string why = "checked by the detour on the game's own call";
    uintptr_t fn = own ? spawnCheckFn() : 0;
    if (!own) {
    } else if (fn) {
        struct { wchar_t* d; int n, m; } out = {nullptr, 0, 0};   // the reason leaks (a few bytes, once per summon)
        bool ok = ((bool (*)(void*, void*))fn)(sp, &out);
        why = ok ? "passes" : "REFUSES";
        if (!ok && out.d) { why += ": "; for (int i = 0; i < out.n && out.d[i] && i < 300; i++) why += (char)out.d[i]; }
    } else why = "not asked (the game's code moved)";
    MT_LOG("spawn request via %s: %s, levels [%s] (n %d), the game's spawn check %s", via, key.c_str(), lv.c_str(), n, why.c_str());
    static const int oAt = [] { uintptr_t st = api->find_object("ScriptStruct", "MTVehicleSpawnParams", "/Script/MotorTown"); return st ? off(st, "Location") : -1; }();
    if (oAt >= 0) { const double* at = (const double*)(sp + oAt); MT_LOG("spawn request: at %.0f %.0f %.0f", at[0], at[1], at[2]); }   // 26 Dec: where a "Space already occupied" was
}
// 26 Nov 22:55 test, why nothing above ever logged: the loader's ProcessEvent hook swaps the vtable slots that point at
// UObject::ProcessEvent (exe 0x19cf6f0, 4153 slots), but every actor class -- the player controller among them -- has
// AActor::ProcessEvent there (exe 0x39bf4f0), which calls UObject's directly. So no RPC of the player controller is ever
// seen (ServerChangeVehicle, ServerSpawnVehicle, ClientShowErrorMessage: never once in any log), and capLevels never
// ran. The owned ships still carry the level they were bought with (2000-2500), and the spawn check (exe 0x56a9ce0,
// "cmp r8d, 1000; ja" at +0x4c3) refuses them with Error/FailedToLoad. So the check itself is detoured: each
// OwnerSetting.LevelRequirementsToDrive entry over 1000 is clamped in the params before the game checks them (the spawned
// vehicle then keeps 1000, so the save heals), and any refusal is logged with the game's own reason.
static bool validDetour(void* sp, void* why) {
    static int oOwn = -2, oLv = -1;
    if (oOwn == -2) {
        uintptr_t st = api->find_object("ScriptStruct", "MTVehicleSpawnParams", "/Script/MotorTown"),
                  os = api->find_object("ScriptStruct", "MTVehicleOwnerSetting", "/Script/MotorTown");
        oOwn = st ? off(st, "OwnerSetting") : -1;
        oLv = os ? off(os, "LevelRequirementsToDrive") : -1;
    }
    if (sp && oOwn >= 0 && oLv >= 0) {
        unsigned char* arr = (unsigned char*)sp + oOwn + oLv;
        int32_t* data = *(int32_t**)arr;
        int n = *(int*)(arr + 8);
        for (int i = 0; data && i < n && i < 16; i++)
            if (data[i] > 1000) { MT_LOG("spawn check: level %d (skill %d) over the game's 1000 limit -- clamped to 1000", data[i], i); data[i] = 1000; }
    }
    {   // 27 Nov 2026 round 6 (the Parts-menu leak on the big ships): how often the check runs, and for how many cargo
        // spaces (+0x1e8, the count the lifted 64 limit compared). Statically its only callers are the spawn RPCs
        // (ServerSpawnVehicle, ServerChangeVehicle, ServerSpawnDrivingModeVehicles): this line says if a screen calls it too.
        static DWORD at; static int calls, most;
        calls++;
        if (sp) most = (std::max)(most, get<int>((uintptr_t)sp + 0x1e8));
        const DWORD now = GetTickCount();
        if (now - at >= 1000) { MT_LOG("spawn check: %d call(s) in the last %.1f s, up to %d cargo space(s)", calls, (now - at) / 1000.0, most); at = now; calls = most = 0; }
    }
    bool ok = validTramp(sp, why);
    if (!ok) {
        std::string r;
        struct FS { wchar_t* d; int n, m; };
        if (why) { FS* f = (FS*)why; for (int i = 0; f->d && i < f->n && f->d[i] && i < 300; i++) r += (char)f->d[i]; }
        MT_LOG("spawn check REFUSES a vehicle (the game says Failed to load): %s", r.empty() ? "(no reason given)" : r.c_str());
    }
    return ok;
}
// The Parts-menu hang (27 Nov 2026 round 8). The round 7 stall probe caught the game thread in exe 0x469dbd0, the
// KantanCharts axis-marker builder (the class around it registers /Script/KantanChartsSlate, SKantanCartesianChart):
//     i = ceil(min / step); while ((float)(i * step) < max) { markers.Add(...); i++; }
// with step = Base^Exponent * Multiplier from its rounding struct (ints at +0, +4, +8) and the range two floats. A max
// that is +Inf or NaN, or a step of 0, never ends the loop: the TArray doubles until memory runs out (the 1.6 GB/s, 12 ->
// 43 GB, with the UObject count flat). A Parts-screen chart of one of our ships gets such a range. Here the call is
// passed an empty range instead whenever it would make more than 10,000 markers (a sane axis has about ten), so the
// chart draws no markers on that axis and the screen opens; the inputs are logged so the bad curve can be found.
using MarkFn = void* (*)(void*, void*, float*, int);
static MarkFn markTramp;
static void* markDetour(void* self, void* mk, float* range, int n) {
    const int* m = (const int*)mk;
    const double step = pow((double)m[0], (double)m[1]) * m[2];
    const float lo = range[0], hi = range[1];
    const bool bad = !std::isfinite(lo) || !std::isfinite(hi) || !(step > 0) || !std::isfinite(step) || (hi - lo) / step > 10000;
    if (!bad) return markTramp(self, mk, range, n);
    static int said;
    if (said < 20) { said++; MT_LOG("chart axis: range %g..%g with a marker step %d^%d x %d = %g would never end -- drawn without markers", lo, hi, m[0], m[1], m[2], step); }
    float none[2] = {0, 0};
    return markTramp(self, mk, none, n);
}
// the spawn check (exe 0x56a9ce0 on 1146, 0x56acb90 since 15 Dec): its prologue, and the CargoSpaces cap at +0x109
static bool spawnCheckCap(uintptr_t a) {
    static const unsigned char cs[] = {0x83, 0xBF, 0xE8, 0x01, 0x00, 0x00, 0x40, 0x0F, 0x8F};
    return !memcmp((const void*)(a + 0x109), cs, sizeof cs);
}
static uintptr_t spawnCheckFn() {
    static uintptr_t fn = (uintptr_t)-1;
    if (fn == (uintptr_t)-1) fn = findCode("the spawn check", {0x5c818b0, 0x56acb90, 0x56a9ce0},
                                           {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18, 0x48, 0x89, 0x78, 0x20, 0x55, 0x41, 0x54}, spawnCheckCap);
    return fn;
}
static void hookChartMarkers() {
    static const unsigned char head[] = {0x48, 0x8B, 0xC4, 0x55, 0x53, 0x56, 0x41, 0x55, 0x48, 0x8D, 0x68, 0xC8, 0x48, 0x81, 0xEC, 0x18, 0x01, 0x00, 0x00};
    uintptr_t fn = findCode("the chart axis markers", {0x46a0b40, 0x469dbd0},
                            {0x48, 0x8B, 0xC4, 0x55, 0x53, 0x56, 0x41, 0x55, 0x48, 0x8D, 0x68, 0xC8, 0x48, 0x81, 0xEC, 0x18, 0x01, 0x00, 0x00});
    if (!fn) { MT_LOG("chart axis guard: the game's code moved -- not guarded"); return; }
    unsigned char* t = (unsigned char*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return;
    memcpy(t, head, 12);                                   // mov rax,rsp; push x4; lea rbp,[rax-38h]: position independent
    t[12] = 0xFF; t[13] = 0x25; memset(t + 14, 0, 4);      // jmp [rip+0] -> fn+12 (sub rsp,118h)
    uintptr_t back = fn + 12; memcpy(t + 18, &back, 8);
    markTramp = (MarkFn)t;
    unsigned char p[12] = {0x48, 0xB8};                    // mov rax, detour; jmp rax
    uintptr_t to = (uintptr_t)&markDetour; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0;
    if (api->patch_bytes(fn, p, sizeof p)) MT_LOG("chart axis guard: on (an endless axis in the Parts screen's charts is drawn without markers)");
    else { markTramp = nullptr; MT_LOG("chart axis guard: patch failed"); }
}
static void hookValidator() {
    static const unsigned char head[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89, 0x70, 0x18, 0x48, 0x89, 0x78, 0x20,
                                         0x55, 0x41, 0x54};
    uintptr_t fn = spawnCheckFn();
    if (!fn) { MT_LOG("spawn check: the game's code moved -- levels over 1000 not clamped"); return; }
    unsigned char* t = (unsigned char*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return;
    memcpy(t, head, 15);                                   // mov rax,rsp + three stores through rax: position independent
    t[15] = 0xFF; t[16] = 0x25; memset(t + 17, 0, 4);      // jmp [rip+0] -> fn+15 (push rbp)
    uintptr_t back = fn + 15; memcpy(t + 21, &back, 8);
    validTramp = (ValidFn)t;
    unsigned char p[15] = {0x48, 0xB8};                    // mov rax, detour; jmp rax; nop x3
    uintptr_t to = (uintptr_t)&validDetour; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0; p[12] = p[13] = p[14] = 0x90;
    // 26 Nov 23:15 test: with the levels clamped the check still refused the ships with "ArrayLimit ... CargoSpaces=70 /
    // 330 / 110". The check caps each saved array; CargoSpaces at 64 (cmp [params+0x1e8], 0x40 at +0x109; Cargos 512,
    // fine). The ships carry one cargo space per container slot by design (the container ship 330, boat-cargo-boxes), so
    // that one limit's jump is removed; the check's overall 48 KB size estimate (EstimatedBytes) still bounds the request.
    // shortcut: only where this plugin runs -- a dedicated server without it still refuses these ships.
    static const unsigned char cs[] = {0x83, 0xBF, 0xE8, 0x01, 0x00, 0x00, 0x40, 0x0F, 0x8F};
    unsigned char gc[sizeof cs] = {0};
    static const unsigned char nop6[6] = {0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
    // 23 Dec 2026: only if CargoSpaces' ArrayNum really is +0x1e8 in this build's reflection (1171: yes, by the code's order)
    uintptr_t spst = api->find_object("ScriptStruct", "MTVehicleSpawnParams", "/Script/MotorTown");
    const int ocs = spst ? off(spst, "CargoSpaces") : -1;
    if (ocs + 8 != 0x1e8) MT_LOG("spawn check: CargoSpaces at +%d, not +0x1e0 -- the 64 limit is left alone", ocs);
    else if (api->read(fn + 0x109, gc, sizeof gc) && !memcmp(gc, cs, sizeof cs) && api->patch_bytes(fn + 0x110, nop6, 6))
        MT_LOG("spawn check: the 64 cargo-space limit lifted (ships keep one space per container slot)");
    else MT_LOG("spawn check: the cargo-space limit was not found -- ships with over 64 cargo spaces still fail to load");
    // tug2 r4 (25 Dec 2026, the user: "make sure this ship will not despawn on the next restart"; the 25 Dec 00:01-00:44 logs:
    // "EstimatedBytes=59084>49152 ... Cargos=305" -- the owned container ship with 305 containers refused, gone): the check
    // also sums 16 bytes per array element plus the strings' sizes and refuses over 0xC000 (cmp r8, 0xC000; jle at +0xc12 on
    // 1171). Its only callers are the SERVER implementations of the spawn RPCs (ServerSpawnVehicle 0x5cc81b0,
    // ServerChangeVehicle(Delegated) 0x5cd54ad via 0x5c4fde0 "Rejected invalid %s payload", ServerSpawnDrivingModeVehicles
    // 0x5cc6300, and 0x5cc7e30): it runs on a payload that has already arrived (or that the server built itself from its own
    // save for an owned vehicle), never before a client sends. So it is a sanity bound, ~3/4 of UE's 64 KB
    // net.MaxConstructedPartialBunchSizeBytes, not a save or packet format: the world save stores vehicles in its own
    // serializer (the ship WAS saved with 305 cargos). Raised to 0x40000 (256 KB), still a bound against garbage. A remote
    // client asking for such a ship over the network sends the same payload it always did: if UE's own 64 KB bunch limit
    // is ever exceeded, the server's net driver closes that client's connection before this check runs, with or without it.
    {
        static const unsigned char eb[] = {0x49, 0x81, 0xF8, 0x00, 0xC0, 0x00, 0x00, 0x0F, 0x8E};   // cmp r8, 0xC000; jle
        uintptr_t at = 0;
        for (int i = 0; i < 0x1400 && !at; i++) { unsigned char b[sizeof eb]; if (api->read(fn + i, b, sizeof b) && !memcmp(b, eb, sizeof eb)) at = fn + i; }
        static const unsigned char big[4] = {0x00, 0x00, 0x04, 0x00};   // 0x00040000
        if (at && api->patch_bytes(at + 3, big, 4)) MT_LOG("spawn check: the 48 KB payload estimate limit raised to 256 KB (at +0x%x) -- ships full of cargo load again", (unsigned)(at - fn));
        else MT_LOG("spawn check: the 48 KB payload estimate limit was not found -- a ship carrying ~300 cargos fails to load");
    }
    if (api->patch_bytes(fn, p, sizeof p)) MT_LOG("spawn check: watched (levels over 1000 clamped, refusals logged)");
    else { validTramp = nullptr; MT_LOG("spawn check: patch failed -- levels over 1000 not clamped"); }
}
static int onChangeVehicle(uintptr_t, uintptr_t, void* parms, void*) {  // the owned-vehicle summon (parking/garage menu)
    static int oP = -2;
    if (oP == -2) {
        uintptr_t f = api->find_object("Function", "ServerChangeVehicle", "MotorTownPlayerController");
        oP = f ? off(f, "SpawnParams") : -1;
        if (oP < 0) MT_LOG("ServerChangeVehicle: SpawnParams not found -- not read");
    }
    if (oP < 0) return 0;
    capLevels((unsigned char*)parms + oP, "ServerChangeVehicle");
    return 0;
}
// 26 Nov 19:14 test: no "spawn request" line at all -- the owned summon never reaches ServerChangeVehicle. The CLIENT
// half (exe 0x5680fb0, native, called from the summon list with the vehicle's key at its 2nd argument) refuses first:
// it looks the key up in the vehicle table (exe 0x5740c40) and shows Error/FailedToLoad when the row is missing; then
// a row-flag check (0x5680640) with a text of its own. Native code is not seen by ProcessEvent, so this detours its
// first 13 bytes (8 pushes) and says, once per summon, the key and what the lookup returns. Only if both functions
// still start with the bytes read from build 1146 (a game update moves them).
using SummonFn = uint64_t (*)(void*, void*, void*, void*, void*, void*, void*, uint64_t);
static uintptr_t summonLookup;   // r15g: the vehicle-table lookup the summon calls (exe 0x5740c40 on 1146, 0x5743fd0 since 15 Dec)
static SummonFn summonTramp;
static uint64_t summonDetour(void* pc, void* key, void* c, void* d, void* e, void* f, void* g, uint64_t h) {
    uintptr_t base = api->module_base();
    std::string k = key ? name(get<uint32_t>((uintptr_t)key)) : "?";
    uintptr_t row = summonLookup ? ((uintptr_t (*)(void*, void*))summonLookup)(pc, key) : 0;
    (void)base;
    uintptr_t gate = pc ? get<uintptr_t>((uintptr_t)pc + 0x2b8) : 0;
    MT_LOG("owned summon %s: vehicle row %s%s%s", k.c_str(), row ? "found" : "MISSING (the game says Failed to load)",
           row && (get<uint8_t>(row + 0x8c) & 8) ? ", row flag 8 set (a second check follows)" : "",
           gate ? ", a pre-summon gate object is set" : "");
    return summonTramp(pc, key, c, d, e, f, g, h);
}
// 26 Nov 20:10 test: the owned-vehicle menu does not go through 0x5680fb0 either. Every game error popup is a Client
// RPC on the player controller (exe 0x53bf070 = ClientShowErrorMessage's stub; Popup/System alike), so they are
// watched by name: each one logs its text, whether it is the game's Error/FailedToLoad text, and the exe frames on
// the stack (exe+RVA), which name the code path that refused. Popups are rare; no per-frame cost.
// 23 Dec 2026 (0.7.21): the FailedToLoad FText copies were 26 fixed 1146 addresses. They are found by their bytes now:
// each is a static initializer "mov [rsp+28h],0Ch; lea rax,L"FailedToLoad"; ... mov [rsp+28h],5; lea rax,L"Error"; ...
// lea rcx,<the FText>; call" (the 1146 exe gives exactly the old 26, build 1171 gives 29). Not found: messages are still
// logged, only without the (Error/FailedToLoad) tag. Read-only either way.
static uintptr_t failedTextAt[64]; static int nFailedAt = -1;   // -1 = not searched yet
static void findFailedTexts() {
    nFailedAt = 0;
    uintptr_t tlo = 0, thi = 0, rlo = 0, rhi = 0;
    if (!textRange(tlo, thi) || !secRange(".rdata", rlo, rhi)) { MT_LOG("game messages: exe sections not found -- no FailedToLoad tag"); return; }
    static const wchar_t key[] = L"FailedToLoad";   // with its NUL
    uintptr_t strs[4]; int ns = 0;
    for (uintptr_t q = rlo; q + sizeof key <= rhi && ns < 4; q += 2) if (!memcmp((const void*)q, key, sizeof key)) strs[ns++] = q;
    static const unsigned char head[] = {0xC7, 0x44, 0x24, 0x28, 0x0C, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x05},
                               err[]  = {0xC7, 0x44, 0x24, 0x28, 0x05, 0x00, 0x00, 0x00, 0x48, 0x8D, 0x05};
    for (const unsigned char* q = (const unsigned char*)tlo; ns && q + 0xA0 < (const unsigned char*)thi && nFailedAt < 64; q++) {
        q = (const unsigned char*)memchr(q, 0xC7, (size_t)((const unsigned char*)thi - 0xA0 - q));
        if (!q) break;
        if (memcmp(q, head, sizeof head)) continue;
        const unsigned char* l = q + 8;   // lea rax,[rip+d]
        const uintptr_t s = (uintptr_t)l + 7 + *(const int*)(l + 3);
        bool isKey = false;
        for (int i = 0; i < ns; i++) isKey |= s == strs[i];
        if (!isKey) continue;
        bool hasErr = false;
        for (int k = 0; k < 0x60 && !hasErr; k++) hasErr = !memcmp(l + k, err, sizeof err);
        if (!hasErr) continue;
        for (int k = 0; k < 0x98; k++)
            if (l[k] == 0x48 && l[k + 1] == 0x8D && l[k + 2] == 0x0D && l[k + 7] == 0xE8) {   // lea rcx,[rip+d]; call
                failedTextAt[nFailedAt++] = (uintptr_t)(l + k) + 7 + *(const int*)(l + k + 3);
                break;
            }
    }
    MT_LOG("game messages: %d FailedToLoad text(s) found by their bytes%s", nFailedAt, nFailedAt ? "" : " -- messages logged without that tag");
}
static uintptr_t failedTextData[64]; static int nFailedText;
static int onGameMessage(uintptr_t, uintptr_t func, void* parms, void*) {
    if (!nFailedText) {   // the per-file copies of the FailedToLoad FText; their ITextData is shared (read once static init is done)
        for (int i = 0; i < nFailedAt; i++) if (uintptr_t v = get<uintptr_t>(failedTextAt[i])) failedTextData[nFailedText++] = v;
        if (!nFailedText) nFailedText = -1;
    }
    // The FText parameter is "Message" in all three (0.7.21 header); looked up per function, never assumed at +0.
    static uintptr_t mf[4]; static int mo[4], nm;
    int oMsg = -1;
    for (int i = 0; i < nm; i++) if (mf[i] == func) oMsg = mo[i];
    if (oMsg == -1 && nm < 4) {
        mf[nm] = func; mo[nm] = off(func, "Message");
        if (mo[nm] < 0) { MT_LOG("game message %s: no Message parameter -- not read", objName(func).c_str()); mo[nm] = -2; }
        oMsg = mo[nm++];
    }
    if (oMsg < 0) return 0;
    const unsigned char* msg = (const unsigned char*)parms + oMsg;
    uintptr_t td = get<uintptr_t>((uintptr_t)msg);
    bool failed = false;
    for (int i = 0; i < nFailedText; i++) if (td && td == failedTextData[i]) failed = true;
    std::string txt;
    static uintptr_t fConv = api->find_object("Function", "Conv_TextToString", "KismetTextLibrary"),
                     cdo = api->find_object("KismetTextLibrary", "Default__KismetTextLibrary", "/Script/Engine");
    if (fConv && cdo) {
        int oIn = off(fConv, "InText"), oRet = off(fConv, "ReturnValue");
        // InText then ReturnValue: the gap is the FText's size (0x10-0x18); anything else and nothing is copied
        if (oIn >= 0 && oRet >= oIn + 0x10 && oRet <= oIn + 0x18 && oRet + 0x10 <= 0x60) {
            alignas(16) unsigned char b[0x60] = {0};
            memcpy(b + oIn, msg, oRet - oIn);
            api->process_event(cdo, fConv, b);
            struct { wchar_t* d; int n, m; } r; memcpy(&r, b + oRet, sizeof r);
            for (int i = 0; r.d && i < r.n && r.d[i] && i < 200; i++) txt += (char)r.d[i];
        }
    }
    void* fr[40] = {0};
    USHORT nf = RtlCaptureStackBackTrace(0, 40, fr, nullptr);
    std::string st;
    uintptr_t tlo = 0, thi = 0, base = api->module_base();
    textRange(tlo, thi);
    for (USHORT i = 0; i < nf; i++) {
        uintptr_t a = (uintptr_t)fr[i];
        if (a >= tlo && a < thi) { char x[24]; sprintf_s(x, " exe+%llx", (unsigned long long)(a - base)); st += x; }
    }
    MT_LOG("game message %s: \"%s\"%s; stack%s", objName(func).c_str(), txt.c_str(), failed ? " (Error/FailedToLoad)" : "", st.c_str());
    return 0;
}
// Strap reach on a boat deck (27 Nov 2026 round 5; rounds 3-4 watched exe 0x56d6550, which is
// ServerLinkCargoMovementOwner -- the "too far" text there is that function's, so nothing ever logged).
// ServerStrapWheel_Implementation is exe 0x56e8580 (wheel rdx, strap point r8 -- a component tagged as one -- strap
// length xmm3). Two 30 m limits refuse past ~32 m on the ferry:
//   a) 0x56e8643: the player's pawn within 3000 cm of the strap point's ACTOR origin (0x56f5f00), else "ServerStrapWheel
//      too far" to the player; the same test on the wheel's car before it is left alone;
//   b) 0x56e86b1: |wheel - strap point origin|^2 <= 9e6 (3000 cm), else a SILENT refusal -- what the user saw.
// Both are patched into the calls below; on a boat (the strap point or its outers) each limit is 8000 cm.
using NearFn = bool (*)(uintptr_t pc, uintptr_t actor, float r);
static NearFn strapNearFn;
static bool strapIsBoat(uintptr_t o) {
    for (int i = 0; o && i < 4; i++, o = outerOf(o)) if (isBoatClass(classOf(o))) return true;
    return false;
}
static int strapSaid;
static bool strapNear(uintptr_t pc, uintptr_t actor, uintptr_t point) {
    const bool boat = strapIsBoat(point) || strapIsBoat(actor);
    const bool ok = strapNearFn(pc, actor, boat ? 8000.0f : 3000.0f);
    if (strapSaid < 400) { strapSaid++; MT_LOG("strap reach: player near %s%s (limit %d m) -> %s", objName(classOf(actor)).c_str(), boat ? " [boat]" : "", boat ? 80 : 30, ok ? "ok" : "TOO FAR (game says so)"); }
    return ok;
}
static int strapFar(uintptr_t point, double d2) {
    const bool boat = strapIsBoat(point);
    const double lim = boat ? 8000.0 : 3000.0;
    const bool refuse = d2 > lim * lim;
    if (strapSaid < 400) {
        strapSaid++;
        MT_LOG("strap reach: wheel %.1f m from the strap point %s (%s)%s, limit %.0f m -> %s", sqrt(d2) / 100, objName(point).c_str(),
               objName(classOf(outerOf(point))).c_str(), boat ? " [boat]" : "", lim / 100,
               refuse ? "refused" : d2 > 9e6 ? "STRAP (lifted for the boat)" : "strap");
    }
    return refuse ? 1 : 0;
}
static const short pA[] = {0xF3, 0x0F, 0x10, 0x15, -1, -1, -1, -1, 0x48, 0x8B, 0xD5, 0x48, 0x8B, 0xCB,
                          0xE8, -1, -1, -1, -1, 0x84, 0xC0, 0x0F, 0x84, -1, -1, -1, -1};
static const short pB[] = {0x66, 0x0F, 0x2F, 0x25, -1, -1, -1, -1, 0x0F, 0x87, -1, -1, -1, -1};
// 0.7.21: A and B are looked for in the function's first 0x200 bytes (each exactly once, B after A)
static uintptr_t strapA, strapB;
static bool strapSpots(uintptr_t f) {
    strapA = strapB = 0; int na = 0, nb = 0;
    for (uintptr_t q = f; q < f + 0x200; q++) {
        if (codeMatch(q, pA, sizeof pA / sizeof pA[0])) { strapA = q; na++; }
        if (codeMatch(q, pB, sizeof pB / sizeof pB[0])) { strapB = q; nb++; }
    }
    return na == 1 && nb == 1 && strapB > strapA;
}
static void patchStrapReach() {
    // r15g: found by its bytes (exe 0x56e8580 on 1146, 0x56eb650 since 15 Dec); the RIP-relative constants and the call /
    // jump targets inside the two patched spots differ per build, so they are wildcards here and read back below
    static const unsigned char origA[sizeof pA / sizeof pA[0]] = {}, origB[sizeof pB / sizeof pB[0]] = {};
    const uintptr_t base = api->module_base();
    // 0.7.21: the function grew 3 bytes before both spots (je rel32 0x24F -> 0x258): strapSpots finds them
    const uintptr_t fn = findCode("ServerStrapWheel", {0x5cca130, 0x56eb650, 0x56e8580}, {0x48, 0x85, 0xD2, 0x0F, 0x84, -1, 0x02, 0x00, 0x00},
                                  [](uintptr_t f) { uintptr_t lo = 0, hi = 0; return textRange(lo, hi) && f + 0x220 < hi && strapSpots(f); });
    if (!fn || !strapSpots(fn)) { MT_LOG("strap reach: the game's code moved -- boat decks keep the game's 30 m"); return; }
    const uintptr_t a = strapA, b = strapB;
    const uintptr_t nearFn = a + 19 + *(const int*)(a + 15), aGo = a + 27, aFar = a + 27 + *(const int*)(a + 23);
    const uintptr_t bGo = b + 14, bOut = b + 14 + *(const int*)(b + 10);
    unsigned char* t = (unsigned char*)VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return;
    strapNearFn = (NearFn)nearFn;
    int n = 0;
    auto put = [&](std::initializer_list<unsigned char> x) { for (auto c : x) t[n++] = c; };
    auto q = [&](uintptr_t v) { memcpy(t + n, &v, 8); n += 8; };
    auto jmpAbs = [&](uintptr_t to) { put({0x48, 0xB8}); q(to); put({0xFF, 0xE0}); };
    // a) rcx = PC (rbx), rdx = the strap point's actor (rbp), r8 = the strap point (rdi); al: near enough
    const uintptr_t stubA = (uintptr_t)t;
    put({0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xD9, 0x48, 0x89, 0xEA, 0x49, 0x89, 0xF8});
    put({0x48, 0xB8}); q((uintptr_t)&strapNear); put({0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x20});
    put({0x84, 0xC0, 0x74, 0x0C}); jmpAbs(aGo);    // near: on to the wheel-distance test
    jmpAbs(aFar);                                    // "ServerStrapWheel too far"
    // b) rcx = the strap point (rdi), xmm1 = the squared distance (xmm4); eax 1: refuse
    const uintptr_t stubB = (uintptr_t)t + n;
    put({0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xF9, 0xF2, 0x0F, 0x10, 0xCC});
    put({0x48, 0xB8}); q((uintptr_t)&strapFar); put({0xFF, 0xD0, 0x48, 0x83, 0xC4, 0x20});
    put({0x85, 0xC0, 0x74, 0x0C}); jmpAbs(bOut);    // refused: out, silently (the game's way)
    jmpAbs(bGo);
    unsigned char pa[sizeof origA], pb[sizeof origB];
    memset(pa, 0x90, sizeof pa); memset(pb, 0x90, sizeof pb);
    pa[0] = pb[0] = 0x48; pa[1] = pb[1] = 0xB8; memcpy(pa + 2, &stubA, 8); memcpy(pb + 2, &stubB, 8);
    pa[10] = pb[10] = 0xFF; pa[11] = pb[11] = 0xE0;
    if (api->patch_bytes(b, pb, sizeof pb) && api->patch_bytes(a, pa, sizeof pa))
        MT_LOG("strap reach: patched ServerStrapWheel (boat decks: 80 m; every strap's distances logged)");
    else MT_LOG("strap reach: patch failed -- boat decks keep the game's 30 m");
}
// r14 (21 Dec 2026): the game's engine stall, at the source. Read from the 15 Dec shipping exe (capstone):
//   exe+0x5a8a230  UMTEngineComponent::SetIgnition(bool): if (bIgnitionOn(+0x2ED) != on) { bIgnitionOn = on; MarkDirty }
//                  -- called with false only from: the driver's ignition key (input flags bit 10, exe+0x5b0989f), a tow
//                  request (Net_VehicleFlags & 0xC, exe+0x5b0d338) and two vehicle reset paths (exe+0x54a7ac3, 0x56ba711).
//   exe+0x5a90f57  inside the engine component's tick (from ~exe+0x5a90d50): CurrentRPM(+0x2F4) = the crank's angular
//                  velocity x k, then
//                      if (!bStarterOn(+0x2EC) && CurrentRPM < 500.0f && bIgnitionOn) { bIgnitionOn = 0; MarkDirty; }
//                  -- THE stall: no water test at all. A boat's crank is dragged under 500 rpm by its propeller "wheels"
//                  (they turn against the game's flat water; the 15:23/16:44 logs: revs falling with the hull's depth,
//                  and with the clutch held open a single frame of a reset crank still read 0 and cut the engine at
//                  2575 rpm on the display, 16:48:24).
// The detour: the 18 bytes there (cmp starter / jne / comiss 500 / jae) jump to a stub that first asks engineKeep(engine):
// a running boat engine this plugin floats, with the drawn sea NOT over its intake, never stalls; everything else -- cars,
// AI, a boat whose intake the drawn wave covers -- runs the original test, rebuilt in the stub. [Boats] NoBoatStall (1).
// 27 Dec 2026 (user: the trawler's rpm needle shakes wildly): the plugin's own screw load on the crank (r15c engineLoad, [Boats]
// PropLoad / PropRpm / WaveLoad / IdleTorque) is gone. It wrote the shaft speed once a frame, 0.7 x MaxTorque / Inertia x dt = 27 rpm
// down on the trawler, 23 on the ships, up to 400 on the tuned small boats, and the game's next step put it back: the gauge flicked
// between the two (log 21:40: 1420 / 1452). It was off by default since r15d, but the installed ini still said 0.7. The governor
// (hookEngineGovernor) alone settles an engine; the idle revs are the game's own, the same with and without it.
// r15d (the user: ships far off are not drawn, so a ship that still floats there cannot be seen): every primitive component
// of a boat gets a cull distance for its size -- [Boats] DrawPerMeter (60) m of distance per metre of hull, between
// DrawMinMeters (800) and DrawMaxMeters (8000): the speedboat 800 m, the trawler ~2.5 km, the big ships 8 km. Set once a
// boat, again every 15 s (the vehicle LOD re-registers components). DrawPerMeter=0 = the game's own.
static void boatDrawDistance(uintptr_t v, double lenCm) {
    static uintptr_t fCull = api->find_object("Function", "SetCullDistance", "PrimitiveComponent");
    static int pCull = fCull ? off(fCull, "NewCullDistance") : -1;
    static std::unordered_map<uintptr_t, double> at;
    if (kDrawPerM <= 0 || !fCull || pCull < 0 || !fCompsByClass || !cPrim || lenCm <= 0) return;
    double& t = at[v];
    if (t > 0 && now_s - t < 15 && now_s >= t) return;
    const bool first = t <= 0;
    t = now_s;
    double m = lenCm / 100 * kDrawPerM; m = m < kDrawMinM ? kDrawMinM : m > kDrawMaxM ? kDrawMaxM : m;
    CompsParm cp = {cPrim, 0, 0, 0};
    api->process_event(v, fCompsByClass, &cp);
    int n = 0;
    for (int i = 0; cp.data && i < cp.num && i < 512; i++) {
        const uintptr_t c = get<uintptr_t>(cp.data + 8ull * i);
        if (!c) continue;
        unsigned char q[0x10] = {0}; const float cm = (float)(m * 100); memcpy(q + pCull, &cm, 4);
        api->process_event(c, fCull, q);
        n++;
    }
    if (first) MT_LOG("boat %s: %d component(s) drawn to %.0f m (hull %.0f m)", objName(classOf(v)).c_str(), n, m, lenCm / 100);
}

// r15f (22 Dec 2026 multiplayer test: players shoved ships of thousands of tonnes by walking into them): that is the
// game's character push (ServerStartCharacterPushing -> MTPhysics.Net_CharacterPushes {Character, TargetActor, Direction},
// replicated, applied by the machine that simulates the target), built for nudging cars and blind to mass. Every frame
// this plugin drops the entries whose target is a boat heavier than [Boats] PushMaxTonnes (10) from the list, on every
// machine (the host's copy replicates). Walking on deck and hull-against-dock collisions are not pushes and stay.
static double kPushMaxT = 10;
static void blockShipPushes() {
    static uintptr_t cPhys = api->find_object("Class", "MTPhysics", "/Script/MotorTown");
    static uintptr_t sPush = api->find_object("ScriptStruct", "MTCharacterPush", "/Script/MotorTown");
    static int oPushes = cPhys ? off(cPhys, "Net_CharacterPushes") : -1;
    static int oTgt = sPush ? off(sPush, "TargetActor") : -1, oDirP = sPush ? off(sPush, "Direction") : -1;
    static bool said = false;
    if (kPushMaxT <= 0 || oPushes < 0 || oTgt != 8 || oDirP != 16 || !fRoot || !fMass) {   // the 40-byte layout of build 1146 only
        if (!said && kPushMaxT > 0) { said = true; MT_LOG("ship pushes: MTPhysics / MTCharacterPush not as expected (pushes %d, target %d, direction %d) -- players can still push ships", oPushes, oTgt, oDirP); }
        return;
    }
    static Ref phys; static double lookedAt;
    if (!alive(phys)) {
        if (now_s - lookedAt < 5 && now_s >= lookedAt) return;
        lookedAt = now_s;
        for (int i = 0, n = api->num_objects(); i < n; i++) { const uintptr_t o = api->object(i); if (o && classOf(o) == cPhys) { phys = Ref{i, o}; break; } }
        if (!alive(phys)) return;
    }
    const uintptr_t arr = get<uintptr_t>(phys.o + oPushes);
    const int n = get<int>(phys.o + oPushes + 8);
    if (!arr || n <= 0 || n > 256) return;
    int keep = 0;
    for (int i = 0; i < n; i++) {
        const uintptr_t e = arr + 40ull * i, t = get<uintptr_t>(e + oTgt);
        bool drop = false;
        if (t && isBoatClass(classOf(t))) {
            uintptr_t root = 0; api->process_event(t, fRoot, &root);
            struct { float ret; } m = {0};
            if (root) api->process_event(root, fMass, &m);
            drop = m.ret > kPushMaxT * 1000;
            static double toldAt;
            if (drop && now_s - toldAt > 5) { toldAt = now_s; MT_LOG("ship pushes: a player's push on %s (%.0f t) dropped", objName(classOf(t)).c_str(), m.ret / 1000); }
        }
        if (!drop) { if (keep != i) memmove((void*)(arr + 40ull * keep), (void*)e, 40); keep++; }
    }
    if (keep != n) wr(phys.o + oPushes + 8, &keep, 4);
}

// Lock-free "seen in the last N ms" lists, marked by the game thread and read from patched game code (any thread).
struct KeepList {
    std::atomic<uintptr_t> o[64];
    std::atomic<unsigned long long> at[64];
    void mark(uintptr_t x, bool keep) {
        if (!x) return;
        const unsigned long long now = GetTickCount64();
        int freeAt = -1;
        for (int i = 0; i < 64; i++) {
            const uintptr_t e = o[i].load(std::memory_order_relaxed);
            if (e == x) { if (keep) at[i].store(now, std::memory_order_relaxed); else o[i].store(0, std::memory_order_relaxed); return; }
            if (freeAt < 0 && (!e || now - at[i].load(std::memory_order_relaxed) > 2000)) freeAt = i;
        }
        if (keep && freeAt >= 0) { at[freeAt].store(now, std::memory_order_relaxed); o[freeAt].store(x, std::memory_order_relaxed); }
    }
    unsigned char has(uintptr_t x, unsigned long long ms) const {   // no locks, no allocation
        const unsigned long long now = GetTickCount64();
        for (int i = 0; i < 64; i++)
            if (o[i].load(std::memory_order_relaxed) == x && now - at[i].load(std::memory_order_relaxed) < ms) return 1;
        return 0;
    }
};
static KeepList keepEngines, freeClutches;
static void engineKeepMark(uintptr_t eng, bool keep) { keepEngines.mark(eng, keep); }   // the game thread, every frame for each floated boat
static unsigned char engineKeep(uintptr_t eng) { return keepEngines.has(eng, 1000); }    // from the stall stub
// r15: from the clutch stub. Held 1 s after the last in-water frame, so a hull that skips off a crest does not flap the clutch.
// r15d (21 Dec 2026, the user: the free clutch made every engine rev freely, "doesn't feel like an engine"): the clutch is no
// longer held open. The game's engine stays coupled to its propeller wheels and runs as it does; only when the revs sag
// toward idle does the clutch open, smoothly (a fluid coupling): fully engaged above idle + 0.2 x MaxRPM, fully open at
// idle, eased over ~0.3 s (clutchTarget in the boat tick). The value written is the larger of the player's and ours.
static std::atomic<uintptr_t> clutchVeh[64];
static std::atomic<uint32_t> clutchVal[64];
static std::atomic<unsigned long long> clutchAt[64];
static void clutchSet(uintptr_t veh, float c) {   // the game thread
    const unsigned long long now = GetTickCount64();
    int slot = -1, freeAt = -1;
    for (int i = 0; i < 64 && slot < 0; i++) {
        const uintptr_t e = clutchVeh[i].load(std::memory_order_relaxed);
        if (e == veh) slot = i;
        else if (freeAt < 0 && (!e || now - clutchAt[i].load(std::memory_order_relaxed) > 2000)) freeAt = i;
    }
    if (slot < 0) slot = freeAt;
    freeAt = slot;
    if (freeAt < 0) return;
    uint32_t bits; memcpy(&bits, &c, 4);
    clutchVal[freeAt].store(bits, std::memory_order_relaxed); clutchAt[freeAt].store(now, std::memory_order_relaxed); clutchVeh[freeAt].store(veh, std::memory_order_relaxed);
}
static unsigned char clutchFree(uintptr_t veh) {   // from the clutch stub, right after the game copied the player's clutch
    const unsigned long long now = GetTickCount64();
    for (int i = 0; i < 64; i++)
        if (clutchVeh[i].load(std::memory_order_relaxed) == veh && now - clutchAt[i].load(std::memory_order_relaxed) < 300) {
            const uint32_t bits = clutchVal[i].load(std::memory_order_relaxed); float c; memcpy(&c, &bits, 4);
            if (oClutch <= 0) break;
            float* cur = (float*)(veh + oClutch);   // 0.7.21: by reflection (was +0xF34)
            if (c > *cur) *cur = c;
            break;
        }
    return 0;   // never the stub's forced 1.0
}
static void clutchFreeMark(uintptr_t) {}
static KeepList crankers;   // r15b: boats whose starter the plugin holds (hookStarterKey)
static unsigned char crankHeld(uintptr_t veh) { return crankers.has(veh, 300); }
static void crankMark(uintptr_t veh) { crankers.mark(veh, true); }
static KeepList awakeBoats;   // r15c: boats the game's vehicle LOD must not freeze (hookBoatLod)
static unsigned char boatAwake(uintptr_t veh) { return awakeBoats.has(veh, 3000); }
static void boatAwakeMark(uintptr_t veh) { awakeBoats.mark(veh, true); }
static bool kNoBoatStall = true;
static void hookEngineStall() {
    if (!kNoBoatStall) { MT_LOG("boat engine stall: the game's own (NoBoatStall=0)"); return; }
    // 0.7.21 (22 Dec 2026): the tick now tests the starter early (cmp byte [rsi+2ECh],0 ... jne) and keeps the flags across
    // the rpm store, so the patch sits on what follows the jne: comiss xmm0,500 / jae SKIP / cmp byte [rsi+2EDh],0 / je SKIP
    // (18 bytes, rsi = the engine, rax dead). Found by its bytes; 0.7.20's site no longer exists.
    const uintptr_t m = findCode("the engine's 500 rpm stall", {0x613ecae},
        {0xF3, 0x0F, 0x11, 0x86, 0xF4, 0x02, 0x00, 0x00, 0x75, -1, 0x0F, 0x2F, 0x05, -1, -1, -1, -1, 0x73, -1,
         0x80, 0xBE, 0xED, 0x02, 0x00, 0x00, 0x00, 0x74, -1});
    if (!m) { MT_LOG("boat engine stall: the game's code moved -- boats can still stall"); return; }
    const uintptr_t at = m + 10, skip = at + 9 + *(const signed char*)(at + 8), cont = at + 18;
    if (at + 18 + *(const signed char*)(at + 17) != skip) { MT_LOG("boat engine stall: the two jumps disagree -- not patched"); return; }
    unsigned char* s = (unsigned char*)VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!s) return;
    unsigned char* q = s;
    auto put = [&](std::initializer_list<int> bytes) { for (int x : bytes) *q++ = (unsigned char)x; };
    auto put64 = [&](uint64_t v) { memcpy(q, &v, 8); q += 8; };
    put({0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53});   // push rcx, rdx, r8, r9, r10, r11
    put({0x49, 0x89, 0xE3});                                             // mov r11, rsp
    put({0x48, 0x83, 0xE4, 0xF0});                                       // and rsp, -16
    put({0x48, 0x83, 0xEC, 0x40});                                       // sub rsp, 40h
    put({0x4C, 0x89, 0x5C, 0x24, 0x30});                                 // mov [rsp+30h], r11
    put({0xF3, 0x0F, 0x7F, 0x44, 0x24, 0x20});                           // movdqu [rsp+20h], xmm0
    put({0x48, 0x89, 0xF1});                                             // mov rcx, rsi
    put({0x48, 0xB8}); put64((uint64_t)&engineKeep);                     // mov rax, engineKeep
    put({0xFF, 0xD0});                                                   // call rax
    put({0xF3, 0x0F, 0x6F, 0x44, 0x24, 0x20});                           // movdqu xmm0, [rsp+20h]
    put({0x4C, 0x8B, 0x5C, 0x24, 0x30});                                 // mov r11, [rsp+30h]
    put({0x4C, 0x89, 0xDC});                                             // mov rsp, r11
    put({0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59});   // pop r11, r10, r9, r8, rdx, rcx
    put({0x84, 0xC0});                                                   // test al, al
    unsigned char* j1 = q; put({0x75, 0x00});                            // jnz SKIP (patched below)
    unsigned char* cmpAt = q; put({0x0F, 0x2F, 0x05, 0, 0, 0, 0});       // comiss xmm0, [rip+X] (X -> the 500.0f below)
    unsigned char* j2 = q; put({0x73, 0x00});                            // jae SKIP
    put({0x80, 0xBE, 0xED, 0x02, 0x00, 0x00, 0x00});                     // cmp byte ptr [rsi+2EDh], 0 (bIgnitionOn)
    unsigned char* j3 = q; put({0x74, 0x00});                            // je SKIP
    put({0xFF, 0x25, 0, 0, 0, 0}); put64(cont);                          // jmp [rip+0] -> the ignition-off store
    unsigned char* skipAt = q;
    put({0xFF, 0x25, 0, 0, 0, 0}); put64(skip);                          // SKIP: jmp [rip+0]
    unsigned char* k500 = q; const float f500 = 500.0f; memcpy(q, &f500, 4); q += 4;
    j1[1] = (unsigned char)(skipAt - (j1 + 2)); j2[1] = (unsigned char)(skipAt - (j2 + 2)); j3[1] = (unsigned char)(skipAt - (j3 + 2));
    const int32_t rel = (int32_t)(k500 - (cmpAt + 7)); memcpy(cmpAt + 3, &rel, 4);
    FlushInstructionCache(GetCurrentProcess(), s, (SIZE_T)(q - s));
    unsigned char p[18]; memset(p, 0x90, sizeof p);
    p[0] = 0x48; p[1] = 0xB8; uintptr_t to = (uintptr_t)s; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0;   // mov rax, stub; jmp rax (rax is dead here)
    if (api->patch_bytes(at, p, sizeof p)) MT_LOG("boat engine stall: patched (exe+0x%llx, the 500 rpm stall) -- floated boat engines do not stall unless the drawn sea covers the intake", (unsigned long long)(at - api->module_base()));
    else MT_LOG("boat engine stall: patch failed");
}
// r15 (21 Dec 2026, 19:18 log: FreeEngine=1 and the speedboat's revs still fell with the hull's depth, 4929 -> 1336 rpm at
// full throttle; braking in gear took a running engine to 0): writing MTVehicle.Clutch from the plugin never reached the
// drivetrain. Read from the 0.7.20 exe (capstone): the vehicle's input step copies its input component's clutch into
// MTVehicle.Clutch (+0xF34) every frame, exe+0x5b096bd (mov eax,[rcx+4Ch]; mov [rdi+0F34h],eax), and further down the SAME
// function copies Clutch into the transmission (+0x888 -> +0x18C, exe+0x5b09df9) -- 1 = open (the parked path writes Brake,
// HandBrake and Clutch = 1 together, exe+0x5b09d5c). So the plugin's write was overwritten before anything used it. The
// detour sits on that copy: a boat the plugin floats, helmed, in gear and in the water gets Clutch = 1, so the engine is
// never coupled to its propeller "wheels" (which the water drags): the revs follow the throttle, the push is the plugin's.
// Cars and everything else keep the game's own clutch. [Boats] FreeEngine (1).
static void hookEngineClutch() {
    if (!kFreeEngine) { MT_LOG("boat clutch: the game's own (FreeEngine=0)"); return; }
    // 0.7.21: the input component's fields and MTVehicle.Clutch moved (+0x4C -> +0x6C, +0xF34 -> +0xF8C), so the copy is
    // found by its shape and both offsets are read from it; the clutch one must be MTVehicle.Clutch by reflection.
    static int wantClutch; wantClutch = oClutch;
    const uintptr_t at = findCode("the vehicle's clutch copy", {0x61bf858, 0x5b096bd},
        {0x8B, 0x41, -1, 0x89, 0x87, -1, -1, 0x00, 0x00, 0xF3, 0x0F, 0x10, 0x41, -1},
        [](uintptr_t c) { return wantClutch > 0 && *(const int*)(c + 5) == wantClutch && *(const unsigned char*)(c + 13) == *(const unsigned char*)(c + 2) + 4; });
    if (!at) { MT_LOG("boat clutch: the game's code moved -- boat engines stay coupled to their propeller wheels"); return; }
    const uintptr_t cont = at + 14;
    const unsigned char inC = *(const unsigned char*)(at + 2), inN = *(const unsigned char*)(at + 13);
    unsigned char cl[4]; memcpy(cl, (const void*)(at + 5), 4);
    unsigned char* s = (unsigned char*)VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!s) return;
    unsigned char* q = s;
    auto put = [&](std::initializer_list<int> bytes) { for (int x : bytes) *q++ = (unsigned char)x; };
    auto put64 = [&](uint64_t v) { memcpy(q, &v, 8); q += 8; };
    put({0x8B, 0x41, inC, 0x89, 0x87, cl[0], cl[1], cl[2], cl[3]});      // the original copy
    put({0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53});   // push rcx, rdx, r8, r9, r10, r11
    put({0x49, 0x89, 0xE3});                                             // mov r11, rsp
    put({0x48, 0x83, 0xE4, 0xF0});                                       // and rsp, -16
    put({0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00});                     // sub rsp, 90h
    put({0x4C, 0x89, 0x9C, 0x24, 0x80, 0x00, 0x00, 0x00});               // mov [rsp+80h], r11
    for (int r = 0; r < 6; r++) put({0xF3, 0x0F, 0x7F, 0x44 | (r << 3), 0x24, 0x20 + 16 * r});   // movdqu [rsp+20h+16r], xmm r
    put({0x48, 0x89, 0xF9});                                             // mov rcx, rdi (the vehicle)
    put({0x48, 0xB8}); put64((uint64_t)&clutchFree);                     // mov rax, clutchFree
    put({0xFF, 0xD0});                                                   // call rax
    for (int r = 0; r < 6; r++) put({0xF3, 0x0F, 0x6F, 0x44 | (r << 3), 0x24, 0x20 + 16 * r});   // movdqu xmm r, [rsp+20h+16r]
    put({0x4C, 0x8B, 0x9C, 0x24, 0x80, 0x00, 0x00, 0x00});               // mov r11, [rsp+80h]
    put({0x4C, 0x89, 0xDC});                                             // mov rsp, r11
    put({0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59});   // pop r11, r10, r9, r8, rdx, rcx
    put({0x84, 0xC0});                                                   // test al, al
    put({0x74, 0x0A});                                                   // jz +10
    put({0xC7, 0x87, cl[0], cl[1], cl[2], cl[3], 0x00, 0x00, 0x80, 0x3F});   // mov dword [rdi+Clutch], 1.0f (open)
    put({0xF3, 0x0F, 0x10, 0x41, inN});                                  // movss xmm0, [rcx+..] (the original)
    put({0xFF, 0x25, 0, 0, 0, 0}); put64(cont);                          // jmp [rip+0] -> exe+0x5b096cb
    FlushInstructionCache(GetCurrentProcess(), s, (SIZE_T)(q - s));
    unsigned char p[14]; memset(p, 0x90, sizeof p);
    p[0] = 0x48; p[1] = 0xB8; uintptr_t to = (uintptr_t)s; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0;   // mov rax, stub; jmp rax (rax is dead here)
    if (api->patch_bytes(at, p, sizeof p)) { gEngLayout = true; MT_LOG("boat clutch: patched (exe+0x%llx) -- a floated boat in gear runs its engine free of the propeller wheels", (unsigned long long)(at - api->module_base())); }
    else MT_LOG("boat clutch: patch failed");
}
// r15b (21 Dec 2026, 21:21 log: the trawler's starter "held" by the plugin and the crank never turned): for a vehicle with
// a player's input component, the game's engine step sets the starter from the STARTER KEY every frame -- exe+0x5b0d36e:
// SetStarterOn(engine, input->[+0x58] || input->[+0x149]) (exe+0x5a810b0) -- so MTEngineComponent::SetStarterOn(true) from
// the plugin lasted one frame and was cleared the next (SetStarterOn(false) leaves the ignition on: "on" at 0 rpm). A light
// petrol engine catches in one frame of starter; the trawler's 3508C (inertia 285,000) never does. The detour ORs the
// plugin's own "cranking" state into that key, so the starter turns as if the player held the key until the crank is up.
static void hookStarterKey() {
    // 0.7.21: found by its bytes (mov rbx,[rdi+engine]; call key; movzx edx,al; mov rcx,rbx; call SetStarterOn); both call
    // targets are read from the code, and SetStarterOn must begin with mov [rcx+2ECh], dl
    const uintptr_t m = findCode("the starter key", {0x61c3657},
        {0x48, 0x8B, 0x9F, -1, -1, -1, -1, 0xE8, -1, -1, -1, -1, 0x0F, 0xB6, 0xD0, 0x48, 0x8B, 0xCB, 0xE8, -1, -1, -1, -1},
        [](uintptr_t c) { const uintptr_t t = c + 23 + *(const int*)(c + 19); static const unsigned char w[] = {0x88, 0x91, 0xEC, 0x02, 0x00, 0x00};
                          return !memcmp((const void*)t, w, sizeof w); });
    if (!m) { MT_LOG("boat starter: the game's code moved -- the plugin cannot hold a boat's starter"); return; }
    const uintptr_t at = m + 7, cont = at + 16;
    const uintptr_t keyFn = at + 5 + *(const int*)(at + 1), setStarter = at + 16 + *(const int*)(at + 12);
    unsigned char* s = (unsigned char*)VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!s) return;
    unsigned char* q = s;
    auto put = [&](std::initializer_list<int> bytes) { for (int x : bytes) *q++ = (unsigned char)x; };
    auto put64 = [&](uint64_t v) { memcpy(q, &v, 8); q += 8; };
    // entered by jmp at the original call's rsp, so calls from here keep the game's alignment and shadow space; every
    // volatile register is dead across the original two calls, rdi = the vehicle, rbx = the engine (both preserved)
    put({0x48, 0xB8}); put64(keyFn); put({0xFF, 0xD0});        // mov rax, key; call rax   (rcx = the input component)
    put({0x84, 0xC0});                                                   // test al, al
    put({0x75, 0x0F});                                                   // jnz +15 (the key is down)
    put({0x48, 0x89, 0xF9});                                             // mov rcx, rdi
    put({0x48, 0xB8}); put64((uint64_t)&crankHeld); put({0xFF, 0xD0});   // mov rax, crankHeld; call rax
    put({0x0F, 0xB6, 0xD0});                                             // movzx edx, al
    put({0x48, 0x8B, 0xCB});                                             // mov rcx, rbx
    put({0x48, 0xB8}); put64(setStarter); put({0xFF, 0xD0});        // mov rax, SetStarterOn; call rax
    put({0xFF, 0x25, 0, 0, 0, 0}); put64(cont);                          // jmp [rip+0] -> exe+0x5b0d37e
    FlushInstructionCache(GetCurrentProcess(), s, (SIZE_T)(q - s));
    unsigned char p[16]; memset(p, 0x90, sizeof p);
    p[0] = 0x48; p[1] = 0xB8; uintptr_t to = (uintptr_t)s; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0;   // mov rax, stub; jmp rax
    if (api->patch_bytes(at, p, sizeof p)) MT_LOG("boat starter: patched (exe+0x%llx) -- the plugin can hold a boat's starter like the key", (unsigned long long)(at - api->module_base()));
    else MT_LOG("boat starter: patch failed");
}
// r15c (21 Dec 2026, the user: "physics of the ships not kicking in if the player is too far"): the game's vehicle LOD
// (exe+0x5b0a100: by the squared distance to the nearest player against mh.vehicleLOD1..4Distance, 50/100/150/200 m x1.1,
// and a still, throttle-less vehicle can be held at a high LOD) applies its level through exe+0x5b001a0(vehicle, lod, bool);
// LOD 4 freezes the body (kinematic, the transform recorded: "its body is not simulating physics (the game holds it)"), and
// a frozen boat no longer moves, so it stays frozen. The detour caps that level at 3 for the boats this plugin marks: owned
// (no seller), on the sea, within [Boats] AwakeMeters (1500) of a player. Cars, dealer displays and far boats keep the
// game's own LOD, so the cost stays bounded. AwakeMeters=0 = off.
// r15h (22 Dec 2026, AL: a trawler with its net out froze 30 s after its driver left, the player standing on it): the
// vehicle LOD also holds a STILL, throttle-less vehicle at LOD 2 or more (exe+0x5b0a1da: velocity under 1 cm/s, Throttle
// 0 -> the floor is 2), and LOD 2+ is the kinematic hold (apply exe+0x5b001a0 saves the rest transform at +0x2640 for
// lod >= 2), whatever the distance. So the cap is LOD 1 now (simulated), for the same marked boats.
static void hookBoatLod() {
    if (kAwakeM <= 0) { MT_LOG("boat LOD: the game's own (AwakeMeters=0)"); return; }
    static const unsigned char orig[13] = {0x48, 0x8B, 0xC4,               // mov rax, rsp
                                           0x44, 0x88, 0x40, 0x18,         // mov [rax+18h], r8b
                                           0x55, 0x53, 0x56, 0x57,         // push rbp, rbx, rsi, rdi
                                           0x41, 0x55};                    // push r13
    // 0.7.21: found by its bytes (exe+0x61b5800 on 0.7.21, 0x5b001a0 on 0.7.20)
    const uintptr_t at = findCode("the vehicle LOD apply", {0x61b5800, 0x5b001a0}, {0x48, 0x8B, 0xC4, 0x44, 0x88, 0x40, 0x18, 0x55, 0x53, 0x56, 0x57, 0x41, 0x55}), cont = at + 13;
    (void)orig;
    if (!at) { MT_LOG("boat LOD: the game's code moved -- far boats freeze as the game decides"); return; }
    unsigned char* s = (unsigned char*)VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!s) return;
    unsigned char* q = s;
    auto put = [&](std::initializer_list<int> bytes) { for (int x : bytes) *q++ = (unsigned char)x; };
    auto put64 = [&](uint64_t v) { memcpy(q, &v, 8); q += 8; };
    put({0x80, 0xFA, 0x02});                                             // cmp dl, 2 (r15h: LOD 2+ is the kinematic hold)
    unsigned char* j0 = q; put({0x72, 0x00});                            // jb ORIG
    put({0x51, 0x52, 0x41, 0x50, 0x41, 0x51});                           // push rcx, rdx, r8, r9 (entry rsp = 8 mod 16, still 8 after 4 pushes)
    put({0x48, 0x83, 0xEC, 0x28});                                       // sub rsp, 28h (-> 0 mod 16 at the call)
    put({0x48, 0xB8}); put64((uint64_t)&boatAwake); put({0xFF, 0xD0});   // mov rax, boatAwake; call rax (rcx = the vehicle)
    put({0x48, 0x83, 0xC4, 0x28});                                       // add rsp, 28h
    put({0x41, 0x59, 0x41, 0x58, 0x5A, 0x59});                           // pop r9, r8, rdx, rcx
    put({0x84, 0xC0});                                                   // test al, al
    unsigned char* j1 = q; put({0x74, 0x00});                            // jz ORIG
    put({0xB2, 0x01});                                                   // mov dl, 1
    unsigned char* orgAt = q;
    put({0x48, 0x8B, 0xC4, 0x44, 0x88, 0x40, 0x18, 0x55, 0x53, 0x56, 0x57, 0x41, 0x55});   // ORIG: the 13 bytes
    put({0xFF, 0x25, 0, 0, 0, 0}); put64(cont);                          // jmp [rip+0] -> exe+0x5b001ad
    j0[1] = (unsigned char)(orgAt - (j0 + 2)); j1[1] = (unsigned char)(orgAt - (j1 + 2));
    FlushInstructionCache(GetCurrentProcess(), s, (SIZE_T)(q - s));
    unsigned char p[13]; memset(p, 0x90, sizeof p);
    p[0] = 0x48; p[1] = 0xB8; uintptr_t to = (uintptr_t)s; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0;   // mov rax, stub; jmp rax
    if (api->patch_bytes(at, p, sizeof p)) MT_LOG("boat LOD: patched (exe+0x%llx) -- owned boats within %.0f m of a player (ships %.0f m) stay simulated", (unsigned long long)(at - api->module_base()), kAwakeM, kShipAwakeM);
    else MT_LOG("boat LOD: patch failed");
}
// r15e (21 Dec 2026, 23:20 log with EngineDiag: the speedboat's revs fell 4800 -> 2700 in every trough with the engine
// never off): the engine's own water check, exe+0x5a95646 (end of the engine's intake test): water height (+0x328, read
// as the FLAT sea, -22374) > the intake point -> +0x31C = 1, and while +0x31C is set the torque step cuts combustion
// (exe+0x5a87fe5). 40 of 220 samples had it set, exactly the dips. The detour lets the game store its flag, then a boat
// engine this plugin floats with the drawn sea NOT over its snorkel (the stall detour's list, engineKeep) gets 0. Cars,
// AI and a boat whose snorkel really is under keep the game's own flag. [Boats] NoBoatStall (1) covers both detours.
static void intakeHook(uintptr_t eng) { if (eng && engineKeep(eng)) *(unsigned char*)(eng + 0x31C) = 0; }
static void hookEngineIntake() {
    if (!kNoBoatStall) return;
    static const unsigned char orig[18] = {0x0F, 0x97, 0xC0,                                   // seta al
                                           0x41, 0x88, 0x86, 0x1C, 0x03, 0x00, 0x00,           // mov [r14+31Ch], al
                                           0x48, 0x8B, 0x8C, 0x24, 0x20, 0x01, 0x00, 0x00};    // mov rcx, [rsp+120h]
    // 0.7.21: found by its bytes (exe+0x6142bac on 0.7.21, 0x5a9564c on 0.7.20)
    const uintptr_t at = findCode("the engine intake flag", {0x6142bac, 0x5a9564c},
        {0x0F, 0x97, 0xC0, 0x41, 0x88, 0x86, 0x1C, 0x03, 0x00, 0x00, 0x48, 0x8B, 0x8C, 0x24, 0x20, 0x01, 0x00, 0x00}), cont = at + 18;
    (void)orig;
    if (!at) { MT_LOG("boat intake: the game's code moved -- boat engines still choke under the flat sea"); return; }
    unsigned char* s = (unsigned char*)VirtualAlloc(nullptr, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!s) return;
    unsigned char* q = s;
    auto put = [&](std::initializer_list<int> bytes) { for (int x : bytes) *q++ = (unsigned char)x; };
    auto put64 = [&](uint64_t v) { memcpy(q, &v, 8); q += 8; };
    // entered by jmp inside the function body: rsp is the body's (aligned, shadow space its own); the volatile registers
    // are dead here (the next thing is the stack-cookie check and the epilogue)
    put({0x0F, 0x97, 0xC0, 0x41, 0x88, 0x86, 0x1C, 0x03, 0x00, 0x00});   // the game's flag
    put({0x4C, 0x89, 0xF1});                                             // mov rcx, r14 (the engine)
    put({0x48, 0xB8}); put64((uint64_t)&intakeHook); put({0xFF, 0xD0});  // mov rax, intakeHook; call rax
    put({0x48, 0x8B, 0x8C, 0x24, 0x20, 0x01, 0x00, 0x00});               // mov rcx, [rsp+120h] (the original)
    put({0xFF, 0x25, 0, 0, 0, 0}); put64(cont);                          // jmp [rip+0] -> exe+0x5a9565e
    FlushInstructionCache(GetCurrentProcess(), s, (SIZE_T)(q - s));
    unsigned char p[18]; memset(p, 0x90, sizeof p);
    p[0] = 0x48; p[1] = 0xB8; uintptr_t to = (uintptr_t)s; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0;   // mov rax, stub; jmp rax
    if (api->patch_bytes(at, p, sizeof p)) MT_LOG("boat intake: patched (exe+0x%llx) -- floated boat engines breathe unless the drawn sea covers the snorkel", (unsigned long long)(at - api->module_base()));
    else MT_LOG("boat intake: patch failed");
}
// r15h (22 Dec 2026, AL: the RPM needle still shakes; the 01:09 EngineDiag lines: full throttle, clutch 0, the crank at
// exactly 1573.881 rpm = the trawler's rev limiter, the gauge dipping 1530..1574 as the limiter cuts and refuels; the
// speedboat the same at 4929): the screw "wheels" put next to no load on the engine on the water, so at full throttle
// every boat engine sat on its limiter. Marine diesels are governed instead: UMTEngineComponent::SetThrottle (exe
// 0x5a8ac60: clamp 0..1, store +0x2F0) is replaced by a governed one for the engines the plugin floats -- the fuel is
// tapered over the last GovernorBand of the revs below Governor x MaxRPM, so the engine settles just under that, never
// on the limiter. Cars and every other engine: the game's clamp as before. [Boats] Governor 0.94 (0 = off), GovernorBand 0.10.
static double kGovShare = 0.94, kGovBand = 0.10;
static std::atomic<uintptr_t> levEng[64]; static std::atomic<float> levThr[64];   // 29 Dec 2026: engine -> the throttle its boat's lever asks for
static void leverThrottle(uintptr_t eng, float t) {   // the game thread
    int at = -1;
    for (int i = 0; i < 64; i++) { const uintptr_t e = levEng[i].load(std::memory_order_relaxed); if (e == eng) { at = i; break; } if (at < 0 && (!e || levThr[i].load(std::memory_order_relaxed) == 0)) at = i; }
    if (at < 0 || (t <= 0 && levEng[at].load(std::memory_order_relaxed) != eng)) return;
    levThr[at].store(t, std::memory_order_relaxed); levEng[at].store(t > 0 ? eng : 0, std::memory_order_relaxed);
}
static float leverOf(uintptr_t eng) { for (int i = 0; i < 64; i++) if (levEng[i].load(std::memory_order_relaxed) == eng) return levThr[i].load(std::memory_order_relaxed); return 0; }
static void govSetThrottle(uintptr_t eng, float t) {   // the engine's SetThrottle, Win64: rcx = this, xmm1 = InThrottle
    t = t < 0 ? 0 : t > 1 ? 1 : (t == t ? t : 0);
    if (const float lev = eng ? leverOf(eng) : 0; lev > t) t = lev;
    if (kGovShare > 0 && eng && engineKeep(eng)) {
        const uintptr_t data = *(const uintptr_t*)(eng + 0x2A0);
        const float maxRpm = data ? *(const float*)(data + 0x48) : 0, rpm = *(const float*)(eng + 0x2F4);
        if (maxRpm > 0 && rpm == rpm) {
            const double top = kGovShare * maxRpm, band = (kGovBand > 0.01 ? kGovBand : 0.01) * maxRpm;
            double g = (top - rpm) / band; g = g < 0 ? 0 : g > 1 ? 1 : g;
            t = (float)(t * g);
        }
    }
    *(float*)(eng + 0x2F0) = t;
}
static void hookEngineGovernor() {
    if (kGovShare <= 0) { MT_LOG("boat governor: off (Governor=0)"); return; }
    const uintptr_t fn = findCode("UMTEngineComponent::SetThrottle", {0x5a8ac60},
                                  {0xF3, 0x0F, 0x5D, 0x0D, -1, -1, -1, -1, 0x0F, 0x57, 0xC0, 0xF3, 0x0F, 0x5F, 0xC8, 0xF3, 0x0F, 0x11, 0x89, 0xF0, 0x02, 0x00, 0x00, 0xC3});
    if (!fn || !gEngLayout) { MT_LOG("boat governor: the game's code moved -- boat engines may sit on their rev limiter"); return; }
    unsigned char p[12] = {0x48, 0xB8};                    // mov rax, govSetThrottle; jmp rax (rax is free at entry)
    uintptr_t to = (uintptr_t)&govSetThrottle; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0;
    if (api->patch_bytes(fn, p, sizeof p)) MT_LOG("boat governor: on (floated boat engines governed at %.0f%% of their rev limit, tapered over %.0f%%)", kGovShare * 100, kGovBand * 100);
    else MT_LOG("boat governor: patch failed");
}
// aigrid (22 Dec 2026, two freezes in Mangalia, 11:21 and 13:00): the game thread spun in exe+0x55d0c50, the 2D hash-grid
// query (grid at world+0x848), called by the AI driver tick (exe+0x54b10c6) with radius = half the XY diagonal of a box
// round the car's upcoming path points + 1000 cm. A path whose points spread over kilometres made it walk every cell of
// (centre +- radius) / cellsize, cells outside the grid included. Win64: rcx = grid, rdx = centre (FVector, doubles),
// xmm2 = radius (double; the prologue's subsd xmm0, xmm2 is centre.Y - radius), r9 = out. Every vanilla caller passes
// bounds + 1000..2000 cm, so a 1 km cap changes nothing legitimate. NaN is clamped too.
static const double kAiGridMax = 100000.0;
static std::atomic<int> aiGridClamps{0};
static double aiGridClamp(double r, const double* c, uintptr_t ret, uintptr_t rdi) {   // only for radius > cap or NaN
    const int n = ++aiGridClamps;
    if (n <= 5 || (n & (n - 1)) == 0) {
        std::string who = "?";
        const std::string cn = objName(classOf(rdi));   // in the AI tick rdi is the controller (mov rdi, rcx at entry)
        if (cn.find("Controller") != std::string::npos) {
            const int o = off(classOf(rdi), "Pawn");
            const uintptr_t pawn = o > 0 ? get<uintptr_t>(rdi + o) : 0;
            who = cn + " / " + (pawn ? objName(classOf(pawn)) + " " + objName(pawn) : std::string("no pawn"));
        }
        MT_LOG("ai grid clamp #%d: radius %.0f cm -> %.0f at (%.0f, %.0f, %.0f), caller exe+0x%llx, %s", n, r, kAiGridMax,
               get<double>((uintptr_t)c), get<double>((uintptr_t)c + 8), get<double>((uintptr_t)c + 16),
               (unsigned long long)(ret - api->module_base()), who.c_str());
    }
    return kAiGridMax;
}
static void hookAiGrid() {
    static const unsigned char orig[18] = {0x4C, 0x8B, 0xDC,                       // mov r11, rsp
                                           0x4D, 0x89, 0x4B, 0x20,                 // mov [r11+20h], r9
                                           0x53, 0x57, 0x41, 0x57,                 // push rbx, rdi, r15
                                           0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00};   // sub rsp, 0D0h
    const uintptr_t at = findCode("the AI grid query", {0x55d0c50},
        {0x4C, 0x8B, 0xDC, 0x4D, 0x89, 0x4B, 0x20, 0x53, 0x57, 0x41, 0x57, 0x48, 0x81, 0xEC, 0xD0, 0x00, 0x00, 0x00,
         0xF2, 0x0F, 0x10, 0x6A, 0x08, 0x48, 0x8B, 0xD9, 0x44, 0x0F, 0x29, 0x64, 0x24, 0x30, 0x0F, 0x28, 0xC5,
         0x41, 0x0F, 0x29, 0x73, 0xA8, 0xF2, 0x0F, 0x5C, 0xC2, 0xF2, 0x0F, 0x10, 0x35});
    if (!at) { MT_LOG("ai grid clamp hook OFF: the game's code moved -- a stray AI path can still freeze the game"); return; }
    unsigned char* s = (unsigned char*)VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!s) { MT_LOG("ai grid clamp hook OFF: no memory"); return; }
    unsigned char* q = s;
    auto put = [&](std::initializer_list<int> bytes) { for (int x : bytes) *q++ = (unsigned char)x; };
    auto put64 = [&](uint64_t v) { memcpy(q, &v, 8); q += 8; };
    unsigned char* cmpAt = q; put({0x66, 0x0F, 0x2E, 0x15, 0, 0, 0, 0});   // ucomisd xmm2, [rip+K]
    unsigned char* ja = q; put({0x77, 0x00});                            // ja CLAMP
    unsigned char* jp = q; put({0x7A, 0x00});                            // jp CLAMP (NaN)
    unsigned char* orgAt = q;
    for (unsigned char b : orig) *q++ = b;                               // ORIG: the 18 bytes (none rip-relative)
    put({0xFF, 0x25, 0, 0, 0, 0}); put64(at + 18);                       // jmp [rip+0] -> the function body
    unsigned char* clampAt = q;                                          // entry rsp = 8 mod 16
    put({0x51, 0x52, 0x41, 0x50, 0x41, 0x51});                           // push rcx, rdx, r8, r9 (still 8 mod 16)
    put({0x48, 0x83, 0xEC, 0x28});                                       // sub rsp, 28h (0 mod 16 at the call)
    put({0x66, 0x0F, 0x28, 0xC2});                                       // movapd xmm0, xmm2 (radius); rdx = centre already
    put({0x4C, 0x8B, 0x44, 0x24, 0x48});                                 // mov r8, [rsp+48h] (return address)
    put({0x49, 0x89, 0xF9});                                             // mov r9, rdi
    put({0x48, 0xB8}); put64((uint64_t)&aiGridClamp); put({0xFF, 0xD0}); // mov rax, aiGridClamp; call rax
    put({0x66, 0x0F, 0x28, 0xD0});                                       // movapd xmm2, xmm0
    put({0x48, 0x83, 0xC4, 0x28});                                       // add rsp, 28h
    put({0x41, 0x59, 0x41, 0x58, 0x5A, 0x59});                           // pop r9, r8, rdx, rcx
    unsigned char* back = q; put({0xEB, 0x00});                          // jmp ORIG
    unsigned char* k = q; memcpy(q, &kAiGridMax, 8); q += 8;
    const int32_t rel = (int32_t)(k - (cmpAt + 8)); memcpy(cmpAt + 4, &rel, 4);
    ja[1] = (unsigned char)(clampAt - (ja + 2)); jp[1] = (unsigned char)(clampAt - (jp + 2));
    back[1] = (unsigned char)(orgAt - (back + 2));
    FlushInstructionCache(GetCurrentProcess(), s, (SIZE_T)(q - s));
    unsigned char p[18]; memset(p, 0x90, sizeof p);
    p[0] = 0x48; p[1] = 0xB8; uintptr_t to = (uintptr_t)s; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0;   // mov rax, stub; jmp rax (rax is free at entry)
    unsigned char got[18] = {0};
    if (api->patch_bytes(at, p, sizeof p) && api->read(at, got, 18) && !memcmp(got, p, 18))
        MT_LOG("ai grid clamp hook on (exe+0x%llx): AI grid queries capped at %.0f cm", (unsigned long long)(at - api->module_base()), kAiGridMax);
    else MT_LOG("ai grid clamp hook OFF: patch failed");
}
// ---- 0.7.21: the game's own water test and oxygen (22 Dec 2026) ----
// exe+0x5c0e410 (0.7.21) is the game's "is this point under water": bool(actor, const FVector* at, float tolerance). It
// answers true when at.z <= max(the world's flat ocean height -- MTEnv+0xb0, "GlobalOceanHeight", -22374 on Jeju, and it
// holds EVERYWHERE, also far out at sea and under land --, the surface of any WaterBody the point overlaps). The
// character's breath tick (exe+0x5a86050) asks it at the head socket every frame: true drains MTCharacter's native breath
// (a float, 1 = full, read below), else it refills; at 0 the pose flag 8 (Net_PoseFlags) passes the player out ("You
// passed out from lack of oxygen"). That is also "oxygen runs out in submerged vehicles": a seated head under the sea
// level drains. So every place this plugin keeps dry -- a boat's dry boxes, a sub's cabin (sea::dryHere) and the swallow's
// gut -- is answered "not under water" here, for every caller (breath, and whatever else asks). [Boats] DryHullsAreAir.
namespace swallow { static bool gutHolds(double x, double y, double z); }
static Ref drySubRef();   // the sub whose cabin is published dry (defined with drySub, below)
using UwFn = bool (*)(uintptr_t, const double*, float);
static UwFn uwTramp;
static volatile LONG uwDry, uwAll;
static bool kSeaSurface = true;   // [Boats] SeaSurfaceSwim: the game's water tests answer with OUR sea (below)
static volatile uintptr_t gAirOutSub;   // 23 Dec: the sub whose oxygen tank is empty -- its cabin drowns like the sea
static bool inCabinOf(const double* at) {   // the published sub cabin (waterFeed: drySub's shape), nothing else
    std::lock_guard<std::mutex> g(sea::dryLock);
    for (auto& b : sea::dry) {
        if (!b.cabin) continue;
        const double rel[3] = {at[0] - b.c[0], at[1] - b.c[1], at[2] - b.c[2]};
        if (sea::cabinHolds(rel, b.f, b.u, 0)) return true;
    }
    return false;
}
// The drawn sea's height where the game's flat ocean level (sea::base) is what answered: near the sea level only, so lakes,
// rivers and deep dives keep the game's own answer. 23 Dec 2026 (user: "the water above the floor is just visual, it
// doesn't do shit"): the drawn sea is lifted over its troughs (SeaLiftOn), metres over -22374 offshore (12.7 m at
// -1707443 -996355 in the 16:50 log), and the game knew none of it.
static bool seaHere(double x, double y, double z, double& s) {
    if (!kSeaSurface || !sea::base || fabs(z - sea::base) > 3000) return false;
    s = sea::surface(x, y, sea::base);
    return true;
}
static bool uwDetour(uintptr_t actor, const double* at, float tol) {
    InterlockedIncrement(&uwAll);
    if (at && (sea::dryHere(at[0], at[1], at[2], 0) || swallow::gutHolds(at[0], at[1], at[2]))) {
        if (!(gAirOutSub && alive(drySubRef()) && drySubRef().o == gAirOutSub && inCabinOf(at))) { InterlockedIncrement(&uwDry); return false; }
        return uwTramp(actor, at, tol);   // the sub's air is gone: its cabin is as wet as the sea level makes it
    }
    bool r = uwTramp(actor, at, tol);
    double s;
    if (at && seaHere(at[0], at[1], at[2], s)) {
        if (!r && at[2] < s) r = true;                                   // inside a drawn crest over the flat level
        else if (r && at[2] > s && at[2] <= sea::base + 5) r = false;    // in a drawn trough under it (sea lift off)
    }
    return r;
}
// ---- 23 Dec 2026: the game's swim floats on OUR sea ----
// exe+0x5a6af30 (0.7.21) is the character movement's water test: bool(cmc, float* surfaceZ). It overlaps the capsule with
// the WaterBodies and writes the highest surface; its callers (the mode update, exe+0x5a89bf0 / +0x5a89f0d, and
// exe+0x5a76737) set MOVE_Swimming when the capsule centre is under surfaceZ - SwimmingSettings.WalkingDepthMargin, back
// to Falling when it answers false, and the swim floats the character at surfaceZ. The ocean body answers its flat level,
// so swimmers floated metres under the drawn crests (the "floating point differs" report) and fell through the water
// drawn above -22374. Here: the ocean's answer is the drawn sea (sea::surface), a swimmer or a faller inside a crest
// counts as in the sea (walking on a pontoon never does), and a dry hull / the sub's cabin never swims.
using WsFn = bool (*)(uintptr_t, float*);
static WsFn wsTramp;
static int oCmcUpd = -1, oCmcMode = -1, oCmcVel = -1;
static volatile LONG wsSwap, wsCrest, wsDry, wsGut;
// 23 Dec 2026 polish (the user: "I'm pretty much jumping because of the big waves, I should just be moved by them"): the
// drawn sea went into the game's swim raw, every frame. The game floats a swimmer AT surfaceZ, so a crest rising 1-2 m/s
// (and the 3-30 m chop on top) shoved the body up faster than the water carries it, it overshot the crest and left the
// water (Falling): a jump. The surface handed to the game is now low-passed per swimmer ([Boats] SwimSurfaceTau, 0.7 s:
// the chop is gone, the swell stays) and its vertical speed capped ([Boats] SwimSurfaceRate, 120 cm/s), so the body rides
// the swell. The test of WHETHER a point is in the sea still uses the true surface. Tau 0 = raw, as before.
// drift (23 Dec 2026, the user: "when the swimmer is above the water line they have to jump, and when the wave drops them
// they end up underwater"): the low-pass + 120 cm/s cap LAGGED the swell -- 0.7 s x ~1 m/s is ~70 cm, and wherever the swell
// moved faster than the cap the handed surface fell behind by metres: floated over a falling trough (in the air, a jump to
// get down) or under a rising crest (dunked). Now each swimmer's surface is a critically damped follower of the drawn sea
// with the SWELL's own vertical speed fed forward: it moves with the swell exactly (no lag in a steady swell), and only the
// short chop and the wakes are smoothed out by the spring (time constant [Boats] SwimSurfaceTau, 0.7 s). The cap
// ([Boats] SwimSurfaceRate, 400 cm/s) limits only the spring's correction, never the swell's own speed. Tau 0 = raw.
static double kSwimTau = 0.7, kSwimRate = 400, kSwimHold = 40, kSwimLead = 0.3;
static volatile LONG wsOver;   // smooth: answers where the follower stood over the drawn water and was cut to it
static double swellRateAt(double x, double y) {   // d/dt of the swells (levels, zones, beach, wakes), cm/s: no Gerstner chop
    const double T = sea::zoneClock;
    return (sea::swellHeight(x, y, T + 0.05) - sea::swellHeight(x, y, T - 0.05)) / 0.1;
}
static double swimSurfaceEased(uintptr_t cmc, double s, double x, double y) {
    struct E { uintptr_t cmc; double z, v, at; };
    static E e[8]; static int next;
    if (kSwimTau <= 0) return s;
    LARGE_INTEGER f, n; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&n);
    const double t = (double)n.QuadPart / f.QuadPart;
    E* m = nullptr;
    for (auto& q : e) if (q.cmc == cmc) m = &q;
    if (!m || t - m->at > 0.5 || fabs(s - m->z) > 1500) {   // new, or not asked for a while / teleported: start at the water
        if (!m) { m = &e[next]; next = (next + 1) % 8; }
        *m = {cmc, s, swellRateAt(x, y), t};
        return s;
    }
    const double dts = (std::min)(t - m->at, 0.1);
    if (dts <= 0) return m->z;   // several callers in one frame: one answer
    m->at = t;
    const double w = 1 / kSwimTau, ff = swellRateAt(x, y);
    // smooth (23 Dec 2026, the user: "snappy, like my character wants to teleport"; "drop down slightly lower because the tide
    // will go lower in your immediate vicinity"): the spring aims at the LOWER of the water now and the swell kSwimLead s ahead
    // ([Boats] SwimSurfaceLead, 0.3), so the body starts down before a trough reaches it instead of being cut to the falling
    // water by the min() in wsDetour (a kink every trough). A rising swell is still followed exactly (target = now).
    const double T = sea::zoneClock, ahead = kSwimLead > 0 ? s + sea::swellHeight(x, y, T + kSwimLead) - sea::swellHeight(x, y, T) : s;
    const double target = (std::min)(s, ahead);
    double corr = w * w * (target - m->z) * dts + 2 * w * (ff - m->v) * dts;   // the spring's pull toward the water, critically damped
    m->v += corr;
    const double cap = kSwimRate;   // only the spring's part of the speed is capped: the swell's own speed always passes
    if (m->v - ff > cap) m->v = ff + cap; else if (m->v - ff < -cap) m->v = ff - cap;
    m->z += m->v * dts;
    return m->z;
}
static bool wsDetour(uintptr_t cmc, float* z) {
    const bool in = wsTramp(cmc, z);
    const uintptr_t upd = cmc && z && oCmcUpd >= 0 ? get<uintptr_t>(cmc + oCmcUpd) : 0;
    if (!upd) return in;
    // the UpdatedComponent's world location, read where the game's own code reads it (ComponentToWorld translation)
    const double x = get<double>(upd + 0x240), y = get<double>(upd + 0x248), zc = get<double>(upd + 0x250);
    // polish (the user: in the gut the player WALKS slowly): the swallow's gut is water for the game's swim -- the reverse of
    // a dry box -- so the game's own swim (and its swim animation) runs in there; the surface 30 m over the swimmer keeps it
    // fully under. Its breath stays full: the under-water test (uwDetour) still answers air there.
    if (swallow::gutHolds(x, y, zc)) { *z = (float)(zc + 3000); InterlockedIncrement(&wsGut); return true; }
    if (sea::dryHere(x, y, zc, 0)) { if (in) InterlockedIncrement(&wsDry); return false; }
    double s;
    if (!seaHere(x, y, zc, s)) return in;
    if (in) {
        if (fabs(*z - sea::base) > 200) return in;   // another water body (a lake, a river) answered: its own surface
        // top (23 Dec 2026, the user: floating above the water while swimming forward): the eased surface smooths the chop and
        // wakes, so in their troughs it stood over the drawn water and the game floated the body in the air. Never handed above
        // the drawn sea now: the crests stay smoothed, the troughs are followed.
        const double e = swimSurfaceEased(cmc, s, x, y);
        if (e > s) InterlockedIncrement(&wsOver);
        *z = (float)(std::min)(e, s); InterlockedIncrement(&wsSwap); return true;
    }
    const uint8_t mode = oCmcMode >= 0 ? get<uint8_t>(cmc + oCmcMode) : 0;
    if ((mode == 3 || mode == 4) && zc > sea::base - 300) {   // Falling / Swimming
        const double e4 = mode == 4 ? swimSurfaceEased(cmc, s, x, y) : s;
        if (e4 > s) InterlockedIncrement(&wsOver);
        const double es = (std::min)(e4, s);   // top: never over the drawn sea
        // a swimmer stays in while the eased water is still over it: a trough dropping away faster than the eased surface
        // follows no longer lets go of the body (that let-go was the other half of the jump). drift: and kSwimHold cm over
        // it ([Boats] SwimSurfaceHold, 40), so an overshoot off a crest never turns into a fall (Falling, then a dunk)
        const double hold = oCmcVel >= 0 && get<double>(cmc + oCmcVel + 16) > 250 ? 0 : kSwimHold;   // a jump out (> 2.5 m/s up) is let go
        // top: the hold band is measured from the drawn water, and inside it the surface handed is that water (under the body),
        // so the game's swim settles the body back onto it instead of floating it there
        if (zc < (mode == 4 ? s + hold : s)) { *z = (float)(mode == 4 ? es : (std::min)(swimSurfaceEased(cmc, s, x, y), s)); InterlockedIncrement(&wsCrest); return true; }
    }
    return false;
}
static void hookSwimSurface() {
    kSeaSurface = iniInt(INI, L"Boats", L"SeaSurfaceSwim", 1) != 0;
    kSwimTau = iniNum(INI, L"Boats", L"SwimSurfaceTau", 0.7); kSwimRate = (std::max)(10.0, iniNum(INI, L"Boats", L"SwimSurfaceRate", 400));
    kSwimHold = (std::max)(0.0, iniNum(INI, L"Boats", L"SwimSurfaceHold", 40));
    kSwimLead = (std::max)(0.0, (std::min)(1.5, iniNum(INI, L"Boats", L"SwimSurfaceLead", 0.3)));
    if (!kSeaSurface) { MT_LOG("swim surface: the game's own flat ocean (SeaSurfaceSwim=0) -- swimmers float under the drawn crests"); return; }
    const uintptr_t cMove = api->find_object("Class", "MovementComponent", "/Script/Engine");
    const uintptr_t cCmc = api->find_object("Class", "CharacterMovementComponent", "/Script/Engine");
    oCmcUpd = cMove ? off(cMove, "UpdatedComponent") : -1;
    oCmcMode = cCmc ? off(cCmc, "MovementMode") : -1;
    oCmcVel = cMove ? off(cMove, "Velocity") : -1;
    if (oCmcUpd < 0 || oCmcMode < 0) { MT_LOG("swim surface: movement fields not found (+%x/+%x) -- the game's own", oCmcUpd, oCmcMode); return; }
    static const unsigned char head[15] = {0x4C, 0x8B, 0xDC, 0x55, 0x41, 0x54, 0x41, 0x57, 0x49, 0x8D, 0xAB, 0x48, 0xFE, 0xFF, 0xFF};
    const uintptr_t fn = findCode("the character's water surface test", {0x5a6af30},
        {0x4C, 0x8B, 0xDC, 0x55, 0x41, 0x54, 0x41, 0x57, 0x49, 0x8D, 0xAB, 0x48, 0xFE, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0xA0, 0x02, 0x00, 0x00,
         0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x85, 0x60, 0x01, 0x00, 0x00,
         0x48, 0x83, 0xB9, 0xD0, 0x01, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0xE2, 0x4C, 0x8B, 0xF9});
    if (!fn) { MT_LOG("swim surface: the game's code moved -- swimmers float on the flat ocean, under the drawn crests"); return; }
    unsigned char* t = (unsigned char*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return;
    memcpy(t, head, 15);                                   // mov r11,rsp; push x3; lea rbp,[r11-1b8h]: position independent
    t[15] = 0xFF; t[16] = 0x25; memset(t + 17, 0, 4);      // jmp [rip+0] -> fn+15 (sub rsp,2a0h)
    const uintptr_t back = fn + 15; memcpy(t + 21, &back, 8);
    FlushInstructionCache(GetCurrentProcess(), t, 29);
    wsTramp = (WsFn)t;
    unsigned char p[15] = {0x48, 0xB8};                    // mov rax, detour; jmp rax; nop x3 (rax is free at entry)
    const uintptr_t to = (uintptr_t)&wsDetour; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0; memset(p + 12, 0x90, 3);
    if (api->patch_bytes(fn, p, sizeof p)) MT_LOG("swim surface: hooked (exe+0x%llx) -- swimmers float on the drawn sea (the swell's own speed fed forward, chop eased over %.1f s, correction at most %.0f cm/s), crests are water, dry hulls never swim, the gut is water", (unsigned long long)(fn - api->module_base()), kSwimTau, kSwimRate);
    else { wsTramp = nullptr; MT_LOG("swim surface: patch failed -- the game's own flat ocean"); }
}
static void hookUnderwater() {
    if (iniInt(INI, L"Boats", L"DryHullsAreAir", 1) == 0) { MT_LOG("water test: the game's own (DryHullsAreAir=0) -- dry hulls and the gut drown players"); return; }
    static const unsigned char head[16] = {0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x48, 0x8D, 0xAC, 0x24, 0x00, 0xFF, 0xFF, 0xFF};
    const uintptr_t fn = findCode("the game's under-water test", {0x5c0e410},
        {0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57, 0x48, 0x8D, 0xAC, 0x24, 0x00, 0xFF, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0x00, 0x02, 0x00, 0x00,
         0x0F, 0x29, 0xBC, 0x24, 0xE0, 0x01, 0x00, 0x00, 0x48, 0x8B, 0x05, -1, -1, -1, -1, 0x48, 0x33, 0xC4, 0x48, 0x89, 0x85, 0xD0, 0x00, 0x00, 0x00,
         0x0F, 0x28, 0xFA, 0x48, 0x8B, 0xF2, 0x48, 0x8B, 0xD9});
    if (!fn) { MT_LOG("water test: the game's code moved -- players can drown in a sub's cabin, a dry hull below the sea level and the gut"); return; }
    unsigned char* t = (unsigned char*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return;
    memcpy(t, head, 16);                                   // a store through rsp, three pushes, lea rbp,[rsp-100h]: position independent
    t[16] = 0xFF; t[17] = 0x25; memset(t + 18, 0, 4);      // jmp [rip+0] -> fn+16 (sub rsp,200h)
    const uintptr_t back = fn + 16; memcpy(t + 22, &back, 8);
    FlushInstructionCache(GetCurrentProcess(), t, 30);
    uwTramp = (UwFn)t;
    unsigned char p[16] = {0x48, 0xB8};                    // mov rax, detour; jmp rax; nop x4 (rax is free at entry)
    const uintptr_t to = (uintptr_t)&uwDetour; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0; memset(p + 12, 0x90, 4);
    if (api->patch_bytes(fn, p, sizeof p)) MT_LOG("water test: hooked (exe+0x%llx) -- dry boxes, sub cabins and the gut are air for the game (no drowning, no oxygen drain there)", (unsigned long long)(fn - api->module_base()));
    else { uwTramp = nullptr; MT_LOG("water test: patch failed -- players can drown in a sub's cabin and the gut"); }
}
// The breath float's offset in MTCharacter (not reflected): from the breath tick's "breathing off -> breath = 1.0f" store.
static int gBreathOff = -1;
static void findBreath() {
    const uintptr_t a = findCode("the character's breath tick", {0x5a86071},
        {0x83, 0x3D, -1, -1, -1, -1, 0x00, 0x45, 0x0F, 0x57, 0xC0, 0xF3, 0x0F, 0x10, 0x3D, -1, -1, -1, -1, 0x75, -1, 0xC7, 0x83, -1, -1, -1, -1, 0x00, 0x00, 0x80, 0x3F});
    const int o = a ? *(const int*)(a + 23) : -1;
    if (o > 0x800 && o < 0x4000) gBreathOff = o;
    MT_LOG("oxygen: %s", gBreathOff > 0 ? "the character's breath found (sub cabins and the gut keep it full)" : "the character's breath not found -- only the water-test hook keeps sub cabins and the gut breathable");
    if (gBreathOff > 0) MT_LOG("oxygen: MTCharacter breath at +0x%x (float, 1 = full)", gBreathOff);
}
// shortcut: local machine only -- the breath runs where the character is locally controlled, which is where this runs.
static void airSupply(uintptr_t ch) {
    static uintptr_t cMTChar = api->find_object("Class", "MTCharacter", "/Script/MotorTown");
    if (gBreathOff <= 0 || !ch || !cMTChar || !api->is_a(classOf(ch), cMTChar)) return;
    if (get<float>(ch + gBreathOff) < 1.0f) { const float one = 1.0f; wr(ch + gBreathOff, &one, 4); }
}
// 29 Dec 2026: the dedicated server's exe makes a vehicle's attachments and then destroys them as "cosmetic" (a block of exe+0x5b1d3f0 the client
// does not have), so a guest's net crane, anchor or compressor had no actor on the authority: no levers, "The host makes the levers". Ours that
// have work to do there are kept, the way a hosting player's game has them; all others go as before.
static std::vector<std::string> gKeepAtt;
static int oKeepList = -1, oKeepClass = -1;
static void serverAttachments(uintptr_t veh) {   // in place of the game's loop; game thread
    struct Arr { uintptr_t data; int num, max; };
    const Arr a = get<Arr>(veh + oKeepList);
    std::vector<uintptr_t> go;
    int kept = 0;
    for (int i = 0; a.data && i < a.num; i++) {
        const uintptr_t comp = get<uintptr_t>(a.data + 8ull * i);
        if (!comp) continue;
        const uintptr_t cls = get<uintptr_t>(comp + oKeepClass);
        const std::string n = cls ? objName(cls) : "";
        bool keep = false;
        for (const auto& k : gKeepAtt) keep = keep || !_strnicmp(n.c_str(), k.c_str(), k.size());
        if (!keep) { go.push_back(comp); continue; }
        wr(a.data + 8ull * kept++, &comp, 8);
        static std::set<std::pair<uintptr_t, int>> said;   // address + object index: a new one at a reused address is told again
        if (said.size() > 2000) said.clear();
        if (said.insert({comp, get<int>(comp + 0xC)}).second) MT_LOG("server attachments: kept %s on %s %p (attachment %d of %d)", n.c_str(), objName(classOf(veh)).c_str(), (void*)veh, i + 1, a.num);
    }
    wr(veh + oKeepList + 8, &kept, 4);
    for (uintptr_t c : go) ((void (*)(uintptr_t, bool))get<uintptr_t>(get<uintptr_t>(c) + 0x470))(c, false);   // DestroyComponent, the game's own call
}
static void hookServerAttachments() {
    if (!dedicatedServer()) return;
    std::wstring l = iniGet(INI, L"Server", L"KeepAttachments");
    if (l.empty()) l = L"BP_BT_NetCrane;BP_BT_RollNet;BP_BT_Anchor;BP_BT_DiveCompressor;BP_BT_DeckControl";   // class name starts
    for (size_t p = 0; p < l.size();) { size_t e = l.find(L';', p); if (e == std::wstring::npos) e = l.size(); if (e > p) gKeepAtt.emplace_back(l.begin() + p, l.begin() + e); p = e + 1; }
    const uintptr_t cV = api->find_object("Class", "MTVehicle", "/Script/MotorTown"), cC = api->find_object("Class", "ChildActorComponent", "/Script/Engine");
    oKeepList = cV ? off(cV, "AttachmentPartsComponents") : -1; oKeepClass = cC ? off(cC, "ChildActorClass") : -1;
    const uintptr_t at = findCode("the server's attachment removal", {0x5b1e76a},
        {0x48, 0x8B, 0x9E, -1, -1, 0, 0, 0x48, 0x63, 0x86, -1, -1, 0, 0, 0x48, 0x8D, 0x3C, 0xC3, 0x48, 0x3B, 0xDF, 0x74, 0x1C, 0x48, 0x8B, 0x0B, 0x48, 0x85, 0xC9, 0x74, 0x0B,
         0x48, 0x8B, 0x01, 0x33, 0xD2, 0xFF, 0x90, 0x70, 0x04, 0, 0, 0x48, 0x83, 0xC3, 0x08, 0x48, 0x3B, 0xDF, 0x75, 0xE4, 0x44, 0x89, 0xBE, -1, -1, 0, 0,
         0x44, 0x39, 0xBE, -1, -1, 0, 0, 0x74, 0x0E, 0x33, 0xD2, 0x48, 0x8D, 0x8E, -1, -1, 0, 0, 0xE8, -1, -1, -1, -1},
        [](uintptr_t a) { return get<int>(a + 3) == oKeepList; });   // of the eight such loops, the one over this list
    if (!at || oKeepList < 0 || oKeepClass < 0) { MT_LOG("server attachments: NOT kept (code %s, list +0x%x, class +0x%x) -- cranes and anchors stay locked for guests", at ? "found" : "not found", oKeepList, oKeepClass); return; }
    unsigned char p[17] = {0x48, 0x89, 0xF1, 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xD0, 0xEB, 81 - 17};   // mov rcx,rsi; mov rax,fn; call rax; jmp past the 81-byte block
    const uintptr_t fn = (uintptr_t)&serverAttachments; memcpy(p + 5, &fn, 8);
    MT_LOG("server attachments: %s (exe+0x%llx) -- keeping %ls", api->patch_bytes(at, p, sizeof p) ? "patched" : "the patch was REFUSED", (unsigned long long)(at - api->module_base()), l.c_str());
    // 29 Dec, two players: the crane actor came back new every few seconds. The same function then puts the attachments on LOD3UnregisterComponents; at
    // vehicle LOD 3+ they are unregistered (UE destroys a child actor then) and made anew under it, and the server's per-level vehicle budget moves a boat
    // over that line again and again. Only ours are in that list there, so the whole loop is skipped: they stay registered for the vehicle's life.
    const uintptr_t lod = findCode("the server's attachment LOD list", {0x5b1e9f2},
        {0x48, 0x8B, 0x9E, -1, -1, 0, 0, 0x48, 0x63, 0x86, -1, -1, 0, 0, 0x48, 0x8D, 0x3C, 0xC3, 0x48, 0x3B, 0xDF, 0x74, 0x29, 0x0F, 0x1F, 0x80, 0, 0, 0, 0,
         0x48, 0x8B, 0x03, 0x48, 0x8D, 0x54, 0x24, 0x20, 0x48, 0x8D, 0x8E, -1, -1, 0, 0},
        [](uintptr_t a) { static const int o = off(api->find_object("Class", "MTVehicle", "/Script/MotorTown"), "LOD3UnregisterComponents"); return get<int>(a + 3) == oKeepList && o >= 0 && get<int>(a + 41) == o; });
    const unsigned char jmp = 0xEB;   // je -> jmp
    MT_LOG("server attachments: %s", lod && api->patch_bytes(lod + 21, &jmp, 1) ? "kept registered at every vehicle LOD (not re-made)" : "the LOD list was NOT found -- cranes are re-made whenever the boat's LOD changes");
}
static void hookSummon() {
    hookServerAttachments();
    hookAiGrid();
    hookValidator();
    hookEngineStall();
    hookEngineClutch();
    hookStarterKey();
    hookBoatLod();
    hookEngineIntake();
    hookEngineGovernor();
    hookChartMarkers();
    patchStrapReach();
    hookUnderwater();
    hookSwimSurface();
    findBreath();
    // 0.7.21: the owned-summon watch (a 26 Nov diagnostic) is retired: its generic 8-push prologue now matches exactly one
    // OTHER function (exe+0x1a24e40, not the summon at +0x5c4f580), and detouring that one with this signature would crash.
    // The level clamp itself lives in the spawn check (hookValidator) and is unaffected.
    if (iniInt(INI, L"Boats", L"SummonWatch", 0) == 0) { MT_LOG("owned summon: not watched (retired diagnostic; [Boats] SummonWatch=1 brings it back)"); return; }
    static const unsigned char head[] = {0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57,
                                         0x48, 0x8D, 0xAC, 0x24, 0x58, 0xF8, 0xFF, 0xFF};
    static const unsigned char look[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30};
    uintptr_t fn = findCode("the owned summon", {0x5c4f580, 0x5683dc0, 0x5680fb0},   // the lea's frame size is a wildcard: ambiguous on a scan, so only the hints can match
                            {0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0xAC, 0x24, -1, -1, 0xFF, 0xFF});
    summonLookup = 0;
    for (uintptr_t q = fn; fn && q < fn + 0x1500 && !summonLookup; q++)   // its first call into a function starting with `look`
        if (*(const unsigned char*)q == 0xE8) {
            const uintptr_t t = q + 5 + *(const int*)(q + 1);
            uintptr_t lo = 0, hi = 0;
            if (textRange(lo, hi) && t >= lo && t + sizeof look < hi && !memcmp((const void*)t, look, sizeof look)) summonLookup = t;
        }
    if (!fn || !summonLookup) { MT_LOG("owned summon: the game's code moved -- not watched"); return; }
    MT_LOG("owned summon: the vehicle-table lookup at exe+0x%llx", (unsigned long long)(summonLookup - api->module_base()));
    unsigned char* t = (unsigned char*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return;
    memcpy(t, head, 13);                                   // the 8 pushes, position independent
    t[13] = 0xFF; t[14] = 0x25; memset(t + 15, 0, 4);      // jmp [rip+0] -> back after them
    uintptr_t back = fn + 13; memcpy(t + 19, &back, 8);
    summonTramp = (SummonFn)t;
    unsigned char p[13] = {0x48, 0xB8};                    // mov rax, detour; jmp rax; nop
    uintptr_t to = (uintptr_t)&summonDetour; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0; p[12] = 0x90;
    if (api->patch_bytes(fn, p, sizeof p)) MT_LOG("owned summon: watched (the client check)");
    else MT_LOG("owned summon: patch failed -- not watched");
}
// 23 Dec 2026 (0.7.21, the first time this fires): SpawnParams was taken at +0 and the struct's fields unchecked. Now the
// parameter is looked up, AbsoluteLocation/Rotation must be 24-byte doubles (checked from the gap to WorldDoors), and a
// boat is moved to a launch point only when the player armed the summon (Ctrl+Alt+F<Hotkey>) -- or, with [Boats]
// SummonToLaunchPoint=1, every boat request (the 11 Nov design, never run: unbounded distance, and it would also take
// dealer and bay spawns away from their bays, which now sit at the boat's waterline).
// 29 Dec 2026 (night test: a trawler bought at the prompt in its own wheelhouse: paid, the dealer's boat gone, "Failed to summon. Space
// already occupied."): BuyVehicle removes the dealer's boat, then spawns the bought one in its place with SpawnActor's rule 3 (not when
// anything overlaps) -- the buyer on board or a crate on deck is enough. For a boat the byte is 1 (always spawn) for this one call, unless
// another boat lies there. A garage call-up is another function (ServerChangeVehicle) and keeps the game's rule.
static bool keyIsBoat(uint64_t key) {
    if (!findVehicleTable()) return false;
    const uintptr_t map = vehTable + oRowMap, data = get<uintptr_t>(map);
    for (int i = 0, n = get<int>(map + 8); data && i < n; i++) {
        if (!sparseUsed(map, i) || get<uint64_t>(data + 24ull * i) != key) continue;
        const uintptr_t row = get<uintptr_t>(data + 24ull * i + 8), pv = row ? row + oPV : 0, pd = pv ? get<uintptr_t>(pv) : 0;
        for (int j = 0, m = pd ? get<int>(pv + 8) : 0; j < m; j++) {   // as in rowBoatOf: the row's own values (slot 0) say "Boat"
            if (!sparseUsed(pv, j) || get<uint16_t>(pd + 80ull * j) != 0) continue;
            const uintptr_t v = pd + 80ull * j + 8 + oPVS, sd = get<uintptr_t>(v);
            for (int k = 0, sn = get<int>(v + 8); sd && k < sn; k++) if (wideAt(sd + 16ull * k) == "Boat") return true;
        }
        return false;
    }
    return false;
}
static void spawnRule(uint64_t key, const Vec& at) {
    static uintptr_t byte = 1; static uint8_t now = 3;
    if (byte == 1) {
        const auto hits = find_sig("4C 8B CB 41 B0 03 C6 44 24 20 01 48 8B D7");   // mov r9,rbx; mov r8b,3; ... inside ServerSpawnVehicle
        byte = hits.size() == 1 ? hits[0] + 5 : 0;
        if (!byte) MT_LOG("boat purchase: the game's code moved -- a boat bought with someone or something on board may not appear");
    }
    if (!byte) return;
    uint8_t want = keyIsBoat(key) ? 1 : 3;
    for (const Ref& r : listed) {
        if (want == 3 || !alive(r) || onDisplay(r.o)) continue;
        const Tune T = tuneFor(classOf(r.o)); const Vec d = at + vec(r.o, fLoc) * -1; const double x = dot(d, vec(r.o, fFwd)), y = dot(d, vec(r.o, fRight));
        if (T.hull ? x > T.lo.x && x < T.hi.x && y > T.lo.y && y < T.hi.y && fabs(d.z) < 3000 : dot(d, d) < 500.0 * 500) { want = 3; MT_LOG("boat purchase: %s lies there -- the game's own rule", objName(classOf(r.o)).c_str()); }
    }
    if (want != now && api->patch_bytes(byte, &want, 1)) now = want;
    if (now == 1) MT_LOG("boat purchase: it appears whatever is on board");
}
static int onSpawn(uintptr_t, uintptr_t func, void* parms, void*) {
    static int oSP = -2;
    if (oSP == -2) {
        oSP = off(func, "SpawnParams");
        uintptr_t st = api->find_object("ScriptStruct", "MTVehicleSpawnParams", "/Script/MotorTown");
        if (st) { oSpKey = off(st, "VehicleKey"); oSpLoc = off(st, "AbsoluteLocation"); oSpRot = off(st, "Rotation"); }
        const int next = st ? off(st, "WorldDoors") : -1;
        const bool ok = oSP >= 0 && oSpKey >= 0 && oSpLoc >= 0 && oSpRot == oSpLoc + 24 && next >= oSpRot + 24;
        MT_LOG("ServerSpawnVehicle: SpawnParams +%d, VehicleKey +%d, AbsoluteLocation +%d, Rotation +%d -- %s", oSP, oSpKey, oSpLoc,
               oSpRot, ok ? "layout ok" : "UNEXPECTED layout, not read");
        if (!ok) oSP = -1;
    }
    if (oSP < 0) return 0;
    unsigned char* P = (unsigned char*)parms + oSP;
    capLevels(P, "ServerSpawnVehicle");
    std::string key = lower(name(*(uint32_t*)(P + oSpKey)));
    bool boat = false;
    for (auto& w : words) if (!w.empty() && key.find(w) != std::string::npos) boat = true;
    Vec at; memcpy(&at, P + oSpLoc, 24);
    spawnRule(*(uint64_t*)(P + oSpKey), at);
    if (loggingOn()) MT_LOG("spawn request %s at %.0f %.0f %.0f%s", key.c_str(), at.x, at.y, at.z, boat ? " (a boat)" : "");
    static const bool kAuto = iniInt(INI, L"Boats", L"SummonToLaunchPoint", 0) != 0;
    if (!kAuto) boat = false;
    if (takeArmed()) boat = true;
    if (!boat) return 0;
    logNear(at, "boat spawn request");
    LPoint lp;
    if (!nearestPoint(at, lp)) { MT_LOG("boat %s summoned with no launch point saved: left where the game put it", key.c_str()); return 0; }
    Vec to = lp.at;
    to.z += 300;
    Vec rot{0, lp.yaw, 0};
    memcpy(P + oSpLoc, &to, 24); memcpy(P + oSpRot, &rot, 24);
    MT_LOG("boat %s summoned to the launch point %.0f %.0f %.0f", key.c_str(), to.x, to.y, to.z);
    return 0;
}

// Server test spawn (2026-11-13, the user: make sure the plugin works on a dedicated server, with data). A server with
// no player has no boats, and an unmanned boat is the one the SERVER simulates. [Boats] ServerTestSpawn = class paths,
// comma separated (/Game/Cars/Models/Kuda/Tugboat_DC_Kuda1.Tugboat_DC_Kuda1_C, ...): on a dedicated server only, once,
// 20 s after the world has a vehicle, each is spawned at the launch point (LaunchX/Y/Z), 50 m apart, 3 m up.
// A test switch: empty by default.
static std::wstring kTestSpawn;
static bool testSpawned;
static double testAfter;
static uintptr_t findFn(const char* name, const char* owner) { return api->find_object("Function", name, owner); }
static uintptr_t loadClass(const std::wstring& path) {
    static uintptr_t fPathC = findFn("MakeSoftClassPath", "KismetSystemLibrary"), fRefC = findFn("Conv_SoftClassPathToSoftClassRef", "KismetSystemLibrary"),
                     fLoadC = findFn("LoadClassAsset_Blocking", "KismetSystemLibrary");
    if (!fPathC || !fRefC || !fLoadC || !sysCDO) return 0;
    int pIn = off(fPathC, "PathString"), pRet = off(fPathC, "ReturnValue"), rIn = off(fRefC, "SoftClassPath"), rRet = off(fRefC, "ReturnValue"),
        lIn = off(fLoadC, "AssetClass"), lRet = off(fLoadC, "ReturnValue");
    if (pIn < 0 || pRet < 0 || rIn < 0 || rRet < 0 || lIn < 0 || lRet < 0) return 0;
    alignas(16) unsigned char a[0x80] = {0}, b[0x80] = {0}, c[0x80] = {0};
    struct { const wchar_t* d; int n, m; } fs = {path.c_str(), (int)path.size() + 1, (int)path.size() + 1};
    memcpy(a + pIn, &fs, sizeof fs);
    api->process_event(sysCDO, fPathC, a);
    memcpy(b + rIn, a + pRet, 0x40 < rRet - rIn ? 0x40 : rRet - rIn);
    api->process_event(sysCDO, fRefC, b);
    memcpy(c + lIn, b + rRet, 0x40 < lRet - lIn ? 0x40 : lRet - lIn);
    api->process_event(sysCDO, fLoadC, c);
    uintptr_t got = get<uintptr_t>((uintptr_t)c + lRet);
    if (got) api->keep(got);
    return got;
}
static void serverTestSpawn() {
    if (testSpawned || kTestSpawn.empty() || !alive(ctxVeh)) return;
    if (testAfter == 0) { testAfter = now_s + 20; return; }
    if (now_s < testAfter) return;
    testSpawned = true;
    static uintptr_t fDedi = findFn("IsDedicatedServer", "KismetSystemLibrary");
    struct { uintptr_t ctx; bool ret; } d = {ctxVeh.o, false};
    if (fDedi) api->process_event(sysCDO, fDedi, &d);
    if (!d.ret) { MT_LOG("test spawn: not a dedicated server -- nothing spawned"); return; }
    uintptr_t fBegin = findFn("BeginDeferredActorSpawnFromClass", "GameplayStatics"), fFinish = findFn("FinishSpawningActor", "GameplayStatics");
    if (!fBegin || !fFinish) { MT_LOG("test spawn: spawn functions not found"); return; }
    double x = iniNum(INI, L"Boats", L"LaunchX", 0), y = iniNum(INI, L"Boats", L"LaunchY", 0), z = iniNum(INI, L"Boats", L"LaunchZ", 0);
    std::wstring list = kTestSpawn + L",";
    int k = 0;
    for (size_t a = 0, b; (b = list.find(L',', a)) != std::wstring::npos; a = b + 1) {
        std::wstring path = list.substr(a, b - a);
        while (!path.empty() && path[0] == L' ') path.erase(0, 1);
        if (path.empty()) continue;
        uintptr_t cls = loadClass(path);
        if (!cls) { MT_LOG("test spawn: class %ls did not load", path.c_str()); continue; }
        alignas(16) unsigned char p[0x100] = {0};
        double xf[12] = {0, 0, 0, 1, x + 5000.0 * k, y, z + 300, 0, 1, 1, 1, 0};
        memcpy(p + off(fBegin, "WorldContextObject"), &ctxVeh.o, 8);
        memcpy(p + off(fBegin, "ActorClass"), &cls, 8);
        memcpy(p + off(fBegin, "SpawnTransform"), xf, sizeof xf);
        p[off(fBegin, "CollisionHandlingOverride")] = 1;  // AlwaysSpawn
        api->process_event(gameplayCDO, fBegin, p);
        uintptr_t actor = get<uintptr_t>((uintptr_t)p + off(fBegin, "ReturnValue"));
        if (!actor) { MT_LOG("test spawn: %ls did not spawn", path.c_str()); continue; }
        alignas(16) unsigned char q[0x100] = {0};
        memcpy(q + off(fFinish, "Actor"), &actor, 8);
        memcpy(q + off(fFinish, "SpawnTransform"), xf, sizeof xf);
        api->process_event(gameplayCDO, fFinish, q);
        // A server holds a vehicle no player is near (its body does not simulate); switch physics on, as a nearby
        // player would, so the floating can be seen with the boat's real mass.
        static uintptr_t fSimOn = findFn("SetSimulatePhysics", "PrimitiveComponent");
        uintptr_t root = 0; api->process_event(actor, fRoot, &root);
        if (root && fSimOn) { unsigned char on[0x10] = {1}; api->process_event(root, fSimOn, on); }
        MT_LOG("test spawn: %s at %.0f %.0f %.0f, physics on", objName(classOf(actor)).c_str(), xf[4], xf[5], xf[6]);
        k++;
    }
}

// ---- fishing: the fish in the water at the grounds ----
// The user, 2026-11-18: "fishing spots where you can grab fish boxes". The grounds themselves are
// Arini2's (Fishing_Grounds_West: a single point 5 km west of Dasa, out in the open sea, that makes
// LiveFish_01 -- a boat sails out, loads there and sells at Dasa, Gapa East or Daejin). What is missing
// is the life in the water: the game has a swimming fish, BP_Fish_01_C, with a SwimBoundsExtent, a
// Speed, a TurnSpeed and a PickNewTarget function -- it wanders inside its bounds and picks a new point
// to swim to. A handful of them around the grounds makes the place a fishing ground, and it is the
// hook a net would use later.
//
// [Fishing] Grounds=x,y,z (the game's cm), Fish=0 (off), Radius=1500 (the swim bounds, cm), Class=the
// blueprint path.
static double kFishX = 0, kFishY = 0, kFishZ = 0;
static int kFishCount = 0;
static double kFishRadius = 1500;
static std::wstring kFishClass = L"/Game/Env/Blueprints/BP_Fish_01.BP_Fish_01_C";
static bool fishSpawned = false;
static uintptr_t fishCls = 0;

static Ref refOf(uintptr_t o) { return {get<int>(o + L().obj_index, -1), o}; }
// Actor has no "Destroy" to call, its function is K2_DestroyActor: until 22 Nov 2026 nothing culled was ever destroyed
// (276 schools, so 1656 fish actors, in the 16:42 session).
static void destroyActor(const Ref& r) {
    static uintptr_t fn = findFn("K2_DestroyActor", "Actor");
    unsigned char q[0x10] = {0};
    if (fn && alive(r)) api->process_event(r.o, fn, q);
}
static void noCollision(uintptr_t actor) {
    static uintptr_t fn = findFn("SetActorEnableCollision", "Actor");
    unsigned char q[0x10] = {0};
    if (fn) api->process_event(actor, fn, q);
}
// Loaded again at each use, never cached over a frame: keep() roots since loader v9, but up to v8, or after a game update
// that moved the engine's AddToRoot, it roots nothing (22 Nov 2026: the fish mesh, three crashes). Again is a lookup.
static bool fishAsked();   // softload (below): the blueprint in memory, or asked for
static bool fishClass() {
    if (!fishAsked()) return false;
    if ((fishCls = loadClass(kFishClass)) != 0) return true;
    static bool said;
    if (!said) MT_LOG("fishing: the fish class is not there (%ls) -- no fish", kFishClass.c_str());
    said = true;
    return false;
}

// The fish of one place: a handful around a point, each swimming inside its own small volume.
static void spawnFishAt(double cx, double cy, double cz, int count, double bounds, bool logIt) {
    if (!count) return;
    if (!fishAsked()) return;
    if (!fishClass()) { kFishCount = 0; return; }
    static uintptr_t fBegin = findFn("BeginDeferredActorSpawnFromClass", "GameplayStatics"),
                        fFinish = findFn("FinishSpawningActor", "GameplayStatics");
    if (!fBegin || !fFinish) { MT_LOG("fishing: the spawn functions are not there"); kFishCount = 0; return; }
    // the fish wander inside this volume around the grounds
    int oBounds = off(fishCls, "SwimBoundsExtent"), oMiddle = off(fishCls, "BoundsTransform");
    int made = 0;
    for (int i = 0; i < count; i++) {
        // a ring around the middle: the fish start spread out, and they pick their own targets
        double a = 6.283185307 * i / count, r = bounds * 0.8 * (0.4 + 0.6 * ((i * 7 % 10) / 10.0));
        double x = cx + cos(a) * r, y = cy + sin(a) * r, z = cz - 40 - bounds * 0.4 * ((i * 13 % 17) / 16.0);   // the blueprint keeps a fish at its height: so layers
        double h = a * 57.29577951 * 0.5, q[4] = {0, 0, sin(h * 3.14159265358979 / 360), cos(h * 3.14159265358979 / 360)};
        double xf[12] = {q[0], q[1], q[2], q[3], x, y, z, 0, 1, 1, 1, 0};   // rotation, translation, scale (was 0,0,1: invisible)
        alignas(16) unsigned char p[0x100] = {0};
        memcpy(p + off(fBegin, "WorldContextObject"), &ctxVeh.o, 8);
        memcpy(p + off(fBegin, "ActorClass"), &fishCls, 8);
        memcpy(p + off(fBegin, "SpawnTransform"), xf, sizeof xf);
        p[off(fBegin, "CollisionHandlingOverride")] = 1;  // AlwaysSpawn
        api->process_event(gameplayCDO, fBegin, p);
        uintptr_t actor = get<uintptr_t>((uintptr_t)p + off(fBegin, "ReturnValue"));
        if (!actor) continue;
        // before BeginPlay, which picks the first target: the middle was the world's origin, so they all left for it
        if (oBounds >= 0) { double b[3] = {bounds, bounds, bounds * 0.2}; wr(actor + oBounds, b, sizeof b); }
        if (oMiddle >= 0) { double m[3] = {cx, cy, cz}; wr(actor + oMiddle + 0x20, m, sizeof m); }   // FTransform.Translation
        alignas(16) unsigned char q2[0x100] = {0};
        memcpy(q2 + off(fFinish, "Actor"), &actor, 8);
        memcpy(q2 + off(fFinish, "SpawnTransform"), xf, sizeof xf);
        api->process_event(gameplayCDO, fFinish, q2);
        noCollision(actor);
        made++;
    }
    if (logIt) MT_LOG("fishing: %d fish in the water at %.0f %.0f %.0f (the bounds radius %.0f cm)", made, cx, cy, cz, bounds);
}

// The grounds: the fish swim in when the boat arrives.
static void spawnFish() {
    if (!kFishCount || fishSpawned) return;
    spawnFishAt(kFishX, kFishY, kFishZ, kFishCount, kFishRadius, true);
    fishSpawned = true;
}

// ---- the net: the fishing gear, put in the water and taken out again ----
// The user, 2026-11-18: "fishing spots where you can grab fish boxes", and Arini2's net: a purse-seine
// ring, 12 m across, 4 m deep, the rim at the water surface. The net is a delivery point class
// (BoaterTown_Fish_Net, an invisible clone of Farm_Corn) so the game's own spawner makes the fish
// boxes in it and the player loads them into the hold the ordinary way; the net itself is the point's
// prop (a point class cannot carry a mesh), spawned beside it.
//
// Ctrl+F6 puts a net in the water in front of the boat; Ctrl+F7 takes the nearest one out again.
// (F9 is MTNet's panel, F8 is the boats' launch point.)
static std::wstring kNetClass = L"/Game/Objects/Mission/Delivery/DeliveryPoint/Mod463009";
static std::wstring kNetMesh = L"/Game/DC/BoaterTown/SM_BT_FishNet";
static int kNetFish = 8;
struct Net { uintptr_t point = 0, mesh = 0; double x = 0, y = 0, z = 0; };
static std::vector<Net> nets;

// An asset, not a class: the net's mesh. loadClass loads a blueprint class, so the mesh needs the
// asset loader (LoadAsset_Blocking), the way the Boater Town plugin loads its meshes.
static uintptr_t lifeWorldActor();   // any living actor of the world, for softload's requests
static uintptr_t loadAsset(const std::wstring& path) {
    if (softload::gone(path)) return 0;
    static uintptr_t fPath = findFn("MakeSoftObjectPath", "KismetSystemLibrary"),
                     fRef = findFn("Conv_SoftObjPathToSoftObjRef", "KismetSystemLibrary"),   // the engine abbreviates this one only
                     fLoad = findFn("LoadAsset_Blocking", "KismetSystemLibrary");
    if (!fPath || !fRef || !fLoad || !sysCDO) return 0;
    int pIn = off(fPath, "PathString"), pRet = off(fPath, "ReturnValue"), rIn = off(fRef, "SoftObjectPath"),
        rRet = off(fRef, "ReturnValue"), lIn = off(fLoad, "Asset"), lRet = off(fLoad, "ReturnValue");
    if (pIn < 0 || pRet < 0 || rIn < 0 || rRet < 0 || lIn < 0 || lRet < 0) return 0;
    alignas(16) unsigned char a[0x80] = {0}, b[0x80] = {0}, c[0x80] = {0};
    struct { const wchar_t* d; int n, m; } fs = {path.c_str(), (int)path.size() + 1, (int)path.size() + 1};
    memcpy(a + pIn, &fs, sizeof fs);
    api->process_event(sysCDO, fPath, a);
    memcpy(b + rIn, a + pRet, 0x40 < rRet - rIn ? 0x40 : rRet - rIn);
    api->process_event(sysCDO, fRef, b);
    memcpy(c + lIn, b + rRet, 0x40 < lRet - lIn ? 0x40 : lRet - lIn);
    api->process_event(sysCDO, fLoad, c);
    uintptr_t got = get<uintptr_t>((uintptr_t)c + lRet);
    if (got) api->keep(got);
    return got;
}

static bool fishAsked() { return softload::ready(lifeWorldActor(), {kFishClass}); }

static uintptr_t spawnActorAt(uintptr_t cls, double x, double y, double z) {
    static uintptr_t fBegin = findFn("BeginDeferredActorSpawnFromClass", "GameplayStatics"),
                        fFinish = findFn("FinishSpawningActor", "GameplayStatics");
    if (!fBegin || !fFinish) return 0;
    alignas(16) unsigned char p[0x100] = {0};
    double xf[12] = {0, 0, 0, 1, x, y, z, 0, 1, 1, 1, 0};
    memcpy(p + off(fBegin, "WorldContextObject"), &ctxVeh.o, 8);
    memcpy(p + off(fBegin, "ActorClass"), &cls, 8);
    memcpy(p + off(fBegin, "SpawnTransform"), xf, sizeof xf);
    p[off(fBegin, "CollisionHandlingOverride")] = 1;   // AlwaysSpawn
    api->process_event(gameplayCDO, fBegin, p);
    uintptr_t actor = get<uintptr_t>((uintptr_t)p + off(fBegin, "ReturnValue"));
    if (!actor) return 0;
    alignas(16) unsigned char q[0x100] = {0};
    memcpy(q + off(fFinish, "Actor"), &actor, 8);
    memcpy(q + off(fFinish, "SpawnTransform"), xf, sizeof xf);
    api->process_event(gameplayCDO, fFinish, q);
    return actor;
}

// ---- sea life: schools around whoever is at sea ----
// The user, 2026-11-19: "life in the water ... fish, and further out sharks ... culled for performance ... ignoring
// static meshes, not going into them". 22 Nov 2026: "the same plane ... clusters ... radical movements ... thousands",
// then: empty stretches and rare huge schools by place and time, no fish seen spawning, the same in multiplayer.
// What lives where is sea_life.hpp's, from the world cell and the server's time, so every client has the same schools
// in the same places with nothing replicated. This file draws what is within [SeaLife] View cm of the camera:
//   a school   one instanced mesh of the game's SM_Fish_01 (no collision, no physics, no shadow)
//   animated   the [SeaLife] Animated fish nearest the camera are swapped for the game's animated fish
//   unseen     a school comes and goes only beyond its sight distance (its fish are grown from nothing there), out of
//              the camera's view, or on the far edge of sight with a 5 s fade
//   open water a spot is traced (land over it, the bed, walls round its path) with boats and players left out of it
//   limits     Schools of 16 fish or more, MaxFish fish in all, FishPerFrame moved a frame, Sharks sharks: the nearest
//              win. Schools=0 turns it all off.
static const int kFishCap = 3000, kAnimatedCap = 64, kSchoolCap = 24, kSmallCap = 16, kSharkCap = 8, kBigCap = 4;
static int kSchools = 10, kMaxFish = 2400, kAnimated = 24, kPerFrame = 2000;
static double kLifeView = 13000, kLifeClear = 800;
// r8 (2 Dec 2026, the user: Mangalia's lake and coast are "bald"). Two areas in the island's own frame (centre in game cm,
// yaw deg, half sizes in cm along the island's axes). [SeaLife.Lake]: an ellipse with its own Schools of Fish each, laid
// near its middle, where the 8 m clearance (Clear) is not asked -- the lake is 12 m deep and its bed is the island's
// terrain, which the spot survey traces like any floor. [SeaLife.Coast]: a box round the island whose school and small-
// shoal odds are Density times the open sea's (the caps -- Schools, SmallShoals, MaxFish -- still hold).
struct LifeArea {
    double cx = 0, cy = 0, c = 1, s = 0, hx = 0, hy = 0;
    bool on = false, ellipse = false;
    void local(double x, double y, double& u, double& v) const { const double dx = x - cx, dy = y - cy; u = c * dx + s * dy; v = -s * dx + c * dy; }
    bool in(double x, double y) const {
        if (!on) return false;
        double u, v;
        local(x, y, u, v);
        return ellipse ? (u / hx) * (u / hx) + (v / hy) * (v / hy) <= 1 : fabs(u) <= hx && fabs(v) <= hy;
    }
};
static LifeArea lakeArea, coastArea;
static double kCoastDensity = 2.5;
static int kLakeSchools = 6, kLakeFish = 40;
static double coastBoost(double x, double y) { return coastArea.in(x, y) ? kCoastDensity : 1; }
static double lifeClearAt(double x, double y) { return lakeArea.in(x, y) ? 0 : kLifeClear; }
static int kBig = 2;                       // the big ones in sight: whales and the big sharks
// A whale (a big one drawn over 8 m) only over water at least BigDeep cm deep, with no land, quay or pier within BigMargin
// cm and no boat launch point within it either (26 Nov 2026, the user: whales in the shallows and the harbours).
static double kBigDeep = 2500, kBigMargin = 40000;   // 9 Dec 2026: 25 m of water (was 40): a whale near enough to meet a sub
static double kBigBounds = 8000;           // how far a whale swims, cm
static uintptr_t kslCDO, fTrace;
static int pTrStart = -1, pTrEnd = -1, pTrCh = -1, pTrCx = -1, pTrRet = -1, pTrCtx = -1, pTrSelf = -1, pTrIgnore = -1;
static bool lifeTraceReady() {
    if (fTrace) return true;
    kslCDO = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    fTrace = findFn("LineTraceSingle", "KismetSystemLibrary");
    if (!kslCDO || !fTrace) { fTrace = 0; return false; }
    pTrCtx = off(fTrace, "WorldContextObject"); pTrStart = off(fTrace, "Start"); pTrEnd = off(fTrace, "End");
    pTrCh = off(fTrace, "TraceChannel"); pTrCx = off(fTrace, "bTraceComplex"); pTrRet = off(fTrace, "ReturnValue"); pTrSelf = off(fTrace, "bIgnoreSelf");
    pTrIgnore = off(fTrace, "ActorsToIgnore");
    return pTrCtx >= 0 && pTrStart >= 0 && pTrEnd >= 0 && pTrRet >= 0;
}
// Visibility channel, complex: true when anything is in the way (but `ignore`)
static bool lifeHit(const Vec& a, const Vec& b, const std::vector<uintptr_t>* ignore = nullptr) {
    alignas(16) unsigned char q[0x400] = {0};
    memcpy(q + pTrCtx, &ctxVeh.o, 8); memcpy(q + pTrStart, &a, 24); memcpy(q + pTrEnd, &b, 24);
    if (pTrCh >= 0) q[pTrCh] = 0;           // TraceTypeQuery1 = Visibility
    if (pTrCx >= 0) q[pTrCx] = 1;
    if (pTrSelf >= 0) q[pTrSelf] = 1;
    if (ignore && pTrIgnore >= 0 && !ignore->empty()) {
        struct { const uintptr_t* d; int n, m; } list = {ignore->data(), (int)ignore->size(), (int)ignore->size()};
        memcpy(q + pTrIgnore, &list, sizeof list);
    }
    api->process_event(kslCDO, fTrace, q);
    return q[pTrRet] != 0;
}
// A spot is sea only if nothing stands over it: the traces above start under water, so under the landscape they all found
// "open water" and schools spawned under the map (22 Nov 2026). The trace stops 50 cm over the surface, clear of the
// water's own volume.
static bool landOver(double x, double y, const std::vector<uintptr_t>* ignore) {
    return lifeHit(Vec{x, y, sea::base + 30000}, Vec{x, y, sea::base + 50}, ignore);
}
#include "quay_gear.hpp"
#include "stairs3.hpp"
// The water traffic: a boat that now and then crosses the sea, far out (26 Nov 2026).
#include "sea_traffic.hpp"

// Sharks (same day): only over water at least SharkDeep cm deep, up to [SeaLife] Sharks of them in sight, each the game's
// fish actor with its mesh swapped for the user's shark pack (SK_DC_Shark*, own swim loop) and scaled by SharkScale;
// a shoal of one, roaming up to SharkBounds, the same shark in the same place for everyone.
static int kSharks = 2;
static double kSharkDeep = 6000, kSharkBounds = 3000;
// The shark of a species: the game's own swimming fish with the pack's shark mesh on it, at the size it is drawn at.
static std::wstring assetPath(const std::string& p);
static void makeShark(uintptr_t fish, const sealife::Species* S, double scale) {
    static uintptr_t fComps = findFn("K2_GetComponentsByClass", "Actor"), fSetMesh = findFn("SetSkeletalMeshAsset", "SkeletalMeshComponent"),
                     fPlay = findFn("PlayAnimation", "SkeletalMeshComponent"), fScale = findFn("SetRelativeScale3D", "SceneComponent");
    static uintptr_t cSk = api->find_object("Class", "SkeletalMeshComponent", "/Script/Engine");
    if (!fComps || !cSk || !fSetMesh || !S) return;
    uintptr_t mesh = loadAsset(assetPath(S->mesh));
    uintptr_t anim = S->anim.empty() ? 0 : loadAsset(assetPath(S->anim));
    if (!mesh) { MT_LOG("sea life: the shark mesh is not there (%s)", S->mesh.c_str()); return; }
    CompsParm p = {cSk, 0, 0, 0};
    api->process_event(fish, fComps, &p);
    for (int i = 0; p.data && i < p.num && i < 8; i++) {
        uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
        if (!c) continue;
        alignas(16) unsigned char q[0x40] = {0};
        memcpy(q + off(fSetMesh, "NewMesh"), &mesh, 8);
        int pr = off(fSetMesh, "bReinitPose"); if (pr >= 0) q[pr] = 1;
        api->process_event(c, fSetMesh, q);
        if (fPlay && anim) {
            alignas(16) unsigned char r[0x20] = {0};
            memcpy(r + off(fPlay, "NewAnimToPlay"), &anim, 8); r[off(fPlay, "bLooping")] = 1;
            api->process_event(c, fPlay, r);
        }
        if (fScale) { double sc[3] = {scale, scale, scale}; alignas(16) unsigned char r[0x20] = {0}; memcpy(r + off(fScale, "NewScale3D"), sc, 24); api->process_event(c, fScale, r); }
        break;
    }
}
// Darker with depth (21 Nov 2026, user: "if you go as deep as possible it should be dimmer and dimmer ... so you would need a
// flashlight if you dive deep", and it must fit any future mod). Sunlight dies in water, other lights do not: every
// DirectionalLight (sun, moon) and SkyLight is scaled by exp(-(depth - 1 m) / [Depth] Fade cm), never under [Depth] Floor,
// from where the camera is. Each light's own value is re-read every pass, so the game's day cycle and weather keep
// driving it; at the surface it gets exactly that value back. Lamps, headlights and flashlights are untouched.
// 22 Nov 2026 c (user: "very dark and takes a while to light up"; 12:04 log: day 0.00 at noon): a write skipped as too
// small was still recorded as made, so the next pass took our dimmed value for the game's own and dimmed that again: a
// 100000 lux sun came back as 5.6. `last` is now what the light really holds, compared exactly. The depth is the camera's
// (a surfaced sub's origin is 1.6-2.5 m under), and with no camera or no sea every dimmed light is handed back.
struct DayLight { Ref r; bool sky; };
static std::vector<DayLight> dayLights;
static uintptr_t cSunComp, cSkyComp, fSkySetIntensity;
static uintptr_t cPPComp, cPPVol;
static int oPPCompSet = -1, oPPVolSet = -1;
static double kDepthFade = 1500, kDepthFloor = 0, kExposureMin = 8;
struct Dimmed { float base, last; };
struct DimmedLight { DayLight d; float base, last; };   // its own Ref: handed back even when it has left dayLights
static std::unordered_map<uintptr_t, DimmedLight> dimmed;
// 22 Nov 2026 (user: "pitch dark near the seafloor"): dimming the sun alone is undone by the auto exposure -- the eye
// adapts down to the post process's AutoExposureMinBrightness (CrispSky -1 EV100, vanilla -2), so a sun 10 stops dimmer
// still reads as a dim day. Under water by day every post process's AutoExposureMinBrightness is raised toward [Depth]
// ExposureMin with the same depth curve, so the eye cannot brighten the deep back up; at night (sun weak) it is barely
// raised, so the lamps keep the eye. Restored exactly at the surface, like the lights. Lamps themselves are untouched.
struct PPRef { Ref r; int oSet; };
static std::vector<PPRef> ppList;
static int oPPMin = -1;
static std::unordered_map<uintptr_t, Dimmed> ppDim;   // address of the float -> base / what we wrote
static float sunMaxSeen;
static int gameMoved;                                 // the game set a light we had dimmed (its day cycle, or every frame)
static void depthDark(const Vec* eye) {   // eye: the camera; null = none, or no sea -> everything is handed back
    if (oIntensity < 0 || !fSetIntensity || !sea::base) return;
    double depth = eye ? sea::base - eye->z : 0;             // cm under the still-water line
    double k = depth > 100 ? exp(-(depth - 100) / kDepthFade) : 1.0;
    if (k < kDepthFloor) k = kDepthFloor;
    auto set = [](const DayLight& d, float v) {
        struct { float v; } in{v}; if (nanguard::okF("light intensity", &in.v, 1)) api->process_event(d.r.o, d.sky && fSkySetIntensity ? fSkySetIntensity : fSetIntensity, &in);
    };
    const bool surface = k >= 0.999;
    int back = 0; float backMax = 0;
    for (auto it = dimmed.begin(); it != dimmed.end();) {
        const DimmedLight& h = it->second;
        if (!alive(h.d.r)) { it = dimmed.erase(it); continue; }   // gone: its address may be another object's next
        if (!surface) { ++it; continue; }
        if (get<float>(h.d.r.o + oIntensity) == h.last) set(h.d, h.base);   // else the game has set it since: that stands
        float now = get<float>(h.d.r.o + oIntensity);
        if (!h.d.sky && now > backMax) backMax = now;
        back++;
        it = dimmed.erase(it);
    }
    if (back) MT_LOG("depth dark: camera out of the water -- %d light(s) handed back, brightest sun/moon %.2f lux", back, backMax);
    float sunNow = 0;
    for (auto& d : dayLights) {
        if (!alive(d.r)) continue;
        uintptr_t c = d.r.o;
        float cur = get<float>(c + oIntensity);
        if (surface) { if (!d.sky && cur > sunNow) sunNow = cur; continue; }
        auto it = dimmed.find(c);
        bool moved = it != dimmed.end() && cur != it->second.last;
        if (moved) gameMoved++;
        float base = (it == dimmed.end() || moved) ? cur : it->second.base;   // the game moved it
        if (!d.sky && base > sunNow) sunNow = base;
        float want = (float)(base * k);
        if (fabsf(want - cur) > 1e-4f * (base > 1 ? base : 1)) set(d, want);
        dimmed[c] = {d, base, get<float>(c + oIntensity)};     // what it holds: the write may be skipped or refused
    }
    if (sunNow > sunMaxSeen) sunMaxSeen = sunNow;
    {   // what the game's sun and moon really hold, with the dimmer on or off (22 Nov: "Page Up and it stays pitch black")
        static double litAt; static float litWas = -1;
        bool jumped = sunNow > litWas * 2 + 1 || sunNow * 2 + 1 < litWas;
        if ((jumped && (now_s - litAt > 1 || now_s < litAt)) || now_s - litAt > 30 || now_s < litAt) {
            litAt = now_s; litWas = sunNow;
            char line[256]; int at = 0; line[0] = 0;
            for (auto& d : dayLights)
                if (alive(d.r) && at < 200) at += snprintf(line + at, sizeof line - at, " %s=%.2f", d.sky ? "sky" : "directional", get<float>(d.r.o + oIntensity));
            MT_LOG("day lights: camera %.0f m under, dimming x%.3f,%s", depth / 100, k, line);
        }
    }
    // shortcut: "day" is the sun against the brightest it was this session; a session started at night counts the moon
    // as full day until the sun first rises (only the exposure hold is affected, the dimming is not)
    double day = sunMaxSeen > 0 ? sunNow / sunMaxSeen : 1;
    double raise = (1 - k) * (day < 0 ? 0 : day > 1 ? 1 : day);
    for (auto& p : ppList) {
        if (!alive(p.r) || oPPMin < 0 || kExposureMin <= 0) continue;
        uintptr_t a = p.r.o + p.oSet + oPPMin;
        float cur = get<float>(a);
        auto it = ppDim.find(a);
        if (raise < 0.001) {
            if (it != ppDim.end()) {
                float base = fabsf(cur - it->second.last) > 1e-3f ? cur : it->second.base;
                wr(a, &base, 4);
                ppDim.erase(it);
            }
            continue;
        }
        float base = (it == ppDim.end() || fabsf(cur - it->second.last) > 1e-3f) ? cur : it->second.base;
        float want = base < kExposureMin ? (float)(base + (kExposureMin - base) * raise) : base;
        if (want != cur) wr(a, &want, 4);
        ppDim[a] = {base, want};
    }
    static double saidAt;
    if (k < 0.999 && (now_s - saidAt > 20 || now_s < saidAt)) {
        saidAt = now_s;
        float ev = 0; bool any = false;
        for (auto& p : ppList) if (alive(p.r) && oPPMin >= 0) { ev = get<float>(p.r.o + p.oSet + oPPMin); any = true; break; }
        MT_LOG("depth dark: camera %.0f m under, daylight x%.4f, %d light(s), the game re-set them %d time(s) since the last line; "
               "exposure min %s%.2f EV over %d post process(es) (day %.2f)", depth / 100, k, (int)dayLights.size(), gameMoved,
               any ? "" : "n/a ", ev, (int)ppList.size(), day);
        gameMoved = 0;
    }
}

// Darkness in the water itself (22 Nov 2026 evening, user: "the deeper you go, it should be like even darker ... forced to
// have like a flashlight", at any hour; second round: "layered ... not controlled by camera alone", "the lights are
// teleporting", the submarine's inside "water-free"). Crisp Sky's materials do the look; this only hands them, as material
// parameters: the sea's level, the 8 lamps that matter, and the cabin of the submarine at the camera (the underwater view
// leaves it dry, the sea's surface is not drawn in it). No light and no post process is written, so nothing needs handing
// back. Each client feeds its own view from what is replicated to it. [Depth] Water=0 turns it all off.
//   waterPick   on the plugin's tick: which lights and which submarine are about (slow, round-robin)
//   waterFeed   when the camera is updated: where they are NOW. The tick runs at the first ReceiveTick, before the
//               physics moved anything, and not in every frame: lamps fed from there trailed a moving sub by 1-2
//               frames (0.3 m at 30 km/h and 30 fps), which read as teleporting.
static const int kLamps = 8, kNearLamps = 64;
static const double kLampFade = 0.25;   // s a slot takes to hand over to another lamp
static bool kWaterDark = true;
static volatile LONG camUnder;   // the scan looks for new lights every 2 s instead of 5 while the camera is under
static std::vector<Ref> lampsSeen;
static uintptr_t cPointLight, cSpotLight, fUwMid, fWaterMid, fMidScalar, fMidVector;
static int oReach = -1, oUnits = -1, oInvSq = -1, oFallExp = -1, oOuterCone = -1, oInnerCone = -1, oLightColor = -1, oActorHidden = -1;
static uintptr_t fCamMgr, fCamLoc;
static Ref camMgr;   // the player's camera manager: the depth darkness, and what the sea life keeps out of
static uintptr_t lifeWorldActor() { return alive(camMgr) ? camMgr.o : alive(ctxVeh) ? ctxVeh.o : 0; }

// A light's candela as the renderer reads it (UE 5.5 Point/SpotLightComponent::ComputeLightBrightness)
static double lampCandela(double in, int units, double cosOuter, bool spot) {
    const double pi = 3.14159265358979;
    if (units == 1) return in;                                                          // candelas
    if (units == 2) return spot ? in / (2 * pi * (std::max)(1 - cosOuter, 1e-3)) : in / (4 * pi);   // lumens
    if (units == 3) return 1.2 * pow(2.0, in);                                          // EV
    return in * 16 / 10000;                                                             // unitless
}

struct Lamp { Vec at, axis; double reach, cosOuter, cosSpan, falloff, near3m, cd, rgb[3]; };
static bool readLamp(uintptr_t c, Lamp& out, bool full) {
    float in = get<float>(c + oIntensity);
    if (!(in > 0)) return false;
    uintptr_t owner = outerOf(c);
    if (owner && (get<uint8_t>(owner + oActorHidden) & 0x80)) return false;   // AActor::bHidden: a stowed torch
    bool vis = false;
    api->process_event(c, fIsVis, &vis);
    if (!vis) return false;
    out.at = vec(c, fCompLoc);
    out.reach = get<float>(c + oReach);
    const bool spot = api->is_a(classOf(c), cSpotLight) != 0;
    out.cosOuter = -2; out.cosSpan = 0.5; out.axis = {0, 0, 0};                         // a point light: lit all round
    if (spot) {
        const double deg = 3.14159265358979 / 180;
        double inner = (std::min)((std::max)((double)get<float>(c + oInnerCone), 0.0), 89.0);
        double outer = (std::min)((std::max)((double)get<float>(c + oOuterCone), inner + 0.1), 89.9);
        out.cosOuter = cos(outer * deg); out.cosSpan = cos(inner * deg) - out.cosOuter;
        if (full) out.axis = vec(c, fCompFwd);
    }
    out.cd = lampCandela(in, get<uint8_t>(c + oUnits), out.cosOuter, spot);
    out.falloff = 0; out.near3m = out.cd;   // near3m: the candela it is worth when ranking
    if (!(get<uint8_t>(c + oInvSq) & 1)) {  // exponent falloff (every MTVehicleHeadLight): Intensity is lux
        double fe = floor((std::min)((std::max)((double)get<float>(c + oFallExp), 0.0), 64.0) + 0.5);
        double q = 300 / (std::max)(out.reach, 301.0);
        out.falloff = fe + 1; out.cd = in; out.near3m = in * 9 * pow(1 - q * q, fe);
    }
    if (full) {
        uint32_t bgra = get<uint32_t>(c + oLightColor);   // shortcut: no colour temperature, add it if torches look cold
        for (int i = 0; i < 3; i++) out.rgb[i] = pow(((bgra >> (16 - 8 * i)) & 255) / 255.0, 2.2);
    }
    return true;
}

// The eight slots. A lamp keeps its slot while it matters (half as much again to take it away), a change of lamp fades
// over kLampFade, a switch takes effect at once: off = gone, on = full, as the real light does.
struct NearLamp { Ref r; bool lit; };       // lit: as of the last feed
struct LampSlot { Ref r; double gain; };
struct LampRank { Ref r; double score; bool switchedOn; };
static void slotLamps(LampSlot (&slot)[kLamps], std::vector<LampRank>& lit, double step) {
    auto same = [](const Ref& a, const Ref& b) { return a.o == b.o && a.idx == b.idx; };
    for (auto& l : lit)
        for (auto& s : slot) if (s.r.o && same(s.r, l.r)) l.score *= 1.5;
    std::stable_sort(lit.begin(), lit.end(), [](const LampRank& a, const LampRank& b) { return a.score > b.score; });
    const size_t top = (std::min)(lit.size(), (size_t)kLamps);
    for (auto& s : slot) {
        if (!s.r.o) continue;
        size_t at = 0;
        while (at < lit.size() && !same(lit[at].r, s.r)) at++;
        if (at == lit.size()) { s = {}; continue; }             // switched off or gone
        s.gain += at < top ? step : -step;
        if (s.gain > 1) s.gain = 1;
        if (s.gain <= 0) s = {};
    }
    for (size_t i = 0; i < top; i++) {
        LampSlot* free = nullptr;
        bool has = false;
        for (auto& s : slot) {
            if (s.r.o && same(s.r, lit[i].r)) has = true;
            if (!s.r.o && !free) free = &s;
        }
        if (has) continue;
        if (!free && lit[i].switchedOn) {                        // a switch waits for no fade: it takes the weakest's slot
            size_t worst = top;
            for (auto& s : slot) {
                size_t at = 0;
                while (at < lit.size() && !same(lit[at].r, s.r)) at++;
                if (at >= worst && at < lit.size()) { worst = at; free = &s; }
            }
        }
        if (free) *free = {lit[i].r, lit[i].switchedOn ? 1.0 : (std::min)(step, 1.0)};
    }
}

static Ref waterBody, drySub;
static Ref drySubRef() { return drySub; }

// Dry interiors of every boat (23 Nov 2026, user: the sub's dry cabin "is perfect", now no water inside any hull: the
// tug's loading bay, the ships, the yachts). Crisp Sky's water clip drops the sea's surface inside up to kDryBoxes
// boxes, three vectors each: DryBox<A..>C = centre (world) + half length, F = forward + half width, U = up + half
// height (C.w 0 = off). The boxes are the boat's own (vehicle cm, bow +X): its row's VectorValues after the hull box
// (vehicles_boats.json "dry", dc_work/boats_r13/dry_boxes.py fits them to the hull's sections), or [Boats.<Class>] Dry=
// xmin,xmax,ymin,ymax,zmin,zmax|... over the row. Nearest boats first, whole boats only, within [Depth] DryMeters (400).
struct DryBoat { Ref r; std::vector<std::pair<Vec, Vec>> box; };
// 27 Nov 2026: the count follows the material. kDryCap is the most this build can name and hold; [Depth] DryBoxes (64, what
// Crisp Sky's water clip takes since 27 Nov; 24 before) is how many the material takes, and at the first write it is cut again to the boxes
// whose parameter names the game knows -- so an older Crisp Sky never gets a box it cannot clip.
static const int kDryCap = 64;
static int kDryBoxes = 64;
// the material's parameter for box i, vector j (C/F/U): DryBoxA..DryBoxZ, then two letters, DryBoxAA (26) .. DryBoxBL (63)
static bool dryBoxName(int i, int j, char (&name)[32]) {
    if (i < 0 || i >= kDryCap) return false;
    if (i < 26) snprintf(name, sizeof name, "DryBox%c%c", 'A' + i, "CFU"[j]);
    else snprintf(name, sizeof name, "DryBox%c%c%c", 'A' + i / 26 - 1, 'A' + i % 26, "CFU"[j]);
    return true;
}
static double kDryRange = 40000;
// waves3 (Crisp Sky: every water pixel runs the boxes, twice; 22 boats at the harbour filled all 64): only the boats
// within [Depth] DryBoxMeters (130) of the camera get boxes, still packed from A. DryMeters stays the outer limit.
static double kDryBoxRange = 13000;
static std::vector<DryBoat> dryBoats;
static std::vector<std::pair<Vec, Vec>> dryBoxesOf(uintptr_t cls) {
    struct Got { uint64_t who = 0; DWORD at = 0; std::vector<std::pair<Vec, Vec>> box; };
    static std::unordered_map<uintptr_t, Got> got;    // game thread; asked again every 5 s (the row may come late, the ini be edited)
    Got& g = got[cls];
    if (g.who == whoIs(cls) && GetTickCount() - g.at < 5000) return g.box;
    g.who = whoIs(cls); g.at = GetTickCount() | 1; g.box.clear();
    std::string bare = objName(cls);
    if (bare.size() > 2 && bare.compare(bare.size() - 2, 2, "_C") == 0) bare.resize(bare.size() - 2);
    wchar_t b[2048] = {0};
    GetPrivateProfileStringW((L"Boats." + std::wstring(bare.begin(), bare.end())).c_str(), L"Dry", L"", b, 2048, iniPath(INI).c_str());
    for (wchar_t *ctx = nullptr, *t = wcstok_s(b, L"|", &ctx); t; t = wcstok_s(nullptr, L"|", &ctx)) {
        double q[6];
        if (swscanf_s(t, L"%lf,%lf,%lf,%lf,%lf,%lf", &q[0], &q[1], &q[2], &q[3], &q[4], &q[5]) == 6 && q[1] > q[0] && q[3] > q[2] && q[5] > q[4])
            g.box.push_back({{q[0], q[2], q[4]}, {q[1], q[3], q[5]}});
    }
    if (g.box.empty()) g.box = rowBoatOf(cls).dry;
    return g.box;
}
// On the tick: which boats are near enough, nearest first, as long as all their boxes fit
static void dryFind(const Vec* eye, const std::vector<Ref>& boats) {
    std::vector<std::pair<double, DryBoat>> close;
    for (auto& r : boats) {
        if (!inWorld(r)) continue;   // tug2 r5: a vehicle the game took out of the world cuts no water
        Vec d = vec(r.o, fLoc) + *eye * -1.0;
        double cm = sqrt(dot(d, d));
        if (cm > kDryRange || cm > kDryBoxRange) continue;
        auto box = dryBoxesOf(classOf(r.o));
        if (!box.empty()) close.push_back({cm, {r, std::move(box)}});
    }
    std::sort(close.begin(), close.end(), [](const std::pair<double, DryBoat>& a, const std::pair<double, DryBoat>& b) { return a.first < b.first; });
    dryBoats.clear();
    size_t used = 0;
    for (auto& n : close) {
        if (used + n.second.box.size() > (size_t)kDryBoxes) continue;   // shortcut: a far boat with fewer boxes may still fit
        used += n.second.box.size();
        dryBoats.push_back(std::move(n.second));
    }
}
static std::vector<NearLamp> nearLamps;

// On the tick (under the lock). `boats` = the listed boats.
static void waterFind(const Vec* eye, const std::vector<Ref>& boats) {
    const double under = eye && sea::base ? sea::base - eye->z : -1e9;   // cm under the still sea
    InterlockedExchange(&camUnder, under > 0);
    drySub = {};
    if (!kWaterDark || !fUwMid || !eye || !sea::base || !alive(oceanRef)) return;
    if (!alive(waterBody)) {
        uintptr_t body = 0;
        api->process_event(oceanRef.o, fBodyComp, &body);
        if (!body) return;
        waterBody = {get<int>(body + L().obj_index, -1), body};
    }
    // the submarine whose cabin may be dry (shortcut: one hull, the material knows its shape; a second sub model needs its own)
    double nearest = 3000;
    static std::unordered_map<uintptr_t, bool> explorer;
    for (auto& r : boats) {
        if (!alive(r)) continue;
        uintptr_t cls = classOf(r.o);
        auto it = explorer.find(cls);
        if (it == explorer.end()) it = explorer.emplace(cls, objName(cls).rfind("Sub_Explorer", 0) == 0).first;
        if (!it->second) continue;
        Vec d = vec(r.o, fLoc) + *eye * -1.0;
        double cm = sqrt(dot(d, d));
        if (cm < nearest) { nearest = cm; drySub = r; }
    }
    dryFind(eye, boats);
    if (under < -1000) return;

    // The lights about, switched on or not: waterFeed asks these every frame, so a switch shows in the same frame (asking
    // only the lap took 1.65 s on average with 6,960 lights: the sea agent's "interior light waits a second").
    // A lap over every loaded one, 120 a frame (2 s for 7,000 at 30 fps); the nearest within 30 m always make the 64.
    static std::vector<Ref> lap;
    static std::vector<std::pair<double, Ref>> found;
    static size_t at;
    if (at >= lap.size()) {
        std::sort(found.begin(), found.end(), [](const std::pair<double, Ref>& a, const std::pair<double, Ref>& b) { return a.first < b.first; });
        if (found.size() > (size_t)kNearLamps) found.resize(kNearLamps);
        std::vector<NearLamp> next;
        for (auto& f : found) {
            bool was = true;                                     // not seen before: fades in
            for (auto& n : nearLamps) if (n.r.o == f.second.o && n.r.idx == f.second.idx) was = n.lit;
            next.push_back({f.second, was});
        }
        if (!lap.empty()) nearLamps.swap(next);
        found.clear();
        lap = lampsSeen;                                         // a copy: the scan may swap the list in mid-lap
        at = 0;
    }
    // a light that has only just appeared (a torch taken out) doesn't wait for its turn in the lap
    static std::vector<Ref> known, fresh;
    static const Ref* knownFrom;
    if (lampsSeen.data() != knownFrom) {                         // the scan swapped a new list in; both are in index order
        knownFrom = lampsSeen.data();
        fresh.resize(lampsSeen.size());
        fresh.erase(std::set_difference(lampsSeen.begin(), lampsSeen.end(), known.begin(), known.end(), fresh.begin(),
                                        [](const Ref& a, const Ref& b) { return a.idx != b.idx ? a.idx < b.idx : a.o < b.o; }),
                    fresh.end());
        known = lampsSeen;
        for (size_t i = 0; fresh.size() < 64 && i < fresh.size(); i++) {
            if (!alive(fresh[i])) continue;
            Vec d = vec(fresh[i].o, fCompLoc) + *eye * -1.0;
            if (dot(d, d) > 3000.0 * 3000.0) continue;
            bool have = false;
            for (auto& n : nearLamps) have = have || (n.r.o == fresh[i].o && n.r.idx == fresh[i].idx);
            if (have) continue;
            nearLamps.push_back({fresh[i], false});
            found.push_back({0, fresh[i]});
        }
    }
    const int aFrame = nearLamps.empty() ? 300 : 120;            // nothing known yet (a teleport, a first dive): quicker
    for (int n = 0; n < aFrame && at < lap.size(); n++, at++) {
        if (!alive(lap[at])) continue;
        const uintptr_t c = lap[at].o;
        Vec d = vec(c, fCompLoc) + *eye * -1.0;
        double cm = sqrt(dot(d, d)), reach = get<float>(c + oReach);
        if (cm < reach + 8000) found.push_back({cm < 3000 ? cm / 3000 : 1 + cm / (1 + reach / 2000), lap[at]});
    }
}

// When the camera is updated: after the physics, before the frame is drawn. Game thread, no lock: what it reads is
// written on the game thread (waterPick) or is a Ref that alive() checks.
static double feedAt, feedMs, pickMs;   // the cost, for the log
static int feeds, picks;
// 30 Nov 2026 (moretuning-1e: a 2.3 s game-thread freeze the first time the camera came within 10 m of the sea, twice,
// stack loader -> waterFeed): the one-shot block below asked api->name_index ~210 times on the game thread (Dark Sea Z,
// the DarkLamp*, DryCabin* and 64 x 3 DryBox names), and each one walks the whole FName pool. They are looked up here
// instead, on the plugin's own scan thread (the walk only reads the pool, guarded), every 5 s until the material's names
// are there; waterFeed takes the ids when they are ready.
static volatile LONG waterNamesReady, waterNamesFailed;
static uint32_t wnSea, wnLamp[kLamps][3], wnDry[3], wnBox[kDryCap][3];
static int wnNamed;
static void resolveWaterNames() {   // the scan thread
    if (InterlockedCompareExchange(&waterNamesReady, 0, 0)) return;
    static const char* kinds[3] = {"Pos", "Axis", "Color"};
    static const char* cabin[3] = {"DryCabinOrigin", "DryCabinFwd", "DryCabinUp"};
    uint32_t seaName = (uint32_t)api->name_index("Dark Sea Z");
    bool ok = seaName != 0;
    for (int i = 0; ok && i < kLamps; i++)
        for (int j = 0; ok && j < 3; j++) {
            char name[32];
            snprintf(name, sizeof name, "DarkLamp%c%s", 'A' + i, kinds[j]);
            ok = (wnLamp[i][j] = (uint32_t)api->name_index(name)) != 0;
        }
    if (!ok) { InterlockedExchange(&waterNamesFailed, 1); return; }
    for (int i = 0; i < 3; i++) wnDry[i] = (uint32_t)api->name_index(cabin[i]);      // 0 with an older Crisp Sky
    int named = 0;   // boxes with all three names known, counted from A: the material's own count
    const int want = kDryBoxes;
    for (int i = 0; i < want; i++) {
        bool all = true;
        for (int j = 0; j < 3; j++) {
            char name[32];
            wnBox[i][j] = dryBoxName(i, j, name) ? (uint32_t)api->name_index(name) : 0;
            all = all && wnBox[i][j];
        }
        if (!all) break;
        named++;
    }
    wnNamed = named;
    wnSea = seaName;
    InterlockedExchange(&waterNamesReady, 1);   // after the ids: waterFeed reads them only once this is set
}
// ---- wake trail (30 Nov 2026: round 2, wake2, wake3). wake3 after the user's second look ("realism"): the wake is
// made at the BOW and travels aft along the hull, not dropped at the stern; thin arms at the hull's own waterline beam
// that open at the Kelvin angle once the stern has passed; a modest centre streak from the propeller wash; a life that
// scales with the hull; and swimmers' splashes and thin trails in the same ring.
//
// A ring of the 32 newest points, written to the ocean's surface material, four vectors a slot (<L>: A..Z, AA..AF):
//   Wake<L>P = (x, y, server time s, arm width cm)       a boat: its BOW waterline point; arm width = the thin line each
//                                                        bow-wave arm is drawn with; 0 = an empty slot, draw nothing
//   Wake<L>Q = (heading x, heading y, speed cm/s, arm strength 0..2)
//   Wake<L>R = (chain id, previous slot, length cm, waterline beam cm)
//              previous slot: the slot of the point before it in the same chain (-1 = the chain starts here); draw the
//              segment only if that slot still carries the same chain id and an earlier time (the ring reuses slots)
//   Wake<L>S = (type, centre strength 0..1, life s, spread)    type 0 a boat, 1 a swimmer, 2 a splash; spread (wake4) =
//              tan of the arms' visible half-angle behind the stern (0.354 = Kelvin's 19.47 deg; 0 = use 0.354)
//   WakeTime  = the server clock
// How to draw a boat chain (type 0), for a point of age a = WakeTime - P.z, run s = Q.z * a since it was the bow:
//   arms: two thin lines (width P.w, strength Q.w) at +-half(s) to each side of the chain's path, where
//         half(s) = R.w/2 * saturate(s / (0.25 R.z))                 while the hull is still passing it (s < R.z)
//         half(s) = R.w/2 + (s - R.z) * S.w                          behind the stern (the wedge opens, S.w = its spread)
//   centre: behind the stern only (s > R.z), a streak R.w * 0.35 wide, strength S.y (propeller wash)
//   fade: 1 - a / S.z
// A swimmer (type 1): a thin trail on its path, width P.w, strength Q.w, no arms; R.z/R.w the body (180 / 50 cm).
// A splash (type 2): a ring at P, radius P.w growing with age to 2x, strength Q.w (the impact), life S.z; no chain.
// A boat lays a point every clamp(0.3 x its length, 4 m, 40 m) of bow travel, only while the hull pierces the surface
// (none in the air, none for a submerged submarine), at 2 m/s held for 1 s, not in its first 5 s; a jump, dive, stop or
// teleport ends the chain, a landing after 0.3 s in the air lays a strength-2 point that starts a new one. Arm width and
// beam come from the waterline contact (beam x the share of columns the surface cuts), never more than the hull's beam.
// Dead slots are all zeros, all four vectors.
static const int kWakeSlots = 32;
struct WakePt { float p[4], q[4], r[4], s[4]; };
static WakePt wakeRing[kWakeSlots];   // zero-initialised: every slot starts empty
static int wakeNext;            // the slot the next point goes in
static int wakeDirty = -1;      // -1 nothing new, else a slot to write; -2 several: all of them
static int wakeChains;          // the last chain id handed out
static volatile LONG wakeNamesReady;
static uint32_t wnP[kWakeSlots], wnQ[kWakeSlots], wnR[kWakeSlots], wnS[kWakeSlots], wnTime, wnLift, wnBow, wnCurve, wnSwept, wnSide;   // wnLift: WakeLift, the material displaces the water by the wakes
static void resolveWakeNames() {   // the scan thread
    if (InterlockedCompareExchange(&wakeNamesReady, 0, 0)) return;
    uint32_t t = (uint32_t)api->name_index("WakeTime");
    if (!t) return;
    for (int i = 0; i < kWakeSlots; i++) {
        char l[3] = {0}, n[32];
        if (i < 26) l[0] = (char)('A' + i); else { l[0] = (char)('A' + i / 26 - 1); l[1] = (char)('A' + i % 26); }
        snprintf(n, sizeof n, "Wake%sP", l); wnP[i] = (uint32_t)api->name_index(n);
        snprintf(n, sizeof n, "Wake%sQ", l); wnQ[i] = (uint32_t)api->name_index(n);
        snprintf(n, sizeof n, "Wake%sR", l); wnR[i] = (uint32_t)api->name_index(n);
        snprintf(n, sizeof n, "Wake%sS", l); wnS[i] = (uint32_t)api->name_index(n);   // 0 with an older Crisp Sky
    }
    wnLift = (uint32_t)api->name_index("WakeLift");
    wnBow = (uint32_t)api->name_index("WakeBow");
    wnCurve = (uint32_t)api->name_index("WakeCurve");   // tug2 r3: Crisp Sky CRISP_WAKE18 (curved, wider, steadier pushed water) -- wakeHeight follows it   // boatfx: Crisp Sky CRISP_WAKE17 (bow wave, smooth birth) -- wakeHeight follows it
    wnSwept = (uint32_t)api->name_index("WakeSwept");   // water3: Crisp Sky CRISP_WAKE19 (one continuous track frame) -- wakeHeight follows it
    wnSide = (uint32_t)api->name_index("WakeSide");   // water4: Crisp Sky CRISP_WAKE20 (the hull's whole length) -- wakeHeight follows it, wakeNote packs the stations' push
    wnTime = t;
    InterlockedExchange(&wakeNamesReady, 1);
}
// Displaced wakes (15 Dec 2026, WavesLab round 2): the water's own height behind a boat, from the same ring the material
// draws it from (Crisp Sky wave_zones.WAKE_LIFT_HLSL -- keep the two formulas identical). Per boat segment (older slot j
// -> newer slot i of one chain), only behind the stern (run s > hull length, so a hull never rides its own bow wave):
//   arms: a ridge with a trough each side (Ricker) at h = beam/2 + (s - len) spread off the track, width wr growing aft
//   transverse: cos(g / v^2 (s - len)) between the arms, Kelvin's transverse wavelength
// amp = arm strength x clamp(0.03 len, 8, 90) cm, x (1 - age / life)^2, / sqrt(1 + (s - len) / len). On only while the
// material names WakeLift, so nothing rides a wake nobody sees.
// r12 (21 Dec 2026): who laid each slot (the boat sailed when it was written), so a boat never rides its own rings and
// wakes -- the user: "the ring must NOT shove the boat that made it" -- and the lift gain, the material's WakeLift scalar
// (fed every frame, so the two stay one number): [Boats] WakeLiftGain (1.4: ships' bow waves rock the boats near them)
static uintptr_t slotSrc[kWakeSlots];
static double kLiftGain = 1.4;
static double wakeHeight(double x, double y, double when) {
    double z = 0;
    for (int i = 0; i < kWakeSlots; i++) {
        if (gSailing && slotSrc[i] == gSailing) continue;   // r12: its own
        const WakePt& w = wakeRing[i];
        // r9 (21 Dec 2026): an impact ring (type 3) -- Crisp Sky CRISP_RING's WAKE_LIFT_HLSL branch, keep identical
        if (w.p[3] > 0 && w.s[0] > 2.5) {
            const double rt = when - w.p[2], ra = rt / (std::max)((double)w.s[2], 0.1);
            if (ra >= 0 && ra < 1) {
                const double rrad = w.p[3] + w.q[2] * rt, rwid = w.r[2] * (1 + ra);
                const double rx = (hypot(x - w.p[0], y - w.p[1]) - rrad) / (std::max)(rwid, 1.0);
                if (fabs(rx) < 3) z += w.q[3] * (1 - ra) * (1 - ra) * sqrt(w.p[3] / rrad) * (1 - rx * rx) * exp(-rx * rx);
            }
            continue;
        }
        if (w.p[3] <= 0 || (wnSide ? fabs(w.s[0]) >= 0.5 : w.s[0] != 0)) continue;   // water4: a boat's S.x carries its bow push in (-0.45, 0.45)
        if (hypot(x - w.p[0], y - w.p[1]) > w.q[2] * w.s[2] + 12000.0 + (wnSide ? w.r[3] : 0.0)) continue;   // the shader's same early out
        const int j = (int)w.r[1];
        if (j < 0 || j >= kWakeSlots) continue;
        const WakePt& o = wakeRing[j];
        if (o.p[3] <= 0 || o.r[0] != w.r[0] || o.p[2] >= w.p[2]) continue;
        const double ax = o.p[0], ay = o.p[1], vx = w.p[0] - ax, vy = w.p[1] - ay, L2 = vx * vx + vy * vy;
        if (L2 < 1 || L2 > 9000.0 * 9000.0) continue;   // r11 (18 Dec 2026): ship segments up to 90 m; = Crisp Sky WAKE7 lift (8.1e7)
        if (wnSwept) {   // water3 (25 Dec 2026) = Crisp Sky CRISP_WAKE19's WAKE_LIFT_HLSL -- keep identical (dc_work/waves/wake19_preview.py).
            // The user: sharp "pyramids" near ships, circles behind them. Each segment drew the slab across ITSELF, so where
            // the track bends neighbours overlapped (the ridge twice, sharp-edged) or left a notch, and on a turn every slab's
            // inner side ran through the turn's centre: the inner arm became a ring. Now the cut at each point is the plane
            // across its stored heading (Q.xy), shared by the two segments meeting there, turning with the heading between
            // them (u solves dot(P - C(u), q(u)) = 0): each water point belongs to one segment, s and r are continuous. On the
            // inner side of a turn only out to the turn radius. Ridge width from Kelvin's divergent wavelength
            // (2/3 x 2 pi U^2/g, <= 2 hull lengths, >= 1.5 m: wider than the water mesh's vertex spacing), the arm decays as
            // r^-1/3 (divergent waves), the transverse crests are Kelvin's curved ones.
            const double vl = sqrt(L2);
            double qax = o.q[0], qay = o.q[1], qbx = w.q[0], qby = w.q[1];
            if (qax * qax + qay * qay <= 0.25) { qax = vx / vl; qay = vy / vl; }
            if (qbx * qbx + qby * qby <= 0.25) { qbx = vx / vl; qby = vy / vl; }
            if (vx * qax + vy * qay <= 0 || vx * qbx + vy * qby <= 0) continue;
            const double pax = x - ax, pay = y - ay, c0 = pax * qax + pay * qay;
            if (c0 < 0 || (x - w.p[0]) * qbx + (y - w.p[1]) * qby >= 0) continue;
            const double dqx = qbx - qax, dqy = qby - qay, c1 = pax * dqx + pay * dqy - (vx * qax + vy * qay), c2 = -(vx * dqx + vy * dqy);
            const double sq = sqrt((std::max)(c1 * c1 - 4 * c2 * c0, 0.0)), qq = -0.5 * (c1 + (c1 >= 0 ? sq : -sq));
            const double u1 = fabs(qq) > 1e-9 ? c0 / qq : 0.0, u2 = fabs(c2) > 1e-9 ? qq / c2 : 2.0;
            const double u = (std::min)(1.0, (std::max)(0.0, u1 >= 0 && u1 <= 1 ? u1 : u2));
            double nx = qax + u * dqx, ny = qay + u * dqy; const double nl = (std::max)(hypot(nx, ny), 1e-6); nx /= nl; ny /= nl;
            const double dx = x - (ax + u * vx), dy = y - (ay + u * vy), r = sqrt(dx * dx + dy * dy);
            const double tn = qax * qby - qay * qbx, rt = vl / (std::max)(fabs(tn), 1e-4);
            const double cr = nx * dy - ny * dx, sgn = cr >= 0 ? 1.0 : -1.0;
            const double tp = cr * tn > 0 ? (std::min)(1.0, (std::max)(0.0, (rt - r) / (0.3 * rt))) : 1.0;
            const double age = when - (o.p[2] + u * (w.p[2] - o.p[2])), life = w.s[2];
            if (age < 0 || age >= life) continue;
            const double spd = o.q[2] + u * (w.q[2] - o.q[2]), len = w.r[2] > 100 ? w.r[2] : 100, beam = w.r[3];
            const double s = spd * age;
            if (s <= 0) continue;
            const double rs = (std::min)(1.0, s / (0.4 * len)), ramp = rs * rs * (3 - 2 * rs), bt = s - len, btp = bt > 0 ? bt : 0.0;
            const double spread = w.s[3] > 0 ? w.s[3] : 0.354;
            const double h = 0.5 * beam * sin(1.5707963 * (std::min)(1.0, s / (0.35 * len))) + btp * spread;
            const double vv = spd > 300 ? spd : 300;
            // water5 (25 Dec 2026, the user: the 145 m container ship "barely makes waves", a thin wake): a big hull's push grows
            // with it. size = 0 up to a 30 m hull, 1 from 120 m: the strength floor + 0.5 size sat(Fr / 0.2), the height cap
            // 60 + 60 size cm, the ridge at least 3% of the hull wide, the transverse waves full from Fr 0.4 - 0.15 size. Tugs and
            // small boats (size 0) are unchanged. CRISP_WAKE20, keep identical.
            const double size = wnSide ? (std::min)(1.0, (std::max)(0.0, (len - 3000.0) / 9000.0)) : 0.0;
            const double lam = (std::max)(600.0, (std::min)(4.18879 * vv * vv / 980.0, 2.0 * len));
            const double wr0 = (std::min)(800.0, (std::max)({150.0, 0.25 * lam, wnSide ? 0.03 * len : 0.0}));
            const double wr = wr0 * (1 + (std::min)(s / (2 * len), 1.5));
            // water4 (25 Dec 2026) = Crisp Sky CRISP_WAKE20 -- keep identical (dc_work/waves/wake20_preview.py). The user: steering a
            // long ship, the waves should come from its whole length. Each point carries the speed of its hull's bow and stern
            // stations along the hull's right (yaw rate x arm + the hull's own drift), packed in S.x / P.w (wakeNote). Per side
            // of the track: the strongest push raises a crest at the hull side once the hull has passed, carried out at the
            // group speed of the Kelvin divergent wavelength; the other side's push leaves a trough hugging the hull. A hull
            // moving bluntly (sideways: band across the motion R.w > R.z) piles a crest along its whole leading face and leaves a
            // trough behind its trailing face. All 0 for a hull that only goes straight ahead, so then this is WAKE19 exactly.
            const double cg = 0.5 * sqrt(980.0 * lam / 6.2831853), aS = (std::max)(0.0, age - 0.5 * len / vv);
            const double hs = 0.5 * beam + cg * aS, wrs = (std::max)(wr0, 0.25 * cg * len / vv);
            const bool kelv = r <= h + 3 * wr;
            if (!wnSide ? !kelv : (r > (std::max)({h + 3 * wr, hs + 3 * wrs, 0.5 * beam + 3 * wr0}))) continue;
            const double f = 1 - age / life, fr = spd / sqrt(980.0 * len);
            const double qs = (std::max)((double)w.q[3], 0.5 * (std::min)(1.0, fr / 0.35) + 0.5 * size * (std::min)(1.0, fr / 0.2));
            const double amp = qs * (std::max)(6.0, (std::min)(0.02 * len, 60.0 + 60.0 * size)) * (fr > 0.6 ? (std::max)(0.35, 0.6 / fr) : 1.0) * f * f * ramp;
            const double d = (r - h) / wr;
            const double trans = bt > 0 ? 0.5 * amp / sqrt(1 + bt / len) * (std::min)(1.0, fr / (0.4 - 0.15 * size)) * (std::min)(1.0, 0.36 / (std::max)(fr * fr, 1e-4))
                                          * cos(980.0 / (vv * vv) * 0.5 * (s + sqrt((std::max)(s * s - 4 * r * r, 0.0)))) * exp(-(r * r) / (h * h + 1)) * (std::min)(1.0, bt / len) : 0.0;
            double side = 0;
            if (wnSide) {
                auto unpack = [](double t) { t = (std::min)(0.999, (std::max)(-0.999, t)); return 500.0 * 0.5 * log((1 + t) / (1 - t)); };
                const double vbo = unpack(o.s[0] / 0.45), vbw = unpack(w.s[0] / 0.45);
                const double vso = unpack((o.p[3] - floor(o.p[3]) - 0.5) / 0.49), vsw = unpack((w.p[3] - floor(w.p[3]) - 0.5) / 0.49);
                const double vb = vbo + u * (vbw - vbo), vs = vso + u * (vsw - vso);
                const double push = (std::max)({sgn * vb, sgn * vs, 0.0}), lee = (std::max)({-sgn * vb, -sgn * vs, 0.0});
                const double cap = (std::min)(60.0 + 60.0 * size, 0.02 * (std::max)(len, beam));
                const double As = (std::min)(cap, 1.5 * push * push / 1960.0) * f * f * ramp * (wr0 / wrs) / sqrt(1 + cg * aS / len);
                const double Al = (std::min)(cap, 1.5 * lee * lee / 1960.0) * f * ramp * exp(-age * vv / len);
                const double ds = (r - hs) / wrs, dl = (r - 0.5 * beam) / wr0;
                double bl = (std::min)(1.0, (std::max)(0.0, (beam / len - 0.5) / 1.5)); bl = bl * bl * (3 - 2 * bl);
                side = (As * (1 - ds * ds) * exp(-ds * ds) - 0.5 * Al * exp(-dl * dl)) * (1 - bl);
                const double sf = bl * wr0, Af = (std::min)(cap, 1.5 * spd * spd / 1960.0) * bl * f * f;
                const double box = 1 - (std::min)(1.0, (std::max)(0.0, (r - (0.5 * beam - wr0)) / (2 * wr0)));
                const double df = (s - sf) / wr0, dt = (s - sf - len) / wr0;
                side += Af * box * ((1 - df * df) * exp(-df * df) - 0.5 * exp(-dt * dt));
            }
            z += ((kelv ? amp * pow(1 + btp / len, -1.0 / 3.0) * (1 - d * d) * exp(-d * d) + trans : 0.0) + side) * tp;
            continue;
        }
        const double u = ((x - ax) * vx + (y - ay) * vy) / L2;
        if (u < 0 || u > 1) continue;
        const double age = when - (o.p[2] + u * (w.p[2] - o.p[2])), life = w.s[2];
        if (age < 0 || age >= life) continue;
        const double speed = o.q[2] + u * (w.q[2] - o.q[2]), len = w.r[2] > 100 ? w.r[2] : 100, beam = w.r[3];
        if (wnBow) {   // boatfx (24 Dec 2026): = Crisp Sky CRISP_WAKE17's WAKE_LIFT_HLSL -- keep identical. The ridge starts at
            // the BOW (a boat never rides its own, r12) and is born smoothly: amplitude eased in (smoothstep) over the first
            // 0.4 hull lengths, the arm drawn out from the stem to the beam over the first quarter (as the foam's arms), at
            // least 90 cm wide; it decays only behind the stern. The material's WakeBow gain (default 1, never fed) is 1 here.
            const double s = speed * age;
            if (s <= 0) continue;
            const double rs = (std::min)(1.0, s / (0.4 * len)), ramp = rs * rs * (3 - 2 * rs), bt = s - len;
            // tug2 r3 (25 Dec 2026, the user: the water a ship pushes should be "more consistent and more visible, but smooth
            // and curved, not sharp"), with Crisp Sky CRISP_WAKE18 (material scalar WakeCurve present): the bow arm opens on a
            // quarter sine over 0.35 hull lengths (no kink where the straight ramp met the beam), the ridge is wider (0.08 len,
            // 120..600 cm: smoother flanks), and its strength never drops under half the speed share k = sat(Fr / 0.35) (the
            // eased contact share flickering on a swell no longer makes it come and go). Keep identical to WAKE18's HLSL.
            const double spread = w.s[3] > 0 ? w.s[3] : 0.354;
            const double h = wnCurve ? 0.5 * beam * sin(1.5707963 * (std::min)(1.0, s / (0.35 * len))) + (bt > 0 ? bt * spread : 0.0)
                                     : 0.5 * beam * (std::min)(1.0, s / (0.25 * len)) + (bt > 0 ? bt * spread : 0.0);
            const double wr = (wnCurve ? (std::max)(120.0, (std::min)(0.08 * len, 600.0)) : (std::max)(90.0, (std::min)(0.05 * len, 600.0))) * (1 + (std::min)(s / (2 * len), 3.0));
            const double rx = x - (ax + u * vx), ry = y - (ay + u * vy), r = sqrt(rx * rx + ry * ry);
            if (r > h + 3 * wr) continue;
            const double f = 1 - age / life, fr = speed / sqrt(980.0 * len);
            // tug2 (24 Dec 2026, the user: the new wakes are "way too aggressive in some cases"): the ridge is clamp(0.02 len,
            // 6, 60) cm (was 0.03 len, 8, 90), and past Fr 0.6 a hull climbs onto its own bow wave and planes, so the wave it
            // leaves shrinks as 0.6 / Fr, to 0.35 at most -- a speedboat at 70 km/h ~6 cm (was 24), the 13,000 hp tug at
            // 58 km/h ~50 cm (was 1.2 m), a 145 m ship ~45 cm; x WakeLiftGain. Crisp Sky's CRISP_WAKE17 lift must match.
            const double qs = wnCurve ? (std::max)((double)w.q[3], 0.5 * (std::min)(1.0, fr / 0.35)) : (double)w.q[3];
            const double amp = qs * (std::max)(6.0, (std::min)(0.02 * len, 60.0)) * (fr > 0.6 ? (std::max)(0.35, 0.6 / fr) : 1.0)
                             * f * f / sqrt(1 + (bt > 0 ? bt : 0.0) / len) * ramp;
            const double d = (r - h) / wr, vv = speed > 300 ? speed : 300;
            const double trans = bt > 0 ? 0.5 * amp * (fr / 0.4 < 1 ? fr / 0.4 : 1) * cos(980.0 / (vv * vv) * bt) * exp(-(r * r) / (h * h + 1)) * (bt / len < 1 ? bt / len : 1) : 0.0;
            z += amp * (1 - d * d) * exp(-d * d) + trans;
            continue;
        }
        const double b = speed * age - len;
        if (b <= 0) continue;
        const double spread = w.s[3] > 0 ? w.s[3] : 0.354, h = 0.5 * beam + b * spread;
        const double wr = (std::max)(60.0, (std::min)(0.05 * len, 600.0)) * (1 + (std::min)(b / (2 * len), 3.0));
        const double rx = x - (ax + u * vx), ry = y - (ay + u * vy), r = sqrt(rx * rx + ry * ry);
        if (r > h + 3 * wr) continue;
        const double f = 1 - age / life;
        const double amp = w.q[3] * (std::max)(8.0, (std::min)(0.03 * len, 90.0)) * f * f / sqrt(1 + b / len);
        const double d = (r - h) / wr, vv = speed > 300 ? speed : 300, fr = speed / sqrt(980.0 * len);
        const double trans = 0.5 * amp * (fr / 0.4 < 1 ? fr / 0.4 : 1) * cos(980.0 / (vv * vv) * b) * exp(-(r * r) / (h * h + 1)) * (b / len < 1 ? b / len : 1);
        z += amp * (1 - d * d) * exp(-d * d) + trans;
    }
    return z * kLiftGain;
}
static int wakePush(const WakePt& w) {
    if (!kWake) return -1;
    if (!nanguard::okF("wake slot", w.p, 16)) return -1;   // p, q, r, s are 16 floats in a row   // the one sink of every wake, trail and splash ring: [Boats] Wake=0
    // r9 (18 Dec 2026, Crisp Sky WAKE6): round robin overwrote whatever came next, e.g. a ship's 40 s-old live point while
    // spent splash rings sat in other slots, cutting its trail short. Take the first dead or expired slot from wakeNext,
    // else the live one with the least life left.
    // smooth (23 Dec 2026): with every slot live, a chain's TAIL goes first -- a point no live point links back to (r[1]) --
    // so a trail only ever shortens at its end; evicting a linked point cut a trail in two or left a head linked to a slot
    // that now held another chain (its newest segment gone until the next commit: the stern band jumping)
    // water3 (25 Dec 2026, the start-up self-check failed): `linked` marked the points someone links BACK to, i.e. every point
    // but a chain's newest -- so a full ring evicted the HEADS (a boat's live bow point, slot after slot) instead of the
    // tails. Now `linked` = the point itself links back to a live, older point of its own chain: only a tail (or a lone
    // point: a splash, a ring, a chain's first point) is free to go.
    bool linked[kWakeSlots] = {};
    for (int i = 0; i < kWakeSlots; i++) {
        const WakePt& o = wakeRing[i];
        const int j = (int)o.r[1];
        if (o.p[3] <= 0 || o.s[0] > 2.5 || j < 0 || j >= kWakeSlots || j == i) continue;
        const WakePt& pj = wakeRing[j];
        linked[i] = pj.p[3] > 0 && pj.r[0] == o.r[0] && pj.p[2] < o.p[2] && pj.s[2] - (w.p[2] - pj.p[2]) > 0;
    }
    int slot = wakeNext; double least = 1e30, leastAny = 1e30; int any = wakeNext;
    for (int n = 0; n < kWakeSlots; n++) {
        const int i = (wakeNext + n) % kWakeSlots;
        const WakePt& o = wakeRing[i];
        const double left = o.p[3] <= 0 ? -1.0 : o.s[2] - (w.p[2] - o.p[2]);
        if (left <= 0) { slot = i; least = -1; break; }
        if (left < leastAny) { leastAny = left; any = i; }
        if (!linked[i] && left < least) { least = left; slot = i; }
    }
    if (least >= 1e30) slot = any;   // every live point linked (cannot happen with chains): the least life left
    wakeRing[slot] = w;
    slotSrc[slot] = gSailing;   // r12: the boat being sailed (0: a swimmer, a splash, a car)
    wakeDirty = wakeDirty == -1 ? slot : -2;
    wakeNext = (slot + 1) % kWakeSlots;
    return slot;
}
static double dist2d(Vec a, Vec b) { return sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y)); }
// r9 (21 Dec 2026, the user: a ship hitting the water -- spawned onto it, dropped, landing after a jump -- should push out
// a real wave ring): one wake slot of type 3, drawn AND displaced by Crisp Sky CRISP_RING and ridden here (wakeHeight).
// Sized by the hull's waterplane (L x B, cm) and the speed into the water (cm/s; a spawn counts as 2 m/s):
//   R0 = sqrt(L B) / 2 (it starts at the hull's own size), A = 3 cm x (impact m/s) x (L B in m2)^0.25, 4..150 cm
//   W0 = 0.15 sqrt(L B), 60..1500 cm; c = sqrt(g x 4 W0 / 2 pi) (deep water, wavelength ~4 W0); life 6 + sqrt(L B)/400 s, <= 25
//   speedboat landing at 3 m/s: A ~17 cm, a 7 s ring out to ~25 m; the freighter set down at 4.4 m/s: ~1 m, 20 s, ~200 m
static double kRingGain = 1;   // [Boats] ImpactRing (1; 0 = off)
static void impactRing(double x, double y, double L, double B, double impact) {
    if (kRingGain <= 0 || !InterlockedCompareExchange(&wakeNamesReady, 0, 0) || L < 50 || B < 50 || impact < 100) return;
    const double s = sqrt(L * B), m2 = L * B / 1e4;
    // r10 (21 Dec 2026, the user dropped and launched boats into big water and saw nothing; the 11:30 log has 9 rings, all
    // 11-26 cm high and 60-180 cm wide -- lost in a 2-3 m swell): A = 6 cm x m/s x (L B m2)^0.3, 10..250 cm; W0 = 0.3 sqrt(L B),
    // 150..3000 cm; life 8 + sqrt(L B)/300 s, <= 30. Speedboat spawn (2 m/s) ~26 cm, 1.5 m crest; trawler ~68 cm; freighter ~1.35 m.
    // r12 (the user on r11: "WAY too aggressive" -- the 14:29 log: 135 cm for the trawler's spawn, 222-300 cm for landings):
    // A = 3.5 cm x m/s x (L B m2)^0.25, 5..80 cm (x the lift gain): speedboat spawn ~13 cm, trawler ~30 cm, a 9 m/s landing
    // ~60 cm; crest 0.25 sqrt(L B), 150..2000 cm. The boat that made it does not ride it (slotSrc).
    const double A = (std::min)(80.0, (std::max)(5.0, 3.5 * impact / 100.0 * pow(m2, 0.25))) * kRingGain;
    const double W0 = (std::min)(2000.0, (std::max)(150.0, 0.25 * s)), c = sqrt(980.0 * 4 * W0 / 6.2831853), life = (std::min)(30.0, 8 + s / 300);
    WakePt w{{(float)x, (float)y, (float)sea::zoneClock, (float)(0.5 * s)},
             {0.0f, 0.0f, (float)c, (float)A},
             {0.0f, -1.0f, (float)W0, (float)(A / 25 < 1 ? A / 25 : 1)},
             {3.0f, 0.0f, (float)life, 0.0f}};
    wakePush(w);
    MT_LOG("wake: impact ring, %.0f cm high, out at %.1f m/s for %.0f s (hull %.0f x %.0f m, %.1f m/s into the water)", A, c / 100, life, L / 100, B / 100, impact / 100);
}
#include "sea_sound.hpp"   // 23 Dec 2026: sea ambience, wake hiss, hull slaps, underwater muffle (seasound::boat in wakeNote, seasound::frame in tick)
static double splashK(double impact);   // r3: below, with the sprays
static void sprayFootprint(double x, double y, double fx, double fy, double hl, double hw, double k);
// sail(), for a boat simulated here: bow = its bow waterline point, pierce = how many of its 6 columns the surface cuts,
// sub = the share of the hull under the water, wash = how hard the propeller turns (|throttle| in gear).
// wake4 (the user: "speed is everything"): the Froude number Fr = v / sqrt(g L) sets the arms' width, strength and
// spread (S.w, the tangent of the visible half-angle: 19.47 deg Kelvin envelope at Fr 0.4 and over, narrower below), so
// a slow ship lays a thin, weak, narrow wake and nothing waits for a speed gate; from 0.5 m/s. A dip or a hop under 1 s
// keeps the chain (no point while out of contact); longer ends it, and a landing from the air marks itself.
// r5: the hulls a wake comes from. [Boats.<Class>] WakeHulls = lateral offsets of each hull's centreline in cm (+ = to
// the right), e.g. the ferry's "-900,900"; WakeHullBeam = each hull's waterline beam in cm. Without them: one hull.
struct WakeHulls { uint64_t who = 0; std::vector<double> y; double beam = 0; };
static const WakeHulls& wakeHullsOf(uintptr_t cls) {
    static std::unordered_map<uintptr_t, WakeHulls> got;
    WakeHulls& h = got[cls];
    if (h.who == whoIs(cls)) return h;
    h = WakeHulls{}; h.who = whoIs(cls);
    std::string bare = objName(cls);
    if (bare.size() > 2 && bare.compare(bare.size() - 2, 2, "_C") == 0) bare.resize(bare.size() - 2);
    const std::wstring sec = L"Boats." + std::wstring(bare.begin(), bare.end());
    std::wstring v = iniGet(INI, sec.c_str(), L"WakeHulls");
    for (wchar_t *ctx = nullptr, *t = wcstok_s(v.data(), L",", &ctx); t && h.y.size() < 4; t = wcstok_s(nullptr, L",", &ctx)) h.y.push_back(_wtof(t));
    h.beam = iniNum(INI, sec.c_str(), L"WakeHullBeam", 0);
    if (h.y.empty()) h.y.push_back(0);
    else MT_LOG("wake: %s leaves %zu wakes (hulls at %ls cm, %.0f cm beam each)", objName(cls).c_str(), h.y.size(), v.c_str(), h.beam);
    return h;
}
static void wakeBreak(BoatRun& br) { for (int i = 0; i < 6; i++) br.chain[i] = 0; }
// r17 (20 Dec 2026, the user after the 02:08 build): (2) riding waves, the foam round a hull pulsed bigger/smaller frame to
// frame -- share = pierce/6 (and the speed, the heading) went in raw at every commit, and a tick with no column cut
// (all wet or all dry on a crest) froze the head behind the bow. Now the share, the velocity and the wet span are eased
// with time constants (1 - exp(-dt/tau), so the same at any frame rate), and a hull partly in the water counts as in
// contact even when no single column is cut. (3) The foam follows the way the hull MOVES, not its heading: the point is
// the hull's leading waterline point for that direction (an ellipse over the wet span and the beam: the bow ahead, the
// stern astern, a side when it slides), Q.xy is the direction of travel, R.z the hull's extent along it and R.w across it.
// (4) The bow end of that ellipse is where the bottom meets the water (wetSpan), not the box's tip.
static double ease(double& x, double want, double dts, double tau) { return x += (want - x) * (1 - exp(-dts / tau)); }
static double kWakeBand = 1.0;   // polish 23 Dec: [Boats] WakeBandScale, the stern band's width x this (1 = about the beam)
static void wakeNote(uintptr_t v, BoatRun& br, Vec mid, Vec f, Vec vel, int pierce, double sub, double halfLen, double halfBeam, double wash,
                     double front, double back, double left, double right, double yawRate) {
    seasound::boat(v, mid, vel, sub, halfLen);   // before the material check: the sound needs no wake material
    if (!InterlockedCompareExchange(&wakeNamesReady, 0, 0)) return;
    const double rawSpeed = sqrt(vel.x * vel.x + vel.y * vel.y), len = 2 * halfLen;
    if (br.wakeBorn == 0) br.wakeBorn = now_s;
    const double dts = br.noteAt > 0 && now_s > br.noteAt ? now_s - br.noteAt : 0;
    const bool jumped = br.noteAt > 0 && dist2d(mid, br.notePt) > (std::max)(3000.0, 3 * rawSpeed * (now_s - br.noteAt) + 500);
    br.notePt = mid; br.noteAt = now_s;
    if (jumped) wakeBreak(br);
    const bool fresh = br.wkShare < 0 || jumped || dts <= 0 || dts > 1.0;   // nothing to ease from: take the values as they are
    if (fresh) { br.wkVx = vel.x; br.wkVy = vel.y; br.wkFront = front; br.wkBack = back; br.wkLeft = left; br.wkRight = right; }
    else { ease(br.wkVx, vel.x, dts, 0.25); ease(br.wkVy, vel.y, dts, 0.25); ease(br.wkFront, front, dts, 0.4); ease(br.wkBack, back, dts, 0.4);
           ease(br.wkLeft, left, dts, 0.4); ease(br.wkRight, right, dts, 0.4); }
    const double speed = sqrt(br.wkVx * br.wkVx + br.wkVy * br.wkVy);
    const bool partly = pierce == 0 && sub > 0.02 && sub < 0.98;   // r17: no column cut, but the hull is partly in the water
    if (pierce == 0 && !partly) {   // out of contact: in the air (sub 0) or under (a dip, a submarine)
        if (!br.inAir) { br.inAir = true; br.airAt = now_s; br.fastSince = sub <= 0 ? 1 : 0; }   // fastSince: 1 = it was in the air
        return;
    }
    bool landing = false;
    if (br.inAir) {
        const double gap = now_s - br.airAt;
        if (gap > 1.0) wakeBreak(br);                                  // a long one breaks the chain
        landing = br.fastSince > 0 && gap > 0.3 && !jumped;            // back from the air
        if (landing && -vel.z > 100) impactRing(mid.x, mid.y, 2 * halfLen, 2 * halfBeam, -vel.z);   // r9: and a wave ring
        if (landing) {   // r3: the slam -- spray along the hull's contact edge, sized by the speed into the water
            const double vh = sqrt(vel.x * vel.x + vel.y * vel.y), k = splashK(sqrt(vel.z * vel.z + 0.25 * vh * vh));
            const double fl = sqrt(f.x * f.x + f.y * f.y) + 1e-9;
            sprayFootprint(mid.x, mid.y, f.x / fl, f.y / fl, halfLen, halfBeam, k);
        }
        br.inAir = false;
    }
    // r10: a slam without a flight -- in a big swell a launched hull keeps a column wet, so it never counts as airborne and
    // never "lands": the hull plunging (sinking faster than 2.5 m/s while its submerged share grows by > 1.5 a second)
    // pushes a ring too, at most one every 2 s
    if (landing) br.ringAt = now_s;
    if (dts > 0 && br.ringSubAt > 0 && vel.z < -250 && (sub - br.ringSub) / dts > 1.5 && now_s - br.ringAt > 2) {
        br.ringAt = now_s; impactRing(mid.x, mid.y, 2 * halfLen, 2 * halfBeam, -vel.z);
    }
    br.ringSub = sub; br.ringSubAt = now_s;
    if (!br.ringBorn && now_s - br.wakeBorn < 3 && vel.z < -30) { br.ringBorn = true; impactRing(mid.x, mid.y, 2 * halfLen, 2 * halfBeam, (std::max)(200.0, -vel.z)); }   // r9: a boat that pops onto the water, settling (a parked one at rest stays quiet)
    if (now_s - br.wakeBorn < 2) { wakeBreak(br); return; }           // a boat just loaded or spawned: no splash
    // r11 (18 Dec 2026, Crisp Sky WAKE7, the user: a ship at rest "should not create wakes ... only when it's moving"): no
    // point under 1.5 m/s through the water (was 0.5); the material fades every layer in between 1.5 and 2 m/s.
    if (speed < 150 && fabs(yawRate) * 0.5 * len < 150 && !landing) { wakeBreak(br); return; }   // r7: or spinning: its ends sweep the water
    // r5 (the user: the big ships leave no wake): Crisp Sky's material draws no segment longer than its "Wake Max Segment"
    // (15 m), and the ships laid a point every 40 m (0.3 x 145 m). Every boat now lays one at least every 12 m.
    const double step0 = (std::max)(400.0, (std::min)(0.3 * len, 1200.0));
    const WakeHulls& hulls = wakeHullsOf(classOf(v));
    const double fl = sqrt(f.x * f.x + f.y * f.y) + 1e-9, fx = f.x / fl, fy = f.y / fl, rx = -fy, ry = fx;
    const double beam = hulls.beam > 0 ? hulls.beam : 2 * halfBeam;
    const double fr = speed / sqrt(980.0 * (len > 100 ? len : 100));
    auto sat = [](double x) { return x < 0 ? 0.0 : x > 1 ? 1.0 : x; };
    // r17: the share eased (tau 0.6 s); a tick with no column cut keeps the last one
    const double shareWant = pierce > 0 ? pierce / 6.0 : (br.wkShare > 0 ? br.wkShare : 1.0 / 6.0);
    if (fresh) br.wkShare = shareWant; else ease(br.wkShare, shareWant, dts, 0.6);
    const double share = br.wkShare, k = sat(fr / 0.35);
    // r17: the way it moves, in the hull's frame, and the hull's leading waterline point that way (an ellipse over the wet
    // span and the beam); extent along the motion = the "hull passing" length, across it = the band's width
    const double ux = speed > 1 ? br.wkVx / speed : fx, uy = speed > 1 ? br.wkVy / speed : fy;
    const double lu = ux * fx + uy * fy, lv = ux * rx + uy * ry;
    const double wf = (std::min)(1.0, (std::max)(-1.0, br.wkFront)), wb = (std::min)(wf, (std::max)(-1.0, br.wkBack));
    // r5: across, the wet span too (one hull only: a catamaran's WakeHullBeam is per hull and stays)
    const double wr = hulls.y.size() > 1 ? 1.0 : (std::min)(1.0, (std::max)(-1.0, br.wkRight)), wl = hulls.y.size() > 1 ? -1.0 : (std::min)(wr, (std::max)(-1.0, br.wkLeft));
    const double eA = (std::max)({1.0, 0.1 * halfLen, 0.5 * (wf - wb) * halfLen}), eB = (std::max)(1.0, (std::max)(0.1, 0.5 * (wr - wl)) * 0.5 * beam), eX = 0.5 * (wf + wb) * halfLen;   // NaN audit: >= 1 cm (c/eA below)
    const double eY = 0.5 * (wr + wl) * 0.5 * beam;
    const double hAlong = sqrt(eA * eA * lu * lu + eB * eB * lv * lv) + 1e-6, hAcross = sqrt(eA * eA * lv * lv + eB * eB * lu * lu);
    const double leadX = eX + eA * eA * lu / hAlong, leadY = eY + eB * eB * lv / hAlong;
    // r7 (the user: the trail behind the boat is too dense and "follows you"): lighter and left to the sea. A rough sea
    // (the zones' and levels' trough here, 3 m = fully rough) breaks a wake up sooner and weaker; a slow boat lays less.
    const double rough = sat(sea::zoneTrough(mid.x, mid.y) / 300), calm = 1 - 0.6 * rough;
    // r4 (20 Dec 2026, the user: the foam "switches from white to thin INSTANTLY, constantly" in waves): a landing after a hop
    // (> 0.3 s in the air, every few seconds on a speedboat in a swell) started a NEW chain with doubled strength -- the trail
    // broke at the bow and a white burst replaced the eased one. A hop under 1 s now keeps the chain and its eased strength
    // (the slam spray still marks it); over 1 s breaks it, as before.
    const double arms = (std::max)(0.03, share * k * calm);
    // r10 (18 Dec 2026, Crisp Sky WAKE6, the user: ship wakes "way too soft"): the stern band's strength. Was 0.3 x wash x
    // sat(Fr / 0.5) (a 145 m ship ~0.1); now a floor of 0.2 for any hull under way plus 0.2 for the propeller, full from
    // Fr 0.3. WAKE6 reads saturate(3 x this) (a constant floor in the shader made fxc hang the cook, so the floor lives here).
    const double centre = (0.2 + 0.2 * wash) * share * sat(fr / 0.3) * calm;
    const double armW = (std::max)(30.0, (std::min)(0.06 * beam, 150.0)) * (0.3 + 0.7 * k);   // thin, thinner when slow
    // r16 (19 Dec 2026, the user on the speedboat: "the wake triangle is too big for what's around the ship"): a planing hull
    // does not open the full Kelvin wedge -- past Fr ~0.6 the visible half-angle narrows as ~11.4 deg / Fr (Rabaud & Moisy
    // 2013), so the speedboat at 70 km/h (Fr 2.7) shows ~6 deg, not 19.5; ships (Fr < 0.6) keep Kelvin's.
    // water5: with CRISP_WAKE20 Kelvin's 19.47 deg at every Froude number below the planing narrowing (the wedge does not
    // close for a slow ship; a 145 m ship at 25 km/h drew a 9 deg sliver)
    const double halfAngle = wnSide ? (std::max)(6.0, (std::min)(19.47, 11.4 / (fr > 0.01 ? fr : 0.01)))
                                    : (std::max)(6.0, (std::min)(19.47 * (std::max)(0.2, (std::min)(1.0, fr / 0.4)), 11.4 / (fr > 0.01 ? fr : 0.01)));
    const double life0 = (std::max)(6.0, (std::max)(10.0, (std::min)(4 * len / (speed > 300 ? speed : 300), 120.0)) * (0.4 + 0.6 * sat(fr / 0.4)) * calm);   // ~4 hull lengths (r9: was 3; the user wants the foam to stay), shorter slow or rough
    // r8 (18 Dec 2026, Crisp Sky WAKE5; the user: "no more pure square cut" when driving a ship): the 32 slots are shared
    // by every boat, hull and swimmer, and a fast ship laid a point every 12 m for a ~30 s life (~36 points), so the ring
    // overwrote its oldest live points and the trail's tail ended in a straight cut across arms and band. Now at most ~20
    // points a life: step >= the run of a life / 20, but under the material's segment limit (max(15 m, min(1.25 len, 45 m)))
    // and wakeHeight's 20 m, so no segment is dropped. Small boats keep step0 (their run per life is short).
    // r9 (18 Dec 2026, WAKE6): ~12 points a life, segments up to 0.9 x the material's limit (wakeHeight and the WAKE6 lift
    // now take 45 m), so a ship's trail costs ~12 slots per hull and outlasts the other boats' points.
    // r11 (18 Dec 2026, WAKE7, the user: the wake "moves along with the ship" -- it lived ~2 hull lengths behind it):
    // segments up to 0.9 x the WAKE7 limit (2 hull lengths, <= 90 m) and a life of >= 1 s per metre of hull, as long as
    // ~12 points still span it (32 slots in all). A 70 m coaster at 6 m/s: 70 s, ~350 m of trail behind the stern.
    const double segMax = 0.9 * (std::max)(1500.0, (std::min)(2.0 * len, 9000.0));
    // r16: and the trail reaches at most 20 hull lengths behind the bow (the 10 s floor let a 5.7 m speedboat lay 200 m of V
    // at 20 m/s; 20 lengths = 114 m). A ship's 20 lengths are kilometres, so nothing changes for them.
    const double life = (std::min)((std::max)(life0, (std::min)(len / 100.0 * calm, 12.0 * segMax / (speed > 300 ? speed : 300))),
                                   (std::max)(3.0, 20.0 * len / (speed > 300 ? speed : 300)));
    // r13 (18 Dec 2026, WAKE9): a twin hull lays two chains, so ~9 points a life each (18 of the 32 slots, was 24)
    const double step = (std::min)((std::max)(step0, speed * life / (hulls.y.size() > 1 ? 9.0 : 12.0)), (std::max)(step0, segMax));
    // r7 (21 Dec 2026, the user: turning or rotating, the foam came from only HALF the length, and some showed BEYOND the
    // hull, where the ship isn't): the emitters are six fixed slots on the hull's wet waterline (the ellipse over the wet
    // span and beam: bow, bow quarters at +-60 deg, stern quarters at +-120, stern), always on the hull. Each slot's own
    // velocity through the water is the hull's (eased) plus the turn (yaw rate x its arm from the middle); a slot lays foam
    // only while that velocity pushes OUT through the hull there faster than 1.5 m/s (on > 1.5, off < 1.0, faded in), along
    // its own direction and speed. So a hull going ahead foams at the bow, a sliding one along its leading side, a spinning
    // one at the two quarters that sweep into the water, and nothing is laid where the hull is not. A twin hull keeps one
    // emitter per hull (r5). Slot index = chain index, so a slot that goes off just stops; its trail fades as laid.
    // smooth (23 Dec 2026, the user: the wake "updates very snappy in the back, like trying to do a double connection"): the
    // six waterline slots of r7 each laid their own chain -- going ahead the bow and both bow quarters, three overlapping
    // bands, the quarters switching on and off with every change of speed or yaw (chains starting and breaking), and ~40
    // live points against 32 slots, so wakePush evicted the tails of the trails as they were drawn. Now ONE chain per hull,
    // from the hull's leading waterline point along the way it moves (r17's ellipse), its band the hull's extent across that
    // motion: one continuous band, ~13 slots per boat. A twin hull keeps one per hull (r5). Gone with it: r7's foam from the
    // two quarters of a hull spinning on the spot.
    struct Em { Vec p; double len, wid, k, sy, ux, uy, sp; bool on; };
    Em em[6]{}; int ne = 0;
    // water4: with CRISP_WAKE20 the band is the hull's true extent across its motion (a ship drifting sideways pushes with its
    // whole length; capped at the beam it was a 25 m wide "bow")
    const double bandW = 2 * (wnSide ? hAcross : (std::min)(hAcross, eB)) * share;
    // water4: the hull stations' speed along the hull's right (cm/s): its own drift + yaw rate x arm (+ = x toward y), at the wet
    // span's bow and stern; packed into the points for CRISP_WAKE20's side waves. 0 for a hull going straight ahead.
    const double latV = br.wkVx * rx + br.wkVy * ry;
    const double vBow = latV + yawRate * (std::max)(wf * halfLen, 0.0), vStern = latV + yawRate * (std::min)(wb * halfLen, 0.0);
    // a blunt hull (band wider than its extent along the motion): the point stands bl x wr0 ahead, where CRISP_WAKE20's face crest
    // crosses zero (= the shader's sf)
    double leadAhead = 0;
    if (wnSide) {
        const double ln = (std::max)(100.0, 2 * hAlong), vv = speed > 300 ? speed : 300;
        const double lam = (std::max)(600.0, (std::min)(4.18879 * vv * vv / 980.0, 2.0 * ln));
        double bl = (std::min)(1.0, (std::max)(0.0, (bandW * kWakeBand / ln - 0.5) / 1.5)); bl = bl * bl * (3 - 2 * bl);
        leadAhead = bl * (std::min)(800.0, (std::max)({150.0, 0.25 * lam, 0.03 * ln}));
    }
    auto at = [&](double x, double y) { return Vec{mid.x + fx * x + rx * y, mid.y + fy * x + ry * y, mid.z}; };
    for (size_t i = 0; i < hulls.y.size() && ne < 6; i++) {
        em[ne] = {at(leadX, leadY + hulls.y[i]), 2 * hAlong, bandW * kWakeBand, 1.0, hulls.y.size() > 1 ? hulls.y[i] : centre, ux, uy, speed, true};
        em[ne].p.x += ux * leadAhead; em[ne].p.y += uy * leadAhead;
        ne++;
    }
    for (int i = 0; i < 6; i++) if ((i >= ne || !em[i].on) && br.chain[i]) { br.chain[i] = 0; br.headSlot[i] = -1; }   // stopped: its trail fades as laid
    for (int i = 0; i < ne; i++) {
        if (!em[i].on) continue;
        const Vec p = em[i].p;
        // r14 (18 Dec 2026, WAKE10, the user: "the V is not created from the front of the ship but at the back"): points are
        // up to one step apart (r11/r13: up to ~70 m for the ferry), so the newest segment ended that far behind the bow --
        // behind the stern of a speedboat or the ferry -- and a fresh chain drew nothing until its second point. Now each
        // chain keeps a live HEAD at the bow, rewritten every tick and linked to the last committed point; at `step` it
        // becomes the committed point. One extra slot per chain.
        int& hs = br.headSlot[i];
        const bool headOk = hs >= 0 && br.chain[i] && wakeRing[hs].r[0] == (float)br.chain[i] && (int)wakeRing[hs].r[1] == br.lastSlot[i];
        const bool start = !br.chain[i];
        if (start) { br.chain[i] = ++wakeChains; hs = -1; }
        // water4: S.x = 0.45 tanh(vBow / 500), P.w = floor(arm width) + 0.5 + 0.49 tanh(vStern / 500) -- the foam reads P.w as a width
        // (half a cm off) and S.x > 0.5 as a swimmer, so both stay as they were; only CRISP_WAKE20 unpacks them
        const double armPk = wnSide ? floor(armW) + 0.5 + 0.49 * tanh(vStern / 500.0) : armW;
        const double typePk = wnSide ? 0.45 * (std::max)(-0.998, (std::min)(0.998, tanh(vBow / 500.0))) : 0.0;
        WakePt w{{(float)p.x, (float)p.y, (float)sea::zoneClock, (float)armPk},
                 {(float)em[i].ux, (float)em[i].uy, (float)em[i].sp, (float)(arms * em[i].k)},
                 {(float)br.chain[i], (float)(start ? -1 : br.lastSlot[i]), (float)em[i].len, (float)em[i].wid},
                 // r13 (18 Dec 2026, WAKE9): S.y = this hull's lateral offset (cm, + right) on a WakeHulls boat, so the
                 // material draws the ridge where the two inner bow waves meet; one hull: the centre strength as before
                 // (WAKE8+ no longer reads it). Needs the WAKE9 pak: WAKE5-7 read S.y as the stern band's strength.
                 {(float)typePk, (float)em[i].sy, (float)life, (float)tan(halfAngle * 3.14159265358979 / 180)}};
        if (!start && dist2d(p, br.lastPt[i]) < step) {   // r14: between commits only the head moves
            // r15 (18 Dec 2026, WAKE11, the user: the wake behind a ship "flickers a LOT"): only the head's position and time
            // move; its strength, beam and life stay as born (share = pierce/6 jumps tick to tick, and R.w = beam x share
            // with it, so rewriting all of w made the newest segment's width and strength flicker every frame)
            if (headOk && nanguard::okF("wake head", w.p, 3) && nanguard::okF("wake head q", w.q, 3)) { WakePt& hp = wakeRing[hs]; hp.p[0] = w.p[0]; hp.p[1] = w.p[1]; hp.p[2] = w.p[2];
                hp.q[0] = w.q[0]; hp.q[1] = w.q[1]; hp.q[2] = w.q[2]; if (wnSide) { hp.p[3] = w.p[3]; hp.s[0] = w.s[0]; } wakeDirty = (wakeDirty == -1 || wakeDirty == hs) ? hs : -2; }   // water3: heading + speed follow too (eased; CRISP_WAKE19 cuts the head's end across its heading)
            else hs = wakePush(w);
            continue;
        }
        if (!start && headOk && nanguard::okF("wake point", w.p, 16)) { wakeRing[hs] = w; wakeDirty = (wakeDirty == -1 || wakeDirty == hs) ? hs : -2; br.lastSlot[i] = hs; }
        else br.lastSlot[i] = wakePush(w);   // the head (if any) becomes the committed point
        hs = -1;
        br.lastPt[i] = p;
    }
    br.wakeAt = now_s;
}
// r5 (multiplayer: everyone sees every boat's wake): a boat simulated on another machine lays its wake here too, from
// its replicated pose and speed, 10 times a second: the hull's ends against the drawn water tell the contact.
static void wakeRemote(uintptr_t v, BoatRun& br) {
    uintptr_t root = 0;
    api->process_event(v, fRoot, &root);
    if (!root) return;
    const Tune T = tuneFor(classOf(v));
    const Vec loc = vec(v, fLoc), f = vec(v, fFwd), r = vec(v, fRight), u = vec(v, fUp), vel = vec(v, fVel);
    Hull h = hullOf(v, root, T, loc, f, r, u);
    if (!h.ok || !sea::base) return;
    auto world = [&](double x, double y, double z) { return loc + f * x + r * y + u * z; };
    int wet = 0; double sub = 0, raw[2] = {0, 0}; int ri = 0;
    for (double xs : {0.8, -0.8}) {
        const Vec a = world(h.c.x + h.e.x * xs, h.c.y, h.c.z - h.e.z), b = world(h.c.x + h.e.x * xs, h.c.y, h.c.z + h.e.z);
        const double sz = sea::surface((a.x + b.x) / 2, (a.y + b.y) / 2, sea::base), span = fabs(b.z - a.z) > 1 ? fabs(b.z - a.z) : 1;
        double d = (sz - (a.z < b.z ? a.z : b.z)) / span;
        raw[ri++] = d;
        d = d < 0 ? 0 : d > 1 ? 1 : d;
        sub += d / 2;
        if (d > 0.001 && d < 0.999) wet++;
    }
    double front = 1, back = -1;
    const double D[3] = {raw[0], 0.5 * (raw[0] + raw[1]), raw[1]};
    wetSpan(D, front, back);
    wakeNote(v, br, world(h.c.x, h.c.y, h.c.z), f, vel, wet * 3, sub, h.e.x, h.e.y, fabs(br.showThr), front, back);
}
// The swimmer (swim.cpp, the game thread): a thin trail while swimming at the surface, a splash on entering the water.
static int swimChain, swimSlot = -1; static Vec swimLast{}; static double swimAt;
extern "C" void SeaWakeSwimmer(double x, double y, double vx, double vy) {
    if (!InterlockedCompareExchange(&wakeNamesReady, 0, 0)) return;
    const double speed = sqrt(vx * vx + vy * vy);
    const Vec at{x, y, 0};
    if (speed < 60 || (swimAt > 0 && now_s - swimAt > 2)) swimChain = 0;     // stopped, or not swimming for a while
    swimAt = now_s;
    if (speed < 60) return;
    if (swimChain && dist2d(at, swimLast) < 150) return;
    const bool start = !swimChain;
    if (start) swimChain = ++wakeChains;
    // 18 Dec 2026 (the user: swimming makes no wake): with Crisp Sky's CRISP_SWIMWAKE the material reads P.w as the
    // trail's half width and Q.w as its strength (before, a fixed 2-6 cm line at 0.2 that never showed): 30 cm, 1.4, 6 s
    // r11 (18 Dec 2026, WAKE7, the user: the swimming trail is "too big, make it way way smaller"): 15 cm half width
    // (~0.3 m wide, ~0.5 m old under WAKE7), strength 0.9, 4 s, V arms from a 30 cm beam (was 30 / 1.4 / 6 s / 60)
    // r12 (18 Dec 2026, WAKE8, the user: "the exact same logic" as a ship, "way thinner and smaller"): the swimmer is fed
    // as a boat (type 0): a 1.8 m x 0.5 m hull whose bow is 0.9 m ahead of the body, 8 cm arm lines, arms/pressure foam
    // 0..0.9 from 0.6 to 2.1 m/s, a Kelvin half-angle from its Froude number like wakeNote's, 5 s. WakeLift ridges are
    // the 8 cm floor x strength (wakeHeight), only behind the feet.
    const double ux = vx / speed, uy = vy / speed, frs = speed / sqrt(980.0 * 180.0);
    // r14 (18 Dec 2026, WAKE10, the user: "too dense and too big ... the player is very thin, not girthy"): a 0.3 m beam,
    // strength up to 0.3 (the material reads saturate(2.5 x it)), 3.5 s, 5 cm arm lines (r12: 0.5 m / 0.9 / 5 s / 8 cm)
    const double strength = 0.3 * (std::min)(1.0, (speed - 60.0) / 150.0);
    const double halfAngleS = 19.47 * (std::max)(0.2, (std::min)(1.0, frs / 0.4));
    WakePt w{{(float)(x + ux * 90.0), (float)(y + uy * 90.0), (float)sea::zoneClock, 5.0f},
             {(float)ux, (float)uy, (float)speed, (float)strength},
             {(float)swimChain, (float)(start ? -1 : swimSlot), 180.0f, 30.0f},
             {0.0f, 0.2f, 3.5f, (float)tan(halfAngleS * 3.14159265358979 / 180)}};
    swimSlot = wakePush(w);
    swimLast = at;
}
// wake4 (the user: the jump-in splash is flat): the game's own water spray, NS_WaterSpray_Point (the only water-spray
// system the game ships; no vehicle-impact splash exists), at the impact point, scaled by the impact, stopped after a
// moment so its particles finish and the component destroys itself. [WaveZones] Spray (1).
static bool kSpray = true;
static Ref spraySys;
struct LiveSpray { Ref comp; double stopAt; };
static std::vector<LiveSpray> liveSprays;
static void sprayAt(double x, double y, double z, double k) {
    static uintptr_t fSpawn = findFn("SpawnSystemAtLocation", "NiagaraFunctionLibrary");
    static uintptr_t niaCDO = api->find_object("NiagaraFunctionLibrary", "Default__NiagaraFunctionLibrary", "/Script/Niagara");
    if (!kSpray || !fSpawn || !niaCDO || !alive(ctxVeh) || liveSprays.size() >= 14) return;   // r3: up to 14 alive (a car entry is 7)
    uintptr_t sys = alive(spraySys) ? spraySys.o : 0;
    if (!sys) {
        static double triedAt;
        if (triedAt && now_s - triedAt < 30) return;       // missing: asked again in 30 s, not at every splash
        if (!softload::ready(lifeWorldActor(), {L"/Game/Particles/Environment/Water/NS_WaterSpray_Point.NS_WaterSpray_Point"})) return;
        triedAt = now_s;
        sys = loadAsset(L"/Game/Particles/Environment/Water/NS_WaterSpray_Point.NS_WaterSpray_Point");
        if (!sys) { MT_LOG("splash: NS_WaterSpray_Point did not load -- the ring only"); return; }
        if (kept(sys)) spraySys = {get<int>(sys + L().obj_index, -1), sys};   // cached only when the loader keeps it
    }
    alignas(16) unsigned char p[0x100] = {0};
    const double sc = 0.25 + 2.0 * k;   // r2: small by default, big with the fall
    const double loc[3] = {x, y, z}, rot[3] = {0, 0, 0}, scl[3] = {sc, sc, sc};
    memcpy(p + off(fSpawn, "WorldContextObject"), &ctxVeh.o, 8);
    memcpy(p + off(fSpawn, "SystemTemplate"), &sys, 8);
    memcpy(p + off(fSpawn, "Location"), loc, 24);
    memcpy(p + off(fSpawn, "Rotation"), rot, 24);
    memcpy(p + off(fSpawn, "Scale"), scl, 24);
    if (int o = off(fSpawn, "bAutoDestroy"); o >= 0) p[o] = 1;
    if (int o = off(fSpawn, "bAutoActivate"); o >= 0) p[o] = 1;
    if (int o = off(fSpawn, "bPreCullCheck"); o >= 0) p[o] = 1;
    api->process_event(niaCDO, fSpawn, p);
    uintptr_t comp = get<uintptr_t>((uintptr_t)p + off(fSpawn, "ReturnValue"));
    if (comp) liveSprays.push_back({{get<int>(comp + L().obj_index, -1), comp}, now_s + 0.25 + 0.5 * k});
}
static void spraysTick() {   // the game thread, every frame: stop the sprays whose moment is over
    if (liveSprays.empty()) return;
    static uintptr_t fDeact = findFn("Deactivate", "ActorComponent");
    for (size_t i = 0; i < liveSprays.size();) {
        LiveSpray& l = liveSprays[i];
        if (!alive(l.comp)) { liveSprays.erase(liveSprays.begin() + i); continue; }
        if (now_s >= l.stopAt) { if (fDeact) api->process_event(l.comp.o, fDeact, nullptr); liveSprays.erase(liveSprays.begin() + i); continue; }
        i++;
    }
}
// r2 (the user: a light step makes a small splash, a jump from a deck or a cliff a big one, with a cap): the splash's size
// from the speed into the water -- which is what a fall builds, sqrt(2 g h): 1 m ~ 4.4 m/s, 5 m ~ 9.9 m/s, 10 m ~ 14 m/s.
// 0 under 1.5 m/s, then rising with the square of the speed above that, full (the cap) at 14 m/s.
static double splashK(double impact) {
    double x = (impact - 150) / (1400 - 150);
    x = x < 0 ? 0 : x > 1 ? 1 : x;
    return x * x;
}
// r3 (the user: a car hitting the water has "no surrounding splash"): sprays round a footprint -- the four corners, the
// middle of each side and the leading edge -- the leading half (the way it moves) at full size, the trailing half at 0.6.
// fx, fy: the way it moves (unit), hl, hw: half length and half width (cm), k: the splash size (splashK).
static void sprayFootprint(double x, double y, double fx, double fy, double hl, double hw, double k) {
    if (!sea::base || k <= 0) return;
    const double rx = -fy, ry = fx;
    const double pts[7][3] = {{hl, 0, 1.3}, {hl, hw, 1.0}, {hl, -hw, 1.0}, {0, hw, 0.8}, {0, -hw, 0.8}, {-hl, hw, 0.6}, {-hl, -hw, 0.6}};
    for (auto& q : pts) {
        const double px = x + fx * q[0] + rx * q[1], py = y + fy * q[0] + ry * q[1];
        const double kk = k * q[2];
        sprayAt(px, py, sea::surface(px, py, sea::base), kk > 1 ? 1 : kk);
    }
}
// tug2 r7: a screw breaking the surface -- spray every 0.12 s (alternating sides of the screw), a foam ring every 0.5 s
static void propThrash(double& sprayT, double& foamT, Vec at, Vec r, double halfBeam, double k) {
    if (k > 0.05 && now_s - sprayT > 0.12) {
        sprayT = now_s;
        const double side = fmod(now_s * 7.3, 2.0) < 1 ? 0.3 * halfBeam : -0.3 * halfBeam;
        sprayAt(at.x + r.x * side, at.y + r.y * side, at.z, k);
    }
    if (k > 0.2 && now_s - foamT > 0.5 && InterlockedCompareExchange(&wakeNamesReady, 0, 0)) {
        foamT = now_s;
        const double rad = (std::max)(80.0, (std::min)(0.25 * halfBeam, 400.0));
        WakePt w{{(float)at.x, (float)at.y, (float)sea::zoneClock, (float)(rad * (0.6 + 0.8 * k))},
                 {1.0f, 0.0f, 0.0f, (float)(0.6 + 1.2 * k)},
                 {0.0f, -1.0f, 0.0f, 0.0f},
                 {2.0f, 0.0f, (float)(2 + 3 * k), 0.0f}};   // type 2: a foam ring (no lift)
        wakePush(w);
    }
}
extern "C" void SeaSprayFootprint(double x, double y, double fx, double fy, double hl, double hw, double k) { sprayFootprint(x, y, fx, fy, hl, hw, k); }
extern "C" void SeaSpray(double x, double y, double k) { if (sea::base && k > 0) sprayAt(x, y, sea::surface(x, y, sea::base), k > 1 ? 1 : k); }
extern "C" double SeaSplashK(double impact) { return splashK(impact); }
extern "C" void SeaSprayAtZ(double x, double y, double z, double k) { if (k > 0) sprayAt(x, y, z, k > 1 ? 1 : k); }   // 23 Dec carwater: lakes/rivers (own z)
extern "C" void SeaImpactRing(double x, double y, double L, double B, double impact) { impactRing(x, y, L, B, impact); }   // 23 Dec carwater: a car's entry ring
// For the Water Physics half (water_physics.cpp, the game thread): is this a boat the Sea half floats, and the sea level.
extern "C" int SeaIsBoat(uintptr_t veh) { return veh && (isBoatClass(classOf(veh)) || marked.count(veh)) ? 1 : 0; }
extern "C" double SeaLevelNow() { return sea::base; }
extern "C" __declspec(dllexport) double BT_SeaSurface(double x, double y) { return sea::base ? sea::surface(x, y, sea::base) : 0; }   // the aircraft mod: the drawn sea
// A car going into the sea (Water Physics): the spray, and a foam ring sized by its footprint (radiusCm).
extern "C" void SeaWakeSplashSized(double x, double y, double impact, double radiusCm) {
    if (impact < 150) return;
    const double k = splashK(impact);
    if (sea::base) sprayAt(x, y, sea::surface(x, y, sea::base), k);
    if (!InterlockedCompareExchange(&wakeNamesReady, 0, 0)) return;
    WakePt w{{(float)x, (float)y, (float)sea::zoneClock, (float)(radiusCm * (0.35 + 1.0 * k))},
             {1.0f, 0.0f, 0.0f, (float)(0.4 + 1.2 * k)},
             {0.0f, -1.0f, 0.0f, 0.0f},
             {2.0f, 0.0f, (float)(3 + 5 * k), 0.0f}};
    wakePush(w);
}
// A thin trail behind anything else moving in the water (a car), its own chain per object: the swimmer's kind (type 1).
struct TrailState { int chain = 0, slot = -1; Vec last{}; double at = 0; };
static std::unordered_map<uintptr_t, TrailState> trails;
extern "C" void SeaWakeTrail(uintptr_t who, double x, double y, double vx, double vy, double widthCm) {
    if (!InterlockedCompareExchange(&wakeNamesReady, 0, 0)) return;
    if (trails.size() > 64) trails.clear();
    TrailState& t = trails[who];
    const double speed = sqrt(vx * vx + vy * vy);
    const Vec at{x, y, 0};
    if (t.at > 0 && now_s - t.at > 2) t.chain = 0;
    t.at = now_s;
    if (t.chain && dist2d(at, t.last) < 300) return;
    const bool start = !t.chain;
    if (start) t.chain = ++wakeChains;
    WakePt w{{(float)x, (float)y, (float)sea::zoneClock, (float)(widthCm * 0.3 < 25 ? 25 : widthCm * 0.3)},
             {(float)(vx / speed), (float)(vy / speed), (float)speed, 0.35f},
             {(float)t.chain, (float)(start ? -1 : t.slot), 400.0f, (float)(2 * widthCm)},
             {1.0f, 0.0f, 10.0f, 0.0f}};
    t.slot = wakePush(w);
    t.last = at;
}
// 27 Dec 2026: the aircraft mod's wakes and foam rings under low rotors and moving hulls (heli.hpp finds them by name)
extern "C" __declspec(dllexport) void BT_SeaWakeTrail(uintptr_t who, double x, double y, double vx, double vy, double w) { if (vx * vx + vy * vy > 2500) SeaWakeTrail(who, x, y, vx, vy, w); }
extern "C" __declspec(dllexport) void BT_SeaRing(double x, double y, double impact, double radiusCm) { SeaWakeSplashSized(x, y, impact, radiusCm); }
// 29 Dec 2026: a track as wide as the part that draws it (aircraft: a float, a wheel, the belly, a wing tip). Type 1, no lift, so no cook. The
// newest point travels with the part; points are laid by distance (1.2 s of travel, 4..80 m), so a fast one costs about 5 slots, not 30.
struct SeaTrackState { int chain = 0, slot = -1; Vec last{}; double at = 0; };
static std::unordered_map<uintptr_t, SeaTrackState> seaTracks;
extern "C" __declspec(dllexport) void BT_SeaTrack(uintptr_t who, double x, double y, double vx, double vy, double halfWidth, double strength, double life) {
    const double speed = sqrt(vx * vx + vy * vy);
    if (!InterlockedCompareExchange(&wakeNamesReady, 0, 0) || !(speed > 50) || !(halfWidth > 0) || !(life > 0)) return;
    if (seaTracks.size() > 64) seaTracks.clear();
    SeaTrackState& t = seaTracks[who]; const Vec at{x, y, 0};
    if (t.chain && (now_s - t.at > 1 || t.slot < 0 || wakeRing[t.slot].r[0] != (float)t.chain)) t.chain = 0;   // it left the water, or its place was taken
    t.at = now_s;
    auto point = [&](int prev) {
        return WakePt{{(float)x, (float)y, (float)sea::zoneClock, (float)halfWidth}, {(float)(vx / speed), (float)(vy / speed), (float)speed, (float)strength},
                      {(float)t.chain, (float)prev, 4500.0f, (float)(4 * halfWidth)}, {1.0f, 0.0f, (float)life, 0.0f}};
    };
    // never at a ship's cost: only a free slot, or one with no more life left than a point of ours (then wakePush takes that one)
    auto room = [&] { for (const WakePt& w : wakeRing) { const double left = w.p[3] > 0 ? w.s[2] - (sea::zoneClock - w.p[2]) : 0; if (left <= 0 || (w.s[0] == 1 && left <= life)) return true; } return false; };
    auto lay = [&] {   // with every slot taken the new point can land in the very slot it links to: then it is a chain of one
        const int prev = t.slot; t.slot = wakePush(point(prev));
        if (t.slot >= 0 && t.slot == prev) wakeRing[t.slot].r[1] = -1;
    };
    if (!t.chain) { if (!room()) return; t.chain = ++wakeChains; t.slot = wakePush(point(-1)); lay(); t.last = at; return; }
    if (dist2d(at, t.last) > (std::max)(400.0, (std::min)(1.2 * speed, 8000.0)) && room()) { lay(); t.last = at; return; }
    const WakePt w = point((int)wakeRing[t.slot].r[1]);
    if (nanguard::okF("track point", w.p, 16)) { wakeRing[t.slot] = w; wakeDirty = (wakeDirty == -1 || wakeDirty == t.slot) ? t.slot : -2; }
}
extern "C" __declspec(dllexport) void BT_SeaImpact(double x, double y, double L, double B, double impact) { impactRing(x, y, L, B, impact); }   // the displaced ring of a steep hit
extern "C" void SeaWakeSplash(double x, double y, double impact) {   // impact: the speed into the water, cm/s
    if (impact < 150) return;
    const double k = splashK(impact);
    if (sea::base) sprayAt(x, y, sea::surface(x, y, sea::base), k);
    if (!InterlockedCompareExchange(&wakeNamesReady, 0, 0)) return;
    WakePt w{{(float)x, (float)y, (float)sea::zoneClock, (float)(30 + 330 * k)},
             {1.0f, 0.0f, 0.0f, (float)(0.4 + 1.2 * k)},
             {0.0f, -1.0f, 0.0f, 0.0f},
             {2.0f, 0.0f, (float)(3 + 5 * k), 0.0f}};
    wakePush(w);
    swimChain = 0;
}
// r5 (multiplayer: everyone sees everyone's splash): any other character within 300 m of the camera that goes down
// through the drawn water makes the same splash the local swimmer does (the local one's comes from the swim itself).
static std::vector<Ref> charsSeen;   // every character, from the object scan
// r7 (21 Dec 2026, the user: the speedboat still "stalls" under the flat level, with HideFlatWater on). 01:03 log: the
// engine ran 28 s in big waves after its WaterBodies were emptied -- the r5/r6 cut-and-restart loop (23:45:12, 23:48:12)
// never came back -- and then at 01:06:04, throttle 1, the gear dropped to NEUTRAL, the engine went off and the driver
// was out of the seat in the same second: the game EJECTED him, and the engine stopped because nobody drove. The driver
// sits 2.0 m over the hull's origin; the swim saw him at z -22313 the moment he was out (his capsule's bottom ~25 cm
// UNDER the flat sea, -22374), as at 23:45:18 (-22478, 1 m under). The ocean's water volume -- what makes a character
// swim, and the game throw a seated one out -- ends at the flat level. So a character seated in a surface boat stops
// updating its physics volume while its head is over the DRAWN sea: it keeps the dry volume it sat down in, and only a
// boat whose cockpit the drawn sea really covers puts its driver in the water. [Boats] SeatDryVolume (1).
static bool kSeatDry = true;
static void seatedOffFlatWater() {
    static uintptr_t cChar = api->find_object("Class", "MTCharacter", "/Script/MotorTown");
    static int oSeat = cChar ? off(cChar, "Net_Seat") : -1;
    static uintptr_t fSetUpd = api->find_object("Function", "SetShouldUpdatePhysicsVolume", "SceneComponent");
    static uintptr_t fGetPV = api->find_object("Function", "GetPhysicsVolume", "SceneComponent");
    static int pUpd = fSetUpd ? off(fSetUpd, "bInShouldUpdatePhysicsVolume") : -1;
    static bool said;
    if (!said) { said = true; MT_LOG("seat dry volume: %s", kSeatDry && oSeat >= 0 && fSetUpd && pUpd >= 0 ? "on" : "OFF (not found or switched off)"); }
    if (!kSeatDry || oSeat < 0 || !fSetUpd || pUpd < 0 || !sea::base) return;
    static std::unordered_map<uintptr_t, bool> held;   // character -> its volume is held now
    static unsigned turn; turn++;
    for (auto& c : charsSeen) {
        if ((c.idx + turn) % 8) continue;   // perf 26 Dec: each character every 8th frame (0.06 ms a frame for all of them)
        if (!alive(c)) continue;
        const uintptr_t seat = get<uintptr_t>(c.o + oSeat);
        const uintptr_t veh = seat ? outerOf(seat) : 0;
        uintptr_t root = 0; api->process_event(c.o, fRoot, &root);
        if (!root) continue;
        bool want = false;
        double z = 0, s = 0;
        if (veh && api->is_a(classOf(veh), cVeh) && isBoatClass(classOf(veh)) && classNum(classOf(veh), L"Submarine", 0) <= 0) {
            const Vec at = vec(c.o, fLoc); z = at.z; s = sea::surface(at.x, at.y, sea::base);
            want = z > s;   // the head over the drawn sea
        } else if (!veh) {   // 23 Dec (0.7.21 swims by itself): standing or walking in a dry box keeps the dry volume too
            const Vec at = vec(c.o, fLoc); z = at.z; s = sea::surface(at.x, at.y, sea::base);
            want = sea::dryHere(at.x, at.y, at.z, 60);
        }
        auto it = held.find(c.o);
        const bool was = it != held.end() && it->second;
        if (want == was) continue;
        unsigned char q[0x10] = {0}; q[pUpd] = want ? 0 : 1;
        api->process_event(root, fSetUpd, q);
        held[c.o] = want;
        std::string vol = "?";
        if (fGetPV) { uintptr_t pv = 0; api->process_event(root, fGetPV, &pv); vol = pv ? objName(pv) : "none"; }
        if (veh || was) MT_LOG("seat dry volume: %s %s (seated in %s, %.0f cm over the flat sea, %.0f over the drawn sea; its volume now %s)",
                               objName(classOf(c.o)).c_str(), want ? "held dry" : "follows the water again", veh ? objName(classOf(veh)).c_str() : "nothing",
                               z - sea::base, z - s, vol.c_str());
    }
}
static void charSplashes(uintptr_t localPawn) {
    static double at;
    if (now_s - at < 0.1 && now_s >= at) return;
    at = now_s;
    if (!sea::base || !fCamLoc || !alive(camMgr) || charsSeen.empty()) return;
    static std::unordered_map<uintptr_t, std::pair<int, double>> was;   // character -> (object index, height over the water last look)
    const Vec eye = vec(camMgr.o, fCamLoc);
    for (auto& c : charsSeen) {
        if (!alive(c) || c.o == localPawn) continue;
        const Vec p = vec(c.o, fLoc);
        if ((p.x - eye.x) * (p.x - eye.x) + (p.y - eye.y) * (p.y - eye.y) > 30000.0 * 30000.0) { was.erase(c.o); continue; }
        const double over = p.z - sea::surface(p.x, p.y, sea::base);
        auto it = was.find(c.o);
        if (it != was.end() && it->second.first == c.idx && it->second.second > 30 && over <= 0) {
            const Vec vel = vec(c.o, fVel);
            SeaWakeSplash(p.x, p.y, -vel.z);
        }
        was[c.o] = {c.idx, over};
    }
    if (was.size() > 512) was.clear();
}
static void wakeFeed(uintptr_t surface, bool fresh) {
    if (!InterlockedCompareExchange(&wakeNamesReady, 0, 0) || !surface) return;
    if ((wnLift != 0) != (sea::wakeFn != nullptr)) {
        sea::wakeFn = wnLift ? wakeHeight : nullptr;
        MT_LOG("wake: %s", wnLift ? "the water is displaced by the wakes (WakeLift) -- boats and swimmers ride them" : "foam only");
    }
    auto put = [&](int i) {
        const WakePt& w = wakeRing[i];
        struct V4 { uint32_t name, number; float v[4]; };
        V4 a{wnP[i], 0, {w.p[0], w.p[1], w.p[2], w.p[3]}}, b{wnQ[i], 0, {w.q[0], w.q[1], w.q[2], w.q[3]}},
           c{wnR[i], 0, {w.r[0], w.r[1], w.r[2], w.r[3]}}, d{wnS[i], 0, {w.s[0], w.s[1], w.s[2], w.s[3]}};
        if (a.name) (nanguard::okMid("material vector a", &a, 4) ? api->process_event(surface, fMidVector, &a) : 0);
        if (b.name) (nanguard::okMid("material vector b", &b, 4) ? api->process_event(surface, fMidVector, &b) : 0);
        if (c.name) (nanguard::okMid("material vector c", &c, 4) ? api->process_event(surface, fMidVector, &c) : 0);
        if (d.name) (nanguard::okMid("material vector d", &d, 4) ? api->process_event(surface, fMidVector, &d) : 0);
    };
    if (fresh || wakeDirty == -2) for (int i = 0; i < kWakeSlots; i++) put(i);   // a new instance gets every slot, zeros included
    else if (wakeDirty >= 0) put(wakeDirty);
    wakeDirty = -1;
    if (wnLift) { struct { uint32_t name, number; float v; } g{wnLift, 0, (float)kLiftGain}; (nanguard::okMid("material scalar g", &g, 1) ? api->process_event(surface, fMidScalar, &g) : 0); }   // r12: = wakeHeight's gain
    struct { uint32_t name, number; float v; } c{wnTime, 0, (float)sea::zoneClock};
    (nanguard::okMid("material scalar c", &c, 1) ? api->process_event(surface, fMidScalar, &c) : 0);
}
// ---- the sea-wide wave levels (1 Dec 2026): the map, its names, and the parameters fed every frame ----
// boats.ini [WaveLevels]: Levels = auto (on once the water material names SeaLevelsBounds) / 1 / 0; the map is
// plugins\sea_levels.bin. The two shared swells: LONG 180 m toward 200 deg, SHORT 75 m toward 230 deg.
static int kLevels = -1;
static volatile LONG levelNamesReady;
static uint32_t lnBounds, lnLong, lnShort, lnTime, lnSpec, lnShore, lnLift;   // lnSpec: 15 Dec 2026, SeaSpectrum (the WavesLab material); lnLift: 22 Dec 2026, SeaLiftOn (the lifted sea)
static void readWaveLevels() {
    std::wstring v = iniGet(INI, L"WaveLevels", L"Levels");
    kLevels = v.empty() || v == L"auto" ? -1 : (_wtoi(v.c_str()) != 0 ? 1 : 0);
    if (kLevels == 0) { MT_LOG("wave levels: off ([WaveLevels] Levels=0)"); return; }
    const std::wstring path = gameDir() + L"plugins\\sea_levels.bin";
    if (!sea::loadLevels(path.c_str())) { MT_LOG("wave levels: no plugins\\sea_levels.bin -- the sea keeps one level"); kLevels = 0; return; }
    auto swell = [](sea::ZoneWave& w, double lengthCm, double dirDeg) {
        w.dx = cos(dirDeg * 3.14159265358979 / 180); w.dy = sin(dirDeg * 3.14159265358979 / 180);
        w.k = 6.28318530717959 / lengthCm; w.w = sqrt(980 * w.k); w.a = 0;
    };
    {   // 15 Dec 2026 round 2: the beach waves' map (only ridden once the material names SeaShoreBounds)
        const std::wstring sp = gameDir() + L"plugins\\sea_shore.bin";
        if (sea::loadShore(sp.c_str())) MT_LOG("beach waves: a %d x %d map", sea::shore.n, sea::shore.n);
    }
    swell(sea::swellLong, 18000, 200);
    swell(sea::swellShort, 7500, 230);
    if (kLevels == 1) sea::levelsPhysics = true;
    {   // r5: a hash of what every machine must share (the map, the swells, the zones): compare it across the players' logs
        uint64_t hsh = 1469598103934665603ull;
        auto mix = [&](const void* p, size_t n) { for (size_t i = 0; i < n; i++) { hsh ^= ((const unsigned char*)p)[i]; hsh *= 1099511628211ull; } };
        mix(sea::levels.rg.data(), sea::levels.rg.size());
        for (const sea::ZoneWave* w : {&sea::swellLong, &sea::swellShort}) { mix(&w->k, 8); mix(&w->dx, 8); mix(&w->dy, 8); }
        for (const sea::Zone& z : sea::zones) { mix(&z.x, 8); mix(&z.y, 8); mix(&z.r, 8); mix(&z.f, 8); for (auto& w : z.wv) { mix(&w.k, 8); mix(&w.a, 8); mix(&w.dx, 8); } }
        MT_LOG("wave data hash %016llx (the levels map, the swells and the %zu zone(s): every player's must match)", (unsigned long long)hsh, sea::zones.size());
    }
    MT_LOG("wave levels: a %d x %d map over %.0f..%.0f, %.0f..%.0f; physics %s", sea::levels.n, sea::levels.n, sea::levels.minX,
           sea::levels.minX + sea::levels.size, sea::levels.minY, sea::levels.minY + sea::levels.size,
           kLevels < 0 ? "once the water material draws them" : "on (forced)");
}
static void resolveLevelNames() {   // the scan thread
    if (!sea::levels.n || InterlockedCompareExchange(&levelNamesReady, 0, 0)) return;
    uint32_t b = (uint32_t)api->name_index("SeaLevelsBounds");
    if (!b) return;
    lnLong = (uint32_t)api->name_index("SeaSwellLong");
    lnShort = (uint32_t)api->name_index("SeaSwellShort");
    lnTime = (uint32_t)api->name_index("WaveZoneTime");
    lnSpec = (uint32_t)api->name_index("SeaSpectrum");   // 0 = the two-swell material: the two-swell physics
    lnShore = sea::shore.n ? (uint32_t)api->name_index("SeaShoreBounds") : 0;   // 0 = no beach waves drawn: none ridden
    lnLift = (uint32_t)api->name_index("SeaLiftOn");   // 0 = the material draws the sea unlifted: no lift ridden
    lnBounds = b;
    InterlockedExchange(&levelNamesReady, 1);
}
// every frame (game thread): the map's bounds and the swells into both water materials; the shared clock
// r6: SeaGerstnerTime = the server's world time (seconds since the server's world began) into both water materials,
// every frame, once the material names it; the plugin's own Gerstner model follows it (sea::gerstnerServer).
static volatile LONG gerstnerNameReady;
static uint32_t gnTime;
// 18 Dec 2026 (the user: the waterline split sat ~35 deg over the horizon with the eye above the water): the underwater
// post process summed its own surface and read metres high. Crisp Sky's CRISP_EYESEA material takes the drawn surface at
// the eye from here instead, CrispEyeSea = (z, 1, 0, 0), every frame; the swimmer floats on the same sea::surface.
namespace swallow { static bool inGut(); }
static volatile LONG eyeSeaNameReady;
static uint32_t esName;
// 22 Dec 2026 (the lifted sea, sea_waves.hpp liftPhysics): the game switches its underwater view on only when the camera is
// under ITS water -- the flat level plus its own Gerstner set -- so offshore, where the drawn sea is lifted metres over
// that, a diver or a sub in the top layer got no underwater look at all (the same for a camera inside a drawn crest).
// In that gap the plugin turns the same look on itself: an unbound PostProcessVolume of its own carrying the water
// body's underwater material (the very MID the eye-sea and levels are fed into) at weight 1, and 0 anywhere else, so
// under the game's own water only the game's is drawn. [Boats] UnderwaterGap (1).
static bool kUnderwaterGap = true;
static double kEyeSnap = 40;   // water3: [Boats] WaterlineSnap cm (0 = the old split line)
static void underwaterGap(Vec eye, double seaZ, uintptr_t mid) {
    static uintptr_t fBlend = api->find_object("Function", "AddOrUpdateBlendable", "PostProcessVolume");
    static int pObj = fBlend ? off(fBlend, "InBlendableObject") : -1, pW = fBlend ? off(fBlend, "InWeight") : -1;
    static int oUnb = cPPVol ? off(cPPVol, "bUnbound") : -1, oEn = cPPVol ? off(cPPVol, "bEnabled") : -1;
    static Ref vol; static uintptr_t fedMid; static float fedW = -1;
    static bool said = false;
    if (!kUnderwaterGap || !fBlend || pObj < 0 || pW < 0 || !cPPVol || oUnb < 0 || oUnb != oEn) {   // bEnabled bit 0, bUnbound bit 1
        if (!said && kUnderwaterGap) { said = true; MT_LOG("underwater gap: PostProcessVolume fields not as expected -- the lifted top layer has no underwater look"); }
        return;
    }
    const double gameZ = sea::base + gerstner::height(sea::list, eye.x, eye.y, sea::t);   // the water the game's own view uses
    // 22 Dec 2026 b (AL: flicker at both edges, 9/11 cm and -13/+16 cm toggling every frame): hysteresis on both edges,
    // and the lower edge OVERLAPS the game's own view by 60 cm (a moment of both reads as a touch more murk; a moment of
    // neither was the see-through flash), plus 0.3 s before it may switch back
    static bool on = false; static double flipAt = 0;
    const double under = seaZ - eye.z, overGame = eye.z - gameZ;
    bool next = on ? (under > -5 && overGame > -60) : (under > 15 && overGame > -30);
    // polish (23 Dec 2026, the user: in the sub's first person "two water levels with a see-through gap between them"): the
    // game's own underwater view starts at ITS water (our model of it is only a model), so near the surface our volume and
    // the game's handed over at slightly different heights and for a moment neither drew -- the clear band between the
    // drawn surface and the game's. In the sub's cabin (its inside is kept clear by the material's dry cabin anyway) ours now
    // stays on whenever the eye is under the drawn sea; a moment of both is only a touch more murk outside the glass.
    { const double e3[3] = {eye.x, eye.y, eye.z}; if (inCabinOf(e3)) next = on ? under > -5 : under > 5; }
    if (swallow::inGut()) next = false;
    if (next != on && now_s - flipAt > 0.3) { on = next; flipAt = now_s; }
    const float want = on ? 1.f : 0.f;
    if (!alive(vol)) {
        if (want <= 0) return;
        const uintptr_t a = spawnActorAt(cPPVol, eye.x, eye.y, eye.z);
        if (!a) return;
        // no keep(): a rooted actor keeps the old World alive at exit/travel ("Fatal world leaks", 23 Dec 22:3x crash);
        // the level's actor list already holds it
        vol = Ref{get<int>(a + L().obj_index, -1), a};
        unsigned char b = get<unsigned char>(a + oUnb) | 3;   // enabled, unbound
        wr(a + oUnb, &b, 1);
        fedMid = 0; fedW = -1;
        MT_LOG("underwater gap: own post process volume spawned (unbound)");
    }
    auto feed = [&](uintptr_t m, float w) {
        unsigned char q[0x40] = {0};
        memcpy(q + pObj, &m, 8); memcpy(q + pObj + 8, &m, 8);   // TScriptInterface {object, interface}: AddBlendable reads the object
        memcpy(q + pW, &w, 4);
        api->process_event(vol.o, fBlend, q);
    };
    if (fedMid && fedMid != mid) { feed(fedMid, 0); fedW = -1; }
    if (mid != fedMid || want != fedW) {
        feed(mid, want);
        if ((want > 0) != (fedW > 0)) MT_LOG("underwater gap: %s (eye %.0f cm under the drawn sea, %.0f over the game's)", want > 0 ? "on" : "off", seaZ - eye.z, eye.z - gameZ);
        fedMid = mid; fedW = want;
    }
}
// polish (23 Dec 2026, the user: "underwater there's no fog, I see so far ... it feels like there's no life"): the underwater
// post process (Water_UnderWater_PostProcess_Volume, shipped in our pak with Crisp Sky's murk) defaults to Murk Visibility
// 150 m at the surface, Murk Depth 150 m, Murk Dark Depth 120 m -- open-ocean clear, and at 30 m depth still ~125 m of
// sight. Coastal water is 10-30 m. The plugin now sets them on the water body's underwater MID: [Depth] MurkVisibility (m at
// the surface, 30), MurkDepth (m: sight / (1 + depth / this), 40) and MurkDarkDepth (m: the fog dims as exp(-depth / this), 45).
// 0 for any = the material's own. (The light shafts are ours too: the same material's Ray* parameters, Crisp Sky SUNRAYS.)
static volatile LONG murkNamesReady;
static uint32_t mnVis, mnDepth, mnDark;
static double kMurkVis = 30, kMurkDepth = 40, kMurkDark = 45;
static void murkFeed(uintptr_t mid) {   // once a second, and at once on a new MID (the water body may make a fresh one)
    static uintptr_t fedMid; static double fedAt; static bool said;
    if (!mid || !fMidScalar || !InterlockedCompareExchange(&murkNamesReady, 0, 0)) return;
    if (mid == fedMid && now_s - fedAt < 1 && now_s >= fedAt) return;
    fedMid = mid; fedAt = now_s;
    const std::pair<uint32_t, double> p[3] = {{mnVis, kMurkVis}, {mnDepth, kMurkDepth}, {mnDark, kMurkDark}};
    for (auto& q : p) {
        if (q.second <= 0) continue;
        struct { uint32_t name, number; float v; } c{q.first, 0, (float)q.second};
        (nanguard::okMid("material scalar murk", &c, 1) ? api->process_event(mid, fMidScalar, &c) : 0);
    }
    if (!said) { said = true; MT_LOG("underwater murk: sight %.0f m at the surface, / (1 + depth / %.0f m), the fog dimming over %.0f m ([Depth] Murk*)", kMurkVis, kMurkDepth, kMurkDark); }
}
// 29 Dec 2026 (night test: after calling a boat up while swimming, the green underwater tint stayed on with the camera 25 m over the sea, until
// he left the seat; our own effects were off). The tint is the engine's underwater view of the ocean, and its reach grew with the raised
// wave height (seaBoundsFeed). An eye over the drawn sea, looking from a boat or from someone who is not swimming, is never under water:
// there the engine's view is switched off, and on again the moment that ends. In a lake (no boat, or a swimmer) nothing changes.
static bool seaConsole(const wchar_t* c);
static void dryEyeView() {
    static bool offNow = false; static double at = -1e9; static uintptr_t f = findFn("GetViewTarget", "PlayerCameraManager"), cChar = api->find_object("Class", "Character", "/Script/Engine");
    static const int oCMC = cChar ? off(cChar, "CharacterMovement") : -1, oMode = off(api->find_object("Class", "CharacterMovementComponent", "/Script/Engine"), "MovementMode");
    bool want = false;
    if (f && sea::base && fCamLoc && alive(camMgr) && alive(waterBody) && !swallow::inGut()) {
        const Vec eye = vec(camMgr.o, fCamLoc);
        if (eye.z > sea::surface(eye.x, eye.y, sea::base) + 200 && eye.z > sea::base) {
            if (offNow && now_s - at < 0.2 && now_s >= at) return;
            at = now_s;
            uintptr_t t = 0; api->process_event(camMgr.o, f, &t);
            if (t && api->is_a(classOf(t), cVeh)) want = isBoatClass(classOf(t));
            else if (t && cChar && oCMC >= 0 && oMode >= 0 && api->is_a(classOf(t), cChar)) { const uintptr_t m = get<uintptr_t>(t + oCMC); const uint8_t mode = m ? get<uint8_t>(m + oMode) : 4; want = mode != 4 && mode != 5; }
        }
    }
    static uintptr_t world = 0;
    if (want == offNow && (!want || world == waterBody.o)) return;
    if (!alive(waterBody)) { if (!want) return; }                    // between worlds: switched back in the next one
    if (!seaConsole(want ? L"r.Water.EnableUnderwaterPostProcess 0" : L"r.Water.EnableUnderwaterPostProcess 1")) return;
    offNow = want; world = waterBody.o;
    static int told = 0; if (told++ < 6) MT_LOG("underwater view: %s", want ? "off, the eye is over the sea" : "the engine's own again");
}
static void eyeSeaFeed() {
    if (!InterlockedCompareExchange(&eyeSeaNameReady, 0, 0) || !fUwMid || !fMidVector || !sea::base || !fCamLoc || !alive(camMgr) || !alive(waterBody)) return;
    const Vec eye = vec(camMgr.o, fCamLoc);
    uintptr_t mid = 0;
    api->process_event(waterBody.o, fUwMid, &mid);
    if (!mid) return;
    double z = swallow::inGut() ? eye.z + 800 : sea::surface(eye.x, eye.y, sea::base);   // the gut: always under
    // r4 (20 Dec 2026, the user: white spots on the speedboat's cabin floor, inside only): the cockpit eye sits OVER the
    // dry box tops (95 cm) and the speedboat floats deep, so on a crest the drawn sea at the eye rose over the eye; the
    // underwater post process then took the eye as under and laid its caustics -- white spots on "up-facing, non-water
    // pixels" -- and murk on the cabin floor (only an eye INSIDE a box skipped it). Over a boat's dry box, open air: the
    // sea counts as 3 m under the eye.
    // 22 Dec 2026 (the user: in the sub's cabin at depth the water outside the glass was see-through): this also caught the
    // sub's cabin (dryColumn counts it), so a dived sub's eye was "3 m over the sea" and the post process drew no murk at
    // all. Only a crest a little over an open cockpit is kept off now (the sea under 3 m over the eye); deeper, the real
    // sea is fed and Crisp Sky's dry cabin keeps only the cabin's inside clear (murk outside the glass).
    // 22 Dec 2026 b (AL: a see-through band in the sub near the surface, the gap volume flipping on/off at "310 / -300 cm"):
    // the 300 cm test flipped every frame around its edge, and it still caught the cabin. The cabin is left out entirely
    // (its own dry mode keeps the inside clear) and the cockpit rule holds its state: on under 280 cm, off over 320.
    static bool cockpit = false;
    const double over = z - eye.z;
    const bool inOpen = !swallow::inGut() && sea::dryColumn(eye.x, eye.y, eye.z, 3, false);
    cockpit = inOpen && (cockpit ? over < 320 : over < 280);
    if (cockpit) z = (std::min)(z, eye.z - 300);
    // water3 (25 Dec 2026, the user in first person at the surface: "the water band is visible on the camera, as if not part
    // of the suit"): the post process splits each pixel by its point on a 20 cm virtual lens against this height, so an
    // eye within ~15 cm of the water (a swimmer pinned to the float line: always) drew a waterline across the screen, a
    // band riding every swell. A head is either in the water or out of it: the eye's state (5 cm hysteresis) moves the fed
    // height beyond the lens's whole reach, so the frame is all dry or all under. Underwater gap volume reads the same z.
    static bool eyeUnder = false;
    if (kEyeSnap > 0 && !swallow::inGut()) {
        const double under = z - eye.z;
        eyeUnder = eyeUnder ? under > -5 : under > 5;
        z = eyeUnder ? (std::max)(z, eye.z + kEyeSnap) : (std::min)(z, eye.z - kEyeSnap);
    }
    struct { uint32_t name, number; float v[4]; } e{esName, 0, {(float)z, 1, 0, 0}};
    (nanguard::okMid("material vector e", &e, 4) ? api->process_event(mid, fMidVector, &e) : 0);
    murkFeed(mid);
    underwaterGap(eye, z, mid);
}
static void resolveGerstnerName() {   // the scan thread
    if (!InterlockedCompareExchange(&eyeSeaNameReady, 0, 0)) {
        if (uint32_t n = (uint32_t)api->name_index("CrispEyeSea")) { esName = n; InterlockedExchange(&eyeSeaNameReady, 1); }
    }
    if (!InterlockedCompareExchange(&murkNamesReady, 0, 0)) {
        const uint32_t a = (uint32_t)api->name_index("Murk Visibility"), b = (uint32_t)api->name_index("Murk Depth"), c = (uint32_t)api->name_index("Murk Dark Depth");
        if (a && b && c) { mnVis = a; mnDepth = b; mnDark = c; InterlockedExchange(&murkNamesReady, 1); }
    }
    if (InterlockedCompareExchange(&gerstnerNameReady, 0, 0)) return;
    uint32_t n = (uint32_t)api->name_index("SeaGerstnerTime");
    if (!n) return;
    gnTime = n;
    InterlockedExchange(&gerstnerNameReady, 1);
}
static void gerstnerTimeFeed() {
    const bool named = InterlockedCompareExchange(&gerstnerNameReady, 0, 0) != 0;
    if (named != sea::gerstnerServer) {
        sea::gerstnerServer = named;
        MT_LOG("sea: the ocean's waves %s", named ? "run on the server's clock (SeaGerstnerTime) on every machine" : "run on this machine's water clock");
    }
    if (!named || !fMidScalar || !alive(waterBody) || sea::zoneClock <= 0) return;
    uintptr_t mids[2] = {0, 0};
    if (fWaterMid) api->process_event(waterBody.o, fWaterMid, &mids[0]);
    if (fUwMid) api->process_event(waterBody.o, fUwMid, &mids[1]);
    for (uintptr_t mid : mids) {
        if (!mid) continue;
        struct { uint32_t name, number; float v; } c{gnTime, 0, (float)sea::zoneClock};
        (nanguard::okMid("material scalar c", &c, 1) ? api->process_event(mid, fMidScalar, &c) : 0);
    }
}
// water2 (24 Dec 2026, the user: "the water only works in specific places", "the whole seafloor is see-through, then I
// exit someplace and it's not"): UE frustum-culls the water mesh's tiles by their bounds = the flat level +- the body's
// GetMaxWaveHeight() (the game's own Gerstner set, 64 cm; WaterQuadTree.cpp / WaterMeshComponent.cpp). Since the lift
// (22 Dec) the drawn sea stands up to 2 x zoneTrough over that -- 26 m offshore, ~0 at the coasts (sea_levels_bake) --
// so with the camera on a lifted sea the tiles round the boat fell under the view frustum and were not drawn: no water
// near the boat, the seafloor seen through it, fine again near a coast. UE's own lever is the body's MaxWaveHeightOffset
// ("for WPO"): raised here to the drawn sea's reach, then the water mesh is rebuilt once (ForceRebuildMeshPerFrame 1, 0).
// Side effect: UE puts the far mesh (beyond the 8 km window) at base - max wave height, i.e. that much lower.
// [Boats] SeaBoundsPad (cm, -1 = from the maps, 0 = off). No MT class uses UBuoyancyComponent (the offset also lifts its plane).
static double kSeaBoundsPad = -1;
static double kStormWaves = 4;       // [WaveZones] StormWaves, see stormSea()
static size_t stormZone = 4;         // the first wave zone the storms may use
static uint32_t znArea[4], znWave[4][2], znTime, znPhase[4];
static bool seaConsole(const wchar_t* c) {
    static uintptr_t fCon = findFn("ExecuteConsoleCommand", "KismetSystemLibrary"), ksl = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    static const int oCtx = fCon ? off(fCon, "WorldContextObject") : -1, oCmd = fCon ? off(fCon, "Command") : -1;
    if (!fCon || !ksl || oCtx < 0 || oCmd < 0) return false;
    if (!c) return true;
    struct { const wchar_t* d; int n, m; } fs{c, (int)wcslen(c) + 1, (int)wcslen(c) + 1};
    unsigned char a[0x40] = {0};
    memcpy(a + oCtx, &waterBody.o, 8); memcpy(a + oCmd, &fs, sizeof fs);
    api->process_event(ksl, fCon, a);
    return true;
}
static void seaBoundsFeed() {
    static uintptr_t doneFor; static int key = -1, stage = 0;
    if (kSeaBoundsPad == 0 || !alive(waterBody) || !sea::cBodyComp) return;
    static const int oM = off(sea::cBodyComp, "MaxWaveHeightOffset");
    if (oM < 0 || !seaConsole(nullptr)) {
        static bool said; if (!said) { said = true; MT_LOG("sea bounds: MaxWaveHeightOffset / ExecuteConsoleCommand not found -- the lifted sea may be culled near the camera"); }
        return;
    }
    static double askedAt;   // the sea tick may run twice a frame: hold the rebuild for a few frames of the water subsystem
    if (stage == 1) { if (now_s - askedAt < 0.3 && now_s >= askedAt) return; seaConsole(L"r.Water.WaterMesh.ForceRebuildMeshPerFrame 0"); stage = 0; return; }
    const int k = (sea::levelsPhysics ? 1 : 0) | (sea::liftPhysics ? 2 : 0) | (sea::zonesPhysics ? 4 : 0) | (sea::shorePhysics ? 8 : 0);
    if (doneFor == waterBody.o && k == key) return;
    doneFor = waterBody.o; key = k;
    double pad = kSeaBoundsPad;
    if (pad < 0) {   // the deepest trough on the map (levels + beach + zones), sampled; the crest reaches it again over the lift
        double mt = 0;
        const sea::Levels& L = sea::levels;
        for (int j = 0; L.n && j < 400; j++)
            for (int i = 0; i < 400; i++) mt = (std::max)(mt, sea::zoneTrough(L.minX + L.size * (i + 0.5) / 400, L.minY + L.size * (j + 0.5) / 400));
        for (const auto& z : sea::zones) mt = (std::max)(mt, sea::zoneTrough(z.x, z.y));
        if (stormZone < sea::zones.size()) mt += kStormWaves * 50;   // room for a storm's waves anywhere
        pad = mt * (sea::liftPhysics ? 2 : 1) + 100;   // + the displaced wakes (WakeLift, < 1 m)
    }
    const float cur = get<float>(waterBody.o + oM);
    if (pad <= cur + 1) return;
    const float f = (float)pad;
    wr(waterBody.o + oM, &f, 4);
    seaConsole(L"r.Water.WaterMesh.ForceRebuildMeshPerFrame 1");
    stage = 1; askedAt = now_s;
    MT_LOG("sea bounds: the ocean's max wave height offset %.0f -> %.0f cm (the drawn sea's reach), water mesh rebuilt -- its tiles are no longer culled under a lifted sea", cur, f);
}
static void waveLevelsFeed() {
    if (!sea::levels.n || kLevels == 0 || !fWaterMid || !fMidVector || !fMidScalar) return;
    const bool named = InterlockedCompareExchange(&levelNamesReady, 0, 0) != 0;
    if (kLevels < 0 && named != sea::levelsPhysics) {
        sea::levelsPhysics = named;
        MT_LOG("wave levels: %s", named ? "the water material draws them -- boats and swimmers ride them" : "not drawn -- not ridden");
    }
    if (named && (lnShore != 0) != sea::shorePhysics) {
        sea::shorePhysics = lnShore != 0;
        MT_LOG("beach waves: %s", sea::shorePhysics ? "drawn (SeaShoreBounds) -- ridden" : "off");
    }
    if (named && (lnLift != 0) != sea::liftPhysics) {
        sea::liftPhysics = lnLift != 0;
        MT_LOG("sea lift: %s", sea::liftPhysics ? "the water material lifts the sea by its troughs (SeaLiftOn) -- ridden lifted" : "off (the sea drawn around the flat level)");
    }
    if (named && (lnSpec != 0) != sea::levelsSpectrum) {
        sea::levelsSpectrum = lnSpec != 0;
        MT_LOG("wave levels: %s", sea::levelsSpectrum ? "drawn as a spectrum (SeaSpectrum, sea_spectrum.hpp) -- ridden as one" : "two swells");
    }
    if (!named || !alive(waterBody)) return;
    uintptr_t mids[2] = {0, 0};
    api->process_event(waterBody.o, fWaterMid, &mids[0]);
    if (fUwMid) api->process_event(waterBody.o, fUwMid, &mids[1]);
    static uintptr_t fedTo[2]; static double fedAt[2];
    for (int m = 0; m < 2; m++) {
        const uintptr_t mid = mids[m];
        if (!mid) continue;
        if (mid != fedTo[m] || now_s - fedAt[m] > 2 || now_s < fedAt[m]) {
            fedTo[m] = mid; fedAt[m] = now_s;
            struct V4 { uint32_t name, number; float v[4]; };
            V4 b{lnBounds, 0, {(float)sea::levels.minX, (float)sea::levels.minY, (float)sea::levels.size, 0}};
            (nanguard::okMid("material vector b", &b, 4) ? api->process_event(mid, fMidVector, &b) : 0);
            if (lnShore) {
                V4 sb{lnShore, 0, {(float)sea::shore.minX, (float)sea::shore.minY, (float)sea::shore.size, (float)sea::shore.n}};
                (nanguard::okMid("material vector sb", &sb, 4) ? api->process_event(mid, fMidVector, &sb) : 0);
            }
        }
        // r5 (multiplayer audit, the clock as a float): .w of each swell = its phase w T, wrapped to 0..2 pi here in
        // double, every frame -- the material can use cos(k (d . p) - .w) instead of sqrt(980 k) T, exact at any uptime
        struct V4 { uint32_t name, number; float v[4]; };
        const double T = sea::zoneClock, TAU = 6.28318530717959;
        V4 l{lnLong, 0, {(float)sea::swellLong.dx, (float)sea::swellLong.dy, (float)sea::swellLong.k, (float)fmod(sea::swellLong.w * T, TAU)}};
        V4 s{lnShort, 0, {(float)sea::swellShort.dx, (float)sea::swellShort.dy, (float)sea::swellShort.k, (float)fmod(sea::swellShort.w * T, TAU)}};
        if (l.name) (nanguard::okMid("material vector l", &l, 4) ? api->process_event(mid, fMidVector, &l) : 0);
        if (s.name) (nanguard::okMid("material vector s", &s, 4) ? api->process_event(mid, fMidVector, &s) : 0);
        if (lnTime) { struct { uint32_t name, number; float v; } c{lnTime, 0, (float)sea::zoneClock}; (nanguard::okMid("material scalar c", &c, 1) ? api->process_event(mid, fMidScalar, &c) : 0); }
        if (lnSpec) {   // the loop's phase, wrapped in double: the material's n * .x is exact at any uptime
            V4 p{lnSpec, 0, {(float)sea::spectrumPhase(T), (float)sea::spectrum::P, 0, 0}};
            (nanguard::okMid("material vector p", &p, 4) ? api->process_event(mid, fMidVector, &p) : 0);
        }
    }
}
// ---- wave zones (30 Nov 2026): the config, the material's names, and the parameters fed every frame ----
static bool kCamPush = true;                  // camPushOut() below
static double kCamBand = -1, kCamClear = 40, kCamDead = 15;
// boats.ini [WaveZones]: Z1..Z8 = x, y (game cm), radius m, falloff m, height m (crest to trough, both swells), length m
// (the long swell; the second is 0.62 of it, 30 deg off), direction deg (where the waves travel, 0 = +X); Physics = auto
// (on once the water material names the zone parameters) / 1 / 0; Zones = 0 turns them off. With no Z keys: one zone over
// the West Fishing Grounds (its delivery point at -1319546, 1177122), 250 m east of it, 250 m across + 120 m falloff,
// 6 m waves 120 m long, travelling west. The material holds 4 zones.
static int kZonePhys = -1;   // -1 auto
// Storm Weather (27 Dec 2026): under a thunderstorm the sea is rougher. Each storm takes a free wave zone of the water material, so the
// drawn sea and the ridden one stay the same sum, no new material. The zone is as big as open water round the storm's middle
// allows: it ends where the baked levels map is calm (150 m off coasts, quays, roads), so it never floods land.
// [WaveZones] StormWaves = crest to trough in m (4), 0 = off.
static void stormSea() {   // the game thread, right before the zones are fed
    if (stormZone >= sea::zones.size() || !sea::levels.n) return;
    static BtStormsFn fn; static double askAt = -1e9; static double room[4], open_[4], was; static bool said;
    const double dt = (std::min)(0.2, (std::max)(0.0, now_s - was)); was = now_s;
    const bool slow = now_s - askAt > 1 || now_s < askAt; if (slow) askAt = now_s;
    if (!fn && slow) if (HMODULE m = GetModuleHandleW(L"mt_plugin_StormWeather.dll")) fn = (BtStormsFn)GetProcAddress(m, "BT_Storms");
    BtStorm s[16]; const int n = fn ? fn(s, 16) : 0;
    if (n > 1 && dedicatedServer()) {   // no camera: the storms nearest to any player
        auto d = [&](const BtStorm& q) { double m = 1e18; for (const Vec& p : players) m = (std::min)(m, hypot(q.x - p.x, q.y - p.y)); return m; };
        std::sort(s, s + n, [&](const BtStorm& a, const BtStorm& b) { return d(a) < d(b); });
    }
    if (n > 1 && fCamLoc && alive(camMgr)) { const Vec e = vec(camMgr.o, fCamLoc); std::sort(s, s + n, [&](const BtStorm& a, const BtStorm& b) { return hypot(a.x - e.x, a.y - e.y) < hypot(b.x - e.x, b.y - e.y); }); }
    static double lastX[4], lastY[4];
    for (size_t i = stormZone; i < sea::zones.size(); i++) {
        sea::Zone& z = sea::zones[i]; const int k = (int)(i - stormZone);
        if (k >= n || !znPhase[i]) { z = sea::Zone{1e9, 1e9, 1, 1, {}}; lastX[i] = 1e18; continue; }
        const bool fresh = hypot(s[k].x - lastX[i], s[k].y - lastY[i]) > 20000;
        if (slow || fresh) {   // how far round the middle the water is open, cm
            lastX[i] = s[k].x; lastY[i] = s[k].y; const double top = 90 * s[k].radius; double r = 0;
            for (bool open = true; open && r < top;) {
                for (int a = 0; a < 48 && open; a++) { double h, m; sea::levelAt(s[k].x + r * cos(a * 0.1309), s[k].y + r * sin(a * 0.1309), h, m); open = h > 5; }
                if (open) r += 10000;
            }
            open_[i] = r;
        }
        room[i] = fresh ? open_[i] : room[i] + (std::max)(-3000 * dt, (std::min)(3000 * dt, open_[i] - room[i]));   // no jumps in the sea
        z.x = s[k].x; z.y = s[k].y; z.r = 0.45 * room[i]; z.f = 0.55 * room[i] + 1;
        const double half = kStormWaves * 50 * s[k].strength * (std::max)(0.0, (std::min)(1.0, (room[i] - 30000) / 60000));   // under 300 m of open water: nothing
        const double L[2] = {9500, 5900}, A[2] = {half * 0.65, half * 0.35}, D[2] = {s[k].toward, s[k].toward + 0.6};
        for (int q = 0; q < 2; q++) {
            sea::ZoneWave& v = z.wv[q]; v.dx = sin(D[q]); v.dy = -cos(D[q]); v.k = 6.28318530717959 / L[q]; v.w = sqrt(980 * v.k); v.a = A[q];
            v.p = fmod(v.k * (v.dx * z.x + v.dy * z.y), 6.28318530717959);   // the pattern stays put while the storm moves over it
        }
        if (!said && half > 20) { said = true; MT_LOG("storm sea: a storm at %.0f %.0f, open water %.0f m round it, waves up to %.1f m more", z.x, z.y, room[i] / 100, 2 * half / 100); }
    }
}
static void readWaveZones() {
    if (iniInt(INI, L"WaveZones", L"Zones", 1) == 0) { MT_LOG("wave zones: off ([WaveZones] Zones=0)"); return; }
    std::wstring ph = iniGet(INI, L"WaveZones", L"Physics");
    kZonePhys = ph.empty() || ph == L"auto" ? -1 : (_wtoi(ph.c_str()) != 0 ? 1 : 0);
    std::vector<std::wstring> defs;
    for (int i = 1; i <= 8; i++) { std::wstring v = iniGet(INI, L"WaveZones", (L"Z" + std::to_wstring(i)).c_str()); if (!v.empty()) defs.push_back(v); }
    if (defs.empty()) defs.push_back(L"-1294546,1177122,250,120,6,120,180");
    for (auto& d : defs) {
        double q[7];
        if (swscanf_s(d.c_str(), L"%lf,%lf,%lf,%lf,%lf,%lf,%lf", &q[0], &q[1], &q[2], &q[3], &q[4], &q[5], &q[6]) != 7 || q[2] <= 0 || q[5] <= 1) {
            MT_LOG("wave zones: skipped \"%ls\" (x,y,radius m,falloff m,height m,length m,direction deg)", d.c_str());
            continue;
        }
        if (sea::zones.size() >= 4) { MT_LOG("wave zones: the material holds 4 -- \"%ls\" skipped", d.c_str()); continue; }
        sea::Zone z{q[0], q[1], q[2] * 100, q[3] * 100, {}};
        const double half = q[4] * 50;   // cm, half the crest-to-trough height
        const double L[2] = {q[5] * 100, q[5] * 62}, A[2] = {half * 0.69, half * 0.31}, D[2] = {q[6], q[6] + 30};
        for (int k = 0; k < 2; k++) {
            sea::ZoneWave& v = z.wv[k];
            v.dx = cos(D[k] * 3.14159265358979 / 180); v.dy = sin(D[k] * 3.14159265358979 / 180);
            v.k = 6.28318530717959 / L[k]; v.w = sqrt(980 * v.k); v.a = A[k];
        }
        sea::zones.push_back(z);
        MT_LOG("wave zones: zone %c at %.0f %.0f, %.0f m + %.0f m falloff, %.1f m waves %.0f m long toward %.0f deg (period %.1f s)",
               'A' + (int)sea::zones.size() - 1, q[0], q[1], q[2], q[3], q[4], q[5], q[6], 6.28318530717959 / z.wv[0].w);
    }
    kStormWaves = iniNum(INI, L"WaveZones", L"StormWaves", kStormWaves);
    if (kStormWaves > 0) { stormZone = sea::zones.size(); while (sea::zones.size() < 4 && sea::zones.size() < stormZone + 2) sea::zones.push_back(sea::Zone{1e9, 1e9, 1, 1, {}}); }   // free slots for the storms (stormSea)
    if (kZonePhys == 1) sea::zonesPhysics = !sea::zones.empty();
    kCamPush = iniInt(INI, L"WaveZones", L"CamPush", 1) != 0;
    kCamBand = iniNum(INI, L"WaveZones", L"CamBand", -1);
    kCamClear = iniNum(INI, L"WaveZones", L"CamClear", 40);
    kCamDead = iniNum(INI, L"WaveZones", L"CamDeadBand", 15);
    kSpray = iniInt(INI, L"WaveZones", L"Spray", 1) != 0;
    MT_LOG("wave zones: %zu zone(s), physics %s", sea::zones.size(), kZonePhys < 0 ? "once the water material draws them" : kZonePhys ? "on (forced)" : "off");
}
static volatile LONG zoneNamesReady;
static void resolveZoneNames() {   // the scan thread (every name is a walk of the FName pool)
    if (sea::zones.empty() || InterlockedCompareExchange(&zoneNamesReady, 0, 0)) return;
    uint32_t t = (uint32_t)api->name_index("WaveZoneTime");
    if (!t) return;   // the water material without zones (yet): asked again in 5 s
    for (size_t i = 0; i < sea::zones.size(); i++) {
        char n[32];
        snprintf(n, sizeof n, "WaveZone%cArea", 'A' + (int)i); znArea[i] = (uint32_t)api->name_index(n);
        snprintf(n, sizeof n, "WaveZone%cWave1", 'A' + (int)i); znWave[i][0] = (uint32_t)api->name_index(n);
        snprintf(n, sizeof n, "WaveZone%cWave2", 'A' + (int)i); znWave[i][1] = (uint32_t)api->name_index(n);
        snprintf(n, sizeof n, "WaveZone%cPhase", 'A' + (int)i); znPhase[i] = (uint32_t)api->name_index(n);   // r5: 0 with an older Crisp Sky
    }
    znTime = t;
    InterlockedExchange(&zoneNamesReady, 1);
}
// every frame (game thread): the zones and the clock into the ocean's surface material; physics follows the material
static void waveZonesFeed() {
    if (!fWaterMid || !fMidVector || !fMidScalar) return;
    if (InterlockedCompareExchange(&wakeNamesReady, 0, 0) && alive(waterBody)) {   // the wake: its own names, zones or not
        static uintptr_t wakeTo;
        uintptr_t s = 0; api->process_event(waterBody.o, fWaterMid, &s);
        if (s) { wakeFeed(s, s != wakeTo); wakeTo = s; }
    }
    if (sea::zones.empty()) return;
    stormSea();
    const bool named = InterlockedCompareExchange(&zoneNamesReady, 0, 0) != 0;
    if (kZonePhys < 0 && named != sea::zonesPhysics) {
        sea::zonesPhysics = named;
        MT_LOG("wave zones: %s", named ? "the water material draws them -- boats and swimmers ride them" : "not drawn -- not ridden");
    }
    if (!named || !alive(waterBody)) return;
    // waves3 (Crisp Sky): the same parameters into the UNDERWATER post process as well -- its above/under split adds the
    // zone height only when they are fed (else a dark-green sky at the waterline inside a zone)
    uintptr_t mids[2] = {0, 0};
    api->process_event(waterBody.o, fWaterMid, &mids[0]);
    if (fUwMid) api->process_event(waterBody.o, fUwMid, &mids[1]);
    static uintptr_t fedTo[2]; static double fedAt[2];
    for (int m = 0; m < 2; m++) {
        const uintptr_t mid = mids[m];
        if (!mid) continue;
        const bool all = mid != fedTo[m] || now_s - fedAt[m] > 2 || now_s < fedAt[m];   // the zones themselves: on a new instance, and every 2 s; a storm's move, so every frame
        if (all) { fedTo[m] = mid; fedAt[m] = now_s; }
        {
            for (size_t i = all ? 0 : stormZone; i < sea::zones.size(); i++) {
                const sea::Zone& z = sea::zones[i];
                struct { uint32_t name, number; float v[4]; } p{znArea[i], 0, {(float)z.x, (float)z.y, (float)z.r, (float)z.f}};
                if (p.name) (nanguard::okMid("material vector p", &p, 4) ? api->process_event(mid, fMidVector, &p) : 0);
                for (int k = 0; k < 2; k++) {
                    const sea::ZoneWave& w = z.wv[k];
                    struct { uint32_t name, number; float v[4]; } q{znWave[i][k], 0, {(float)w.dx, (float)w.dy, (float)w.k, (float)w.a}};
                    if (q.name) (nanguard::okMid("material vector q", &q, 4) ? api->process_event(mid, fMidVector, &q) : 0);
                }
            }
        }
        // the clock, every frame: the server's world time (a float: 1 ms steps up to ~4.6 h of server time, coarser after)
        struct { uint32_t name, number; float v; } c{znTime, 0, (float)sea::zoneClock};
        (nanguard::okMid("material scalar c", &c, 1) ? api->process_event(mid, fMidScalar, &c) : 0);
        // r5: and each zone's two phases w T, wrapped in double: (phase 1, phase 2, 0, 0), exact at any uptime
        for (size_t i = 0; i < sea::zones.size(); i++) {
            if (!znPhase[i]) continue;
            const sea::Zone& z = sea::zones[i];
            struct { uint32_t name, number; float v[4]; } ph{znPhase[i], 0, {(float)fmod(z.wv[0].w * sea::zoneClock - z.wv[0].p, 6.28318530717959),
                                                                          (float)fmod(z.wv[1].w * sea::zoneClock - z.wv[1].p, 6.28318530717959), 0, 0}};
            (nanguard::okMid("material vector ph", &ph, 4) ? api->process_event(mid, fMidVector, &ph) : 0);
        }
    }
}
// ---- camera push-out in zone crests (30 Nov 2026, Crisp Sky: only the plugin can do it) ----
// The engine switches its underwater view on only within its own band of ITS surface (the ocean's Gerstner waves,
// +-max(MaxHeight, attenuation x 10)). A wave-zone crest stands metres above that band, so a camera inside one sees
// straight into the drawn water. When the camera is under the drawn surface (Gerstner + zones) but over the engine's
// surface + the band, the active camera boom of the view target is lifted (SpringArm TargetOffset.Z, eased) until the
// camera is just over the drawn water; it settles back when the crest has passed. Never while the player swims (the
// swim's flying mode) or more than 3 m under the drawn surface (a real dive, a submarine). [WaveZones] CamPush (1),
// CamBand cm (the engine's band; default the ocean's amplitude sum + 100), CamClear cm (40, the margin over the water).
struct ArmLift { Ref arm; double base[3]; };
static std::vector<ArmLift> camArms;    // the booms lifted now, with their own TargetOffset
static Ref camArmsOf;                   // whose booms they are
static double camLift;                  // cm applied now
static void camArmsRelease() {
    static int oTO = -2;
    if (oTO == -2) { uintptr_t c = api->find_object("Class", "SpringArmComponent", "/Script/Engine"); oTO = c ? off(c, "TargetOffset") : -1; }
    for (auto& a : camArms) if (alive(a.arm) && oTO >= 0) wr(a.arm.o + oTO, a.base, 24);
    camArms.clear(); camArmsOf = {}; camLift = 0;
}
static void camPushOut() {
    // r2 (the user: the waterline split can still be seen through): everywhere now, not only in zones -- the camera is
    // never left inside a dead band of +-CamDeadBand (15 cm) of the drawn water; zones keep their crest push on top.
    if (!kCamPush || !sea::base || !fCamLoc || !alive(camMgr)) { if (!camArms.empty()) camArmsRelease(); return; }
    static uintptr_t cArm = api->find_object("Class", "SpringArmComponent", "/Script/Engine");
    static int oTO = cArm ? off(cArm, "TargetOffset") : -1;
    static uintptr_t fViewTarget = findFn("GetViewTarget", "PlayerCameraManager");
    static uintptr_t cChar = api->find_object("Class", "Character", "/Script/Engine");
    static int oCMC = cChar ? off(cChar, "CharacterMovement") : -1;
    static uintptr_t cCMC = api->find_object("Class", "CharacterMovementComponent", "/Script/Engine");
    static int oMode = cCMC ? off(cCMC, "MovementMode") : -1;
    if (!cArm || oTO < 0 || !fViewTarget || !fCompsByClass) return;
    const Vec eye = vec(camMgr.o, fCamLoc);
    const double raw = eye.z - camLift;                                  // where the camera would be without our lift
    const double drawn = sea::base + sea::height(eye.x, eye.y);          // Gerstner + zones
    const double engine = sea::base + sea::height(eye.x, eye.y) - sea::swellHeight(eye.x, eye.y, sea::zoneClock);
    double band = kCamBand;
    if (band < 0) { band = 100; for (auto& w : sea::list) band += w.a; }
    double need = 0;
    const double top = drawn + kCamDead + 5;                             // where a lifted camera sits: over the band
    if (fabs(raw - drawn) < kCamDead || (camLift > 0 && raw < top && raw > drawn - kCamDead)) need = top - raw;   // held while lifted: no jitter
    if (!sea::zones.empty() && sea::zonesPhysics && raw < drawn + kCamClear && raw > engine + band && raw > drawn - 300)
        need = (std::max)(need, drawn + kCamClear - raw);                // a zone crest over the engine's band
    // seethru (18 Dec 2026, user: a swimmer's camera "gets underwater because it's not syncing up fast enough with the
    // waves", see-through moments): the dead band above only caught a camera within 15 cm of the drawn water, so a
    // spectrum crest standing over the camera left it inside the water -- and over the engine's own (Gerstner) surface
    // the engine's underwater view is off there, so the surface's underside showed with no murk. A crest within 3 m
    // over the camera now lifts it (granted below: a swimmer at the surface always, anything else only over the
    // engine's surface, where it would be seen through), 0.1 s ahead of a rising crest.
    const double lead = (std::max)(0.0, sea::rate(eye.x, eye.y)) * 0.1;
    const bool crest = raw < drawn - kCamDead && raw > drawn - 300;
    double needCrest = crest ? top + lead - raw : 0;
    if ((need > 0 || needCrest > 0) && sea::dryHere(eye.x, eye.y, eye.z, 0)) need = needCrest = 0;   // in a dry interior the water is not drawn
    if (need > 0 || needCrest > 0) {
        struct { uintptr_t ret; } vt{0};
        api->process_event(camMgr.o, fViewTarget, &vt);
        uintptr_t tgt = vt.ret;
        bool swimTop = false;
        if (tgt && cChar && api->is_a(classOf(tgt), cChar) && oCMC >= 0 && oMode >= 0) {
            uintptr_t cmc = get<uintptr_t>(tgt + oCMC);
            // wake4: never while it falls in (the "teleport" feel); r2: a swimmer at the surface is lifted out of the band,
            // a swimmer under it (diving) is left alone
            const uint8_t mode = cmc ? get<uint8_t>(cmc + oMode) : 0;
            if (mode == 3) need = needCrest = 0;                             // MOVE_Falling: going in
            else if (mode == 4 || mode == 5) {                               // swimming: only at the surface
                if (vec(tgt, fLoc).z < drawn - 120) need = needCrest = 0; else swimTop = true;
            }
        } else if (tgt && api->is_a(classOf(tgt), cVeh) && classNum(classOf(tgt), L"Submarine", 0) > 0 && vec(tgt, fLoc).z < drawn - 200)
            need = needCrest = 0;                                            // a submarine under the water
        if (needCrest > 0 && (swimTop || raw > engine)) need = (std::max)(need, needCrest);   // seethru, above
        if (need > 0 && tgt && tgt != camArmsOf.o) {                      // a new view target: its booms
            camArmsRelease();
            CompsParm p = {cArm, 0, 0, 0};
            api->process_event(tgt, fCompsByClass, &p);
            for (int i = 0; p.data && i < p.num && i < 8; i++) {
                uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
                if (!c) continue;
                ArmLift a{{get<int>(c + L().obj_index, -1), c}, {0, 0, 0}};
                rd(c + oTO, a.base, 24);
                camArms.push_back(a);
            }
            camArmsOf = {get<int>(tgt + L().obj_index, -1), tgt};
        }
    }
    if (camArms.empty()) return;
    const double k = 1 - exp(-dt * (need > camLift ? 10.0 : 3.0));       // up fast, down gently
    camLift += (need - camLift) * k;
    if (need > camLift && eye.z < drawn + kCamDead) camLift = need;      // seethru: an eye in the water is lifted out at once, not eased

    if (need <= 0 && camLift < 1) { camArmsRelease(); return; }
    for (auto& a : camArms) {
        if (!alive(a.arm)) continue;
        double v[3] = {a.base[0], a.base[1], a.base[2] + camLift};
        wr(a.arm.o + oTO, v, 24);
    }
}
namespace swallow { static bool inGut(); }
// seethru (18 Dec 2026, user: "a ship going underwater makes a patch in which you see through"): the water clip cut the
// sea over a dry box wherever the surface lay inside it, so a sunk deck showed through a hole in the sea. seethru2 (user:
// see-through spots in the speedboat's bottom from above, "not like that before"): judging each box alone dropped a small
// boat's boxes whenever it pitched into a swell, and the sea showed inside the hull. Now a whole BOAT is judged: it counts
// as swamped only when even its highest box top lies more than [Depth] DryAwash cm (100; -1 = never) under the drawn water
// for 3 s on end, and dry again after 1 s back over that line. Until then every box clips, dipping or not.
struct Swamp { double since = 0; bool on = false; };
static std::unordered_map<uintptr_t, Swamp> swamps;   // shortcut: never pruned (a few bytes a boat seen), prune if it ever matters
static double kDryAwash = 100;
static bool boatSwamped(const DryBoat& b, double now) {
    if (kDryAwash < 0 || !sea::base || b.box.empty()) return false;
    const Vec o = vec(b.r.o, fLoc), fw = vec(b.r.o, fFwd), rt = vec(b.r.o, fRight), up = vec(b.r.o, fUp);
    double least = 1e18;   // how far the least submerged box top lies under the water (cm, < 0 = over it)
    for (auto& x : b.box) {
        const Vec c = (x.first + x.second) * 0.5, e = (x.second + x.first * -1.0) * 0.5;
        const Vec tc = o + fw * c.x + rt * c.y + up * (c.z + e.z);
        least = (std::min)(least, sea::surface(tc.x, tc.y, sea::base) - tc.z);
    }
    Swamp& sw = swamps[b.r.o];
    const bool under = least > kDryAwash;
    if (under == sw.on) { sw.since = 0; return sw.on; }
    if (!sw.since) sw.since = now;
    if (now - sw.since > (under ? 3.0 : 1.0)) {
        sw.on = under; sw.since = 0;
        MT_LOG("water dark: a boat's hull %s (highest dry box top %.0f cm under the water)", under ? "is swamped -- the sea shows over it" : "is dry again", least);
    }
    return sw.on;
}
static bool swampedNow(uintptr_t o) { auto it = swamps.find(o); return it != swamps.end() && it->second.on; }
// seethru3 (18 Dec 2026, user on a loaded coaster at 30 km/h: at low fps "the water up front is not being rendered ...
// like I'm sailing on thin air"): the clip boxes, the sub's cabin and the lamps are placed from the actors' transforms at
// the moment of the feed. The camera-update hook (after the physics, the frame the GPU draws) stops being seen in most
// sessions (15:31, 16:10, 16:26 logs: "the camera update stopped being seen"), and then the plugin's tick fed them --
// the first ReceiveTick, BEFORE the frame's physics moved the hulls. So the boxes stood one physics step behind the drawn
// hull (up to 1/30 s of travel a frame; 0.3 m at 30 km/h, more for slower frames and when a tick was missed), cutting the
// sea behind/beside the stern and leaving it inside the bow. waterFeed(lead) now moves every box, cabin and lamp-free
// part on by its actor's velocity x lead: the tick passes the physics time this frame will run (once a frame), the camera
// hook 0. shortcut: linear only (no turn rate), good enough until boats spin fast near the camera.
static double feedLead;   // s: how far ahead of its read transform each hull will be drawn
static void waterFeed() {
    LARGE_INTEGER f, n;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&n);
    const double t = (double)n.QuadPart / f.QuadPart, step = (std::min)(t - feedAt, 0.1) / kLampFade;
    feedAt = t;
    if (!kWaterDark || !fUwMid || !sea::base || !fCamLoc || !alive(camMgr) || !alive(waterBody)) return;
    const Vec eye = vec(camMgr.o, fCamLoc);
    const double under = sea::base - eye.z;
    const bool dry = inWorld(drySub);
    {   // the same dry places for the swim and the depth dimmer (sea::dryHere), whether or not the water gets them
        std::vector<sea::DryBox> pub;
        auto put = [&](uintptr_t a, Vec c, Vec e, bool cabin) {
            const Vec o = vec(a, fLoc) + vec(a, fVel) * feedLead, fw = vec(a, fFwd), rt = vec(a, fRight), up = vec(a, fUp);   // seethru3
            const Vec w = o + fw * c.x + rt * c.y + up * c.z;
            pub.push_back({{w.x, w.y, w.z}, {fw.x, fw.y, fw.z}, {up.x, up.y, up.z}, {e.x, e.y, e.z}, cabin});
        };
        for (auto& b : dryBoats)
            if (inWorld(b.r) && !boatSwamped(b, t))   // seethru2: a swamped hull is wet; tug2 r5: and one out of the world is gone
                for (auto& x : b.box) put(b.r.o, (x.first + x.second) * 0.5, (x.second + x.first * -1.0) * 0.5, false);
        if (dry) put(drySub.o, {0, 0, 0}, {0, 0, 0}, true);
        std::lock_guard<std::mutex> g(sea::dryLock);
        sea::dry.swap(pub);
        sea::dryAt = GetTickCount64();
    }
    static bool dryWas;
    static int boxesWas;   // box slots fed last frame
    if (under < -1000 && !dry && !dryWas && dryBoats.empty() && !boxesWas) return;

    static uint32_t nSea, nLamp[kLamps][3], nDry[3], nBox[kDryCap][3];
    if (!nSea) {   // the names come from the scan thread (resolveWaterNames): no pool walk here
        if (!InterlockedCompareExchange(&waterNamesReady, 0, 0)) {
            static bool said;
            if (InterlockedCompareExchange(&waterNamesFailed, 0, 0) && !said) { said = true; MT_LOG("water dark: this underwater material has no darkness (Crisp Sky missing or older): nothing done"); }
            return;
        }
        memcpy(nLamp, wnLamp, sizeof nLamp);
        memcpy(nDry, wnDry, sizeof nDry);
        memcpy(nBox, wnBox, sizeof nBox);
        const int named = wnNamed;
        if (named < kDryBoxes) MT_LOG("water dark: %d dry box(es) asked for, the material names %d -- %d used", kDryBoxes, named, named);
        kDryBoxes = named;
        nSea = wnSea;
    }
    auto vector = [&](uintptr_t mid, uint32_t name, double r, double g, double b, double a) {
        struct { uint32_t name, number; float v[4]; } p{name, 0, {(float)r, (float)g, (float)b, (float)a}};
        if (mid && name) (nanguard::okMid("material vector p", &p, 4) ? api->process_event(mid, fMidVector, &p) : 0);
    };
    uintptr_t mid = 0;
    api->process_event(waterBody.o, fUwMid, &mid);
    if (!mid) return;
    // round 2: in a wave zone the water at the camera is the swell's, not the flat sea (interiors read as flooded)
    // wake3: flat again. Since Crisp waves3 the underwater material adds the zone height itself from the WaveZone*
    // parameters fed to it (waveZonesFeed); adding it here as well counted the swell twice at the camera (the tinted
    // lower half of the screen at the waterline inside a zone).
    // the swallow's gut lies hundreds of metres down: a sea 8 m over the camera there, or Crisp Sky's darkness blacks it out
    struct { uint32_t name, number; float v; } level{nSea, 0, (float)(swallow::inGut() ? eye.z + 800 : sea::base)};
    (nanguard::okMid("material scalar level", &level, 1) ? api->process_event(mid, fMidScalar, &level) : 0);

    if (dry || dryWas) {
        Vec o{}, fw{}, up{};
        if (dry) { o = vec(drySub.o, fLoc) + vec(drySub.o, fVel) * feedLead; fw = vec(drySub.o, fFwd); up = vec(drySub.o, fUp); }   // seethru3
        uintptr_t surface = 0;
        if (fWaterMid) api->process_event(waterBody.o, fWaterMid, &surface);
        // 28 Dec 2026 (two-player test, the guest: "the sub's glass stands outside the sub, as if there were two"): the underwater
        // picture paints the sub's dome once more at the place given here. A sub another PC steers is drawn a little off that
        // place, so from outside it gets none; from inside its cabin everything stays as it was.
        bool paint = dry;
        if (dry && !simulatesHere(drySub.o)) {
            const double rel[3] = {eye.x - o.x, eye.y - o.y, eye.z - o.z}, f3[3] = {fw.x, fw.y, fw.z}, u3[3] = {up.x, up.y, up.z};
            paint = sea::cabinHolds(rel, f3, u3, 60);
        }
        for (uintptr_t m : {mid, surface}) {
            vector(m, nDry[0], o.x, o.y, o.z, dry && (m == surface || paint) ? 1 : 0);
            vector(m, nDry[1], fw.x, fw.y, fw.z, 0);
            vector(m, nDry[2], up.x, up.y, up.z, 0);
        }
        if (dry != dryWas) MT_LOG("water dark: %s", dry ? "a submarine's cabin is kept dry" : "no submarine at the camera");
        dryWas = dry;
    }
    if (nBox[0][0] && (!dryBoats.empty() || boxesWas)) {
        uintptr_t surface = 0;
        if (fWaterMid) api->process_event(waterBody.o, fWaterMid, &surface);
        int n = 0, awash = 0;
        for (auto& b : dryBoats) {
            if (!inWorld(b.r)) continue;   // tug2 r5: the slot is zeroed below (boxesWas)
            if (swampedNow(b.r.o)) { awash += (int)b.box.size(); continue; }   // seethru2: the sea shows over a swamped hull
            const Vec o = vec(b.r.o, fLoc) + vec(b.r.o, fVel) * feedLead, fw = vec(b.r.o, fFwd), rt = vec(b.r.o, fRight), up = vec(b.r.o, fUp);   // seethru3
            for (auto& x : b.box) {
                if (n >= kDryBoxes) break;
                const Vec c = (x.first + x.second) * 0.5, e = (x.second + x.first * -1.0) * 0.5;
                const Vec w = o + fw * c.x + rt * c.y + up * c.z;
                for (uintptr_t m : {mid, surface}) {
                    vector(m, nBox[n][0], w.x, w.y, w.z, e.x);
                    vector(m, nBox[n][1], fw.x, fw.y, fw.z, e.y);
                    vector(m, nBox[n][2], up.x, up.y, up.z, e.z);
                }
                n++;
            }
        }
        for (int i = n; i < boxesWas; i++)
            for (uintptr_t m : {mid, surface}) vector(m, nBox[i][0], 0, 0, 0, 0);
        if ((n > 0) != (boxesWas > 0)) MT_LOG("water dark: %s", n ? "boats' interiors kept dry" : "no boat's interior to keep dry");
        static int awashWas; static double awashSaid;   // at most a line every 5 s: boxes bob in and out in a swell
        if (awash != awashWas && t - awashSaid > 5) { awashSaid = t; MT_LOG("water dark: %d dry box(es) of swamped hulls left unclipped", awash); awashWas = awash; }
        boxesWas = n;
    }
    if (under < 0 && !dry) return;

    static LampSlot slot[kLamps];
    static std::vector<LampRank> lit;
    lit.clear();
    for (auto& c : nearLamps) {
        Lamp l;
        const bool on = alive(c.r) && readLamp(c.r.o, l, false);
        if (on) {
            Vec d = l.at + eye * -1.0;
            double cm = sqrt(dot(d, d));
            // one at the eye (own torch, cabin) always gets a slot
            lit.push_back({c.r, (cm < 600 ? 1e7 : 0) + l.near3m / (1 + cm * cm / 1e6), !c.lit});
        }
        c.lit = on;
    }
    slotLamps(slot, lit, step);
    int shown = 0;
    for (int i = 0; i < kLamps; i++) {
        Lamp l;
        if (!slot[i].r.o || !alive(slot[i].r) || !readLamp(slot[i].r.o, l, true)) { vector(mid, nLamp[i][0], 0, 0, 0, 0); continue; }   // reach 0 = no lamp
        const double k = l.cd * slot[i].gain;
        vector(mid, nLamp[i][0], l.at.x, l.at.y, l.at.z, l.reach);
        vector(mid, nLamp[i][1], l.axis.x, l.axis.y, l.axis.z, l.cosOuter);
        vector(mid, nLamp[i][2], l.rgb[0] * k, l.rgb[1] * k, l.rgb[2] * k, l.falloff + (std::min)(l.cosSpan / 2, 0.98));
        shown++;
    }
    LARGE_INTEGER done;
    QueryPerformanceCounter(&done);
    feedMs += (done.QuadPart - n.QuadPart) * 1000.0 / f.QuadPart; feeds++;
    static double saidAt;
    if (t - saidAt > 30 && under > 0) {
        saidAt = t;
        MT_LOG("water dark: cost a frame %.3f ms finding + %.3f ms following", pickMs / (std::max)(picks, 1), feedMs / feeds);
        pickMs = feedMs = 0; feeds = picks = 0;
        MT_LOG("water dark: camera %.0f m under, %d lamps handed to the water (%zu lit of %zu about, %zu loaded)", under / 100,
               shown, lit.size(), nearLamps.size(), lampsSeen.size());
    }
}

// BlueprintModifyCamera: every camera modifier calls it (the game always has the engine's camera shake one) from inside
// the camera update. An event on an actor (BlueprintUpdateCamera) never reaches the loader's hook; this is a UObject's.
static void waterPick(const Vec* eye, const std::vector<Ref>& boats) {
    LARGE_INTEGER f, a, b;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&a);
    waterFind(eye, boats);
    QueryPerformanceCounter(&b);
    pickMs += (b.QuadPart - a.QuadPart) * 1000.0 / f.QuadPart; picks++;
}

static double camHookAt;
static int onCameraUpdate(uintptr_t, uintptr_t, void*, void*) {
    LARGE_INTEGER f, n;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&n);
    const double t = (double)n.QuadPart / f.QuadPart;
    if (t - camHookAt > 0.002) {                                 // several modifiers, one frame
        if (!camHookAt) MT_LOG("water dark: lamps follow the camera update");
        camHookAt = t;
        feedLead = 0;   // seethru3: after the physics -- the transforms are the drawn ones
        waterFeed();
    }
    return 0;
}
// From the tick: only while the camera update is not seen (then they may trail a frame, as before)
static void waterFeedFallback() {
    LARGE_INTEGER f, n;
    QueryPerformanceFrequency(&f); QueryPerformanceCounter(&n);
    if ((double)n.QuadPart / f.QuadPart - camHookAt < 0.25) return;
    static bool said;
    if (!said && camHookAt) { said = true; MT_LOG("water dark: the camera update stopped being seen: lamps follow the tick"); }
    // seethru3: once a frame (dt > 0 only on the frame's first tick, the one before the physics), led by the physics time
    // this frame runs; a second tick in the same frame would overwrite that with unled transforms, so it feeds nothing
    if (dt <= 0) return;
    feedLead = dt;
    waterFeed();
}

// Treasure on the floor (21 Nov 2026, user: the cutlass and the bell float, "not at the seabed"). The spawners' heights come
// from the depth model, which near the shore is not the visible ground (the vanilla landscape or Arini's own, unknown to
// the build). So each treasure / junk cargo within [SeaLife] TreasureRange cm of the player is traced straight down from
// under its bounds, once, and put on whatever it hits (floor, landscape, rock, ruin) -- found by halving the trace length,
// a hit test only. Nothing under it yet (its ground not streamed in): asked again on a later pass.
static std::vector<Ref> treasureSeen;
static std::unordered_map<uintptr_t, int> treasureDone;   // actor -> object index it was settled as
static double kTreasureRange = 15000;
// Spawner ticks (28 Nov 2026, the moretuning-1e measurement: Arini's 4,734 MilitarySupplyBoxEmptySpawner_01_C cost 63.3
// vs 67.2 fps, ~0.9 ms a frame). An interval tick keeps every actor in UE's cooling-down list, which
// FTickTaskLevel::ScheduleTickFunctionCooldowns (exe+4445410) walks each frame: 1.52 ms with the map, 0.64 without.
// A cargo spawner's tick is its respawn (AMTCargoSpawner: Configs' SpawnCooltimeSecondsMin/Max, Net_Cargo); nobody
// sees a crate respawn 300 m away. So every MTCargoSpawner beyond [SeaLife] SpawnerTickRange (m, 2 x TreasureRange;
// 0 = off) from every player has its actor tick switched off, and on again once a player comes within it -- only the
// ones this plugin switched off (the spawn grid below decides when).
// shortcut: the players are the ones this machine knows (refreshPlayers: every player on a server, only the local one
// on a client). A dedicated server needs this plugin running there for its own spawners to sleep; a client switching its
// copies off only saves its own frame (the server decides the respawn).
static double kSpawnerTickM = -1;
static uintptr_t cCargoSpawner;
static std::vector<Ref> spawnersSeen;
static unsigned spawnersGen, treasureGen;   // bumped each time the scan hands over a new list
// 29 Nov 2026 (the Loader: mt_plugin_Sea.dll 19-28 ms once a second for ~20 s after a world loads -- 300 flips a pass
// while the spawners settled in, 19:13:59-19:14:21): a pass stops at ~1.5 ms and resumes where it stopped.
// 23 Dec 2026 (42 fps with the ~5,000 spawners ticking, 72 without, 63 with the round-robin over all of them): the spawn
// grid (spawn_grid.hpp). Spawners and items are bucketed by [SeaLife] SpawnerCellM (m, 256) cells once, when first seen;
// a pass only touches the ones in cells that came within range of a player or left it, so with nobody crossing a cell
// line it does nothing. A new actor is settled the moment it is placed: after a load every far one goes off on its
// first visit, and passes run every frame (still ~1.5 ms each) until that first sweep is done.
static double kSpawnerCellM = 256;
static int kSpawnerFlips = 400;   // [SeaLife] SpawnerFlips: switches a pass at most; the 1.5 ms is the real limit
static LONGLONG tickPassEnd;   // QPC deadline of the current pass
static bool tickPassOver() { LARGE_INTEGER q; QueryPerformanceCounter(&q); return q.QuadPart > tickPassEnd; }
#include "spawn_grid.hpp"
static spawngrid::Grid spawnerGrid, treasureGrid;
// 26 Dec 2026: switching off a tick that is COOLING DOWN walks UE's whole linked list of them (FTickTaskLevel::
// RemoveTickFunction), 0.5-1 ms each with 5,000 spawners in it: one spawner a pass, 8 minutes to settle after every load, and
// the ~4,300 BP_TR_ items behind them kept ticking (and being queued) every frame all that time. In the frame it has just
// run it is only in the short reschedule list. So a cooling one waits here and is switched off in that frame.
static std::vector<Ref> coolingOff;
static int tickState(uintptr_t o) { return get<uint8_t>(o + 0x30 + 0xB); }   // AActor::PrimaryActorTick: 0 disabled, 1 enabled, 2 cooling down
struct SpawnerCb {
    uintptr_t fSet, fIs;
    bool alive(int i, uintptr_t o) { return boats::alive(Ref{i, o}) && api->is_a(classOf(o), cCargoSpawner); }   // an address reused under the same index is not a spawner
    spawngrid::Pt locate(uintptr_t o) { Vec v = vec(o, fLoc); return {v.x, v.y}; }   // a spawner never moves: asked once
    bool keep(uintptr_t) { return false; }
    bool setOff(uintptr_t o) {
        bool on = false; api->process_event(o, fIs, &on);
        if (!on) return false;   // the game's own off: not ours to switch back
        if (tickState(o) == 2) { coolingOff.push_back({get<int>(o + L().obj_index, -1), o}); return true; }
        bool v = false; api->process_event(o, fSet, &v);
        return true;
    }
    void setOn(uintptr_t o) { bool v = true; api->process_event(o, fSet, &v); }
    bool over() { return tickPassOver(); }
};
// Once a frame, between the ticks and the next frame's start.
static void coolingSweep() {
    static uintptr_t fSet = findFn("SetActorTickEnabled", "Actor");
    for (size_t i = 0; i < coolingOff.size();) {
        const Ref r = coolingOff[i];
        bool done = !alive(r);
        if (!done && tickState(r.o) != 2) {
            auto e = spawnerGrid.ents.find(r.o);
            if (e != spawnerGrid.ents.end() && e->second.off) { bool v = false; api->process_event(r.o, fSet, &v); }   // else a player came near meanwhile
            done = true;
        }
        if (done) { coolingOff[i] = coolingOff.back(); coolingOff.pop_back(); } else i++;
    }
}
struct PendingDrop { int idx; double drop, at; };
static std::unordered_map<uintptr_t, PendingDrop> treasurePending;   // a drop must stay the same for 8 s: after a teleport the ground is still streaming in
// Winchable treasure (23 Nov 2026, user: the winch hook will not take the treasure). A spawner's cargo is KINEMATIC
// (MTCargoSpawner.bSimulateCargo is off; Sea log 23 Nov 11:22: the hook sat on BP_TR_LeadPig's Mesh, "collision 3,
// own/kinematic", and nothing moved), so a winch had nothing to pull; a hand drop turns it simulating (11:28 "3/2S").
// Spawning it simulating would drop every far item through the floor (the floor's collision cells stream only ~400 m
// round a player), so a settled item is switched on here the cargo's own way (Net_bEnableSimulation + its OnRep, what a
// drop does), and back to kinematic at 2x TreasureRange while nothing carries it. Authority only (single player / host).
static uintptr_t fCargoSimRep;
static int oCargoSim = -2, oCargoCarrier = -1, oCargoMover = -1;
static std::unordered_map<uintptr_t, int> treasureSim;   // actor -> object index this plugin switched to physics
static int g_physBudget = 0;      // 25 Nov: one Blueprint event per spawner crossing the range is thousands of calls a
                                    // second with the seabed's spawners - budget them (see the perf work)
static bool treasurePhysics(uintptr_t o, bool on) {
    if (g_physBudget <= 0) return false;
    g_physBudget--;
    if (oCargoSim == -2) {
        uintptr_t c = api->find_object("Class", "MTCargo", "/Script/MotorTown");
        oCargoSim = c ? off(c, "Net_bEnableSimulation") : -1;
        oCargoCarrier = c ? off(c, "Net_CarrierComponent") : -1;
        oCargoMover = c ? off(c, "Net_MovementOwnerPC") : -1;
        fCargoSimRep = api->find_object("Function", "OnRep_EnableSimulation", "MTCargo");
        if (oCargoSim < 0 || !fCargoSimRep) MT_LOG("treasure physics off: MTCargo.Net_bEnableSimulation %d, OnRep_EnableSimulation %d", oCargoSim, !!fCargoSimRep);
    }
    if (oCargoSim < 0 || !fCargoSimRep) return false;
    if ((oCargoCarrier >= 0 && get<uintptr_t>(o + oCargoCarrier)) || (oCargoMover >= 0 && get<uintptr_t>(o + oCargoMover))) return false;   // held or loaded: the game's
    if (fHasAuth) { bool auth = false; api->process_event(o, fHasAuth, &auth); if (!auth) return false; }
    uint8_t b = on ? 1 : 0;
    if (!wr(o + oCargoSim, &b, 1)) return false;
    api->process_event(o, fCargoSimRep, nullptr);
    return true;
}
// Treasure item ticks (28 Nov 2026, moretuning-1e: the BP_TR_ items tick every frame over the whole map, ~1,300
// ExecuteTicks a frame, ~0.4 ms, ~4% -- TinMug 217, ChinaPlate 198, GlassJar 189, ...). The same real tick-off as the
// spawners, beyond the same range, on the same budget. An item keeps ticking while it is carried or loaded (its carrier
// or mover is set), and while this plugin has it simulating (treasureSim, near a player anyway). settleTreasure and
// treasurePhysics never need the item's tick: they trace, teleport and set its replicated flag. An item switched off keeps
// its place in the grid (it does not move: kinematic, not carried); an awake one is asked again when its cell changes,
// and a held or simulating one every pass (the grid's watch list).
// 28 Nov treasuretick3 (moretuning-1e at 17:35: "2074 off" and still ~1,300 BP_TR_ ticks a frame): MTCargo has a SECOND
// FActorTickFunction at actor+0x398 (IT_Common_Cargo_C the same), sharing the primary's vtable; its ExecuteTick (exe
// 39b0a80) calls the actor's TickActor too, and SetActorTickEnabled touches only the primary at +0x30. It is switched
// with FTickFunction::SetTickFunctionEnable (exe 44474e0 on the 16 Nov exe), found as the second call in
// AActor::SetActorTickEnabled; only where the second tick's vtable is the primary's and its bCanEverTick (+0xA bit 2) is set.
using TickEnableFn = void (*)(void* tick, bool on);
static TickEnableFn tickEnable;
static int kCargoTick2 = 0x398;
static void findTickEnable() {
    // 0.7.21: MTCargo grew (SecuredPalletMesh, LoosePalletMesh) and the second tick moved with it (0x398 -> 0x3a8); it sits
    // right after the reflected InteractableComponent pointer in both builds, so it is placed from that
    if (uintptr_t cg = api->find_object("Class", "MTCargo", "/Script/MotorTown")) { const int o = off(cg, "InteractableComponent"); if (o > 0) kCargoTick2 = o + 8; }
    MT_LOG("treasure ticks: MTCargo's second tick looked for at +0x%x", kCargoTick2);
    auto hits = find_sig("F6 41 3A 02 48 8D 59 30 0F B6 FA 74 ?? BA 30 00 00 00 E8 ?? ?? ?? ?? 84 C0 75 ?? 40 0F B6 D7 48 8B CB E8 ?? ?? ?? ??");
    if (hits.size() == 1) {
        uintptr_t call = hits[0] + 34;   // the second E8 (byte 34 of the pattern)
        int32_t rel = get<int32_t>(call + 1);
        tickEnable = (TickEnableFn)(call + 5 + rel);
    }
    MT_LOG("treasure ticks: %s", tickEnable ? "the items' second tick is switched too"
                                            : "SetTickFunctionEnable not found (the game's code moved) -- only the primary tick is switched");
}
// treasuretick4: bCanEverTick is the 0x02 bit of +0xA -- the engine's own test is "test byte [rcx+3Ah], 2" for the primary
// at +0x30. treasuretick3 tested 0x04 (bStartWithTickEnabled, clear on these: the probe read 0a), so it never called.
// TickState at +0xB: 0 disabled, 1 enabled, 2 cooling down. The first calls are logged with the state before and after.
static void cargoSecondTick(uintptr_t o, bool on) {
    if (!tickEnable) return;
    uintptr_t t2 = o + kCargoTick2;
    if (get<uintptr_t>(t2) != get<uintptr_t>(o + 0x30) || !(get<uint8_t>(t2 + 0xA) & 2)) {
        static int said;
        if (said < 3) { said++; MT_LOG("treasure ticks: %s's +0x%x is not a second tick (flags %02x) -- left alone", objName(classOf(o)).c_str(), kCargoTick2, get<uint8_t>(t2 + 0xA)); }
        return;
    }
    const uint8_t was = get<uint8_t>(t2 + 0xB);
    tickEnable((void*)t2, on);
    static int told;
    if (told < 6) { told++; MT_LOG("treasure ticks: %s second tick %s, state %u -> %u", objName(classOf(o)).c_str(), on ? "on" : "off", was, get<uint8_t>(t2 + 0xB)); }
}
// Items this plugin switched off: their second tick's state, looked at each pass. Something that turns it on again
// (the cargo's own code, a wake) gets it switched off again here, and is counted in the summary.
static int cargoTickRelit;
static void cargoSecondTickHold(uintptr_t o) {
    if (!tickEnable) return;
    uintptr_t t2 = o + kCargoTick2;
    if (get<uintptr_t>(t2) != get<uintptr_t>(o + 0x30) || !(get<uint8_t>(t2 + 0xA) & 2)) return;
    if (get<uint8_t>(t2 + 0xB) != 0) { tickEnable((void*)t2, false); cargoTickRelit++; }
}
struct TreasureCb {
    uintptr_t fSet; int oCarrier, oMover; uintptr_t cls;
    bool alive(int i, uintptr_t o) { return boats::alive(Ref{i, o}) && (!cls || api->is_a(classOf(o), cls)); }
    spawngrid::Pt locate(uintptr_t o) { Vec v = vec(o, fLoc); return {v.x, v.y}; }
    bool keep(uintptr_t o) {   // carried or loaded, or simulating by this plugin's hand: stays awake wherever it is
        if (get<uintptr_t>(o + oCarrier) || get<uintptr_t>(o + oMover)) return true;
        auto sim = treasureSim.find(o);
        return sim != treasureSim.end() && api->object(sim->second) == o;
    }
    bool setOff(uintptr_t o) {   // every BP_TR_ item ticks by design: no IsActorTickEnabled gate (a suspect in the first build)
        bool v = false; api->process_event(o, fSet, &v);
        cargoSecondTick(o, false);
        return true;
    }
    void setOn(uintptr_t o) { bool v = true; api->process_event(o, fSet, &v); cargoSecondTick(o, true); }
    bool over() { return tickPassOver(); }
};
static double tickRangeM() { return kSpawnerTickM < 0 ? 2 * kTreasureRange / 100 : kSpawnerTickM; }
static bool tickGridsBusy() {
    return tickRangeM() > 0 && !players.empty()
        && (spawnerGrid.busy(spawnersSeen.size(), spawnersGen) || treasureGrid.busy(treasureSeen.size(), treasureGen));
}
// One pass over both grids (spawners first: they are the cost), inside the pass deadline.
static void tickGrids(int budget) {
    static uintptr_t fSetTick = findFn("SetActorTickEnabled", "Actor"), fIsTick = findFn("IsActorTickEnabled", "Actor");
    static uintptr_t cCargo = api->find_object("Class", "MTCargo", "/Script/MotorTown");
    static int oCarrier = cCargo ? off(cCargo, "Net_CarrierComponent") : -1, oMover = cCargo ? off(cCargo, "Net_MovementOwnerPC") : -1;
    const double range = tickRangeM();
    static DWORD toldAt;
    if (!fSetTick || !fIsTick || range <= 0 || players.empty() || oCarrier < 0 || oMover < 0) {
        if (GetTickCount() - toldAt > 30000) {   // 28 Nov treasuretick2: the first build flipped nothing and said nothing
            toldAt = GetTickCount();
            MT_LOG("treasure ticks: not run (SetActorTickEnabled %d, range %.0f m, %zu player(s), MTCargo carrier +%x mover +%x)",
                   !!fSetTick, range, players.size(), oCarrier, oMover);
        }
        return;
    }
    LARGE_INTEGER q0; QueryPerformanceCounter(&q0);
    spawnerGrid.C = treasureGrid.C = kSpawnerCellM * 100;
    treasureGrid.movable = true;
    std::vector<spawngrid::Pt> ps; ps.reserve(players.size());
    for (const Vec& p : players) ps.push_back({p.x, p.y});
    SpawnerCb scb{fSetTick, fIsTick};
    if (cCargoSpawner) spawnerGrid.pass(spawnersSeen, spawnersGen, ps, range * 100, scb, budget);
    TreasureCb tcb{fSetTick, oCarrier, oMover, cCargo};
    if (!tickPassOver()) treasureGrid.pass(treasureSeen, treasureGen, ps, range * 100, tcb, budget);
    // items this plugin switched off: their second tick's state, a byte read each (a call only if it came back on)
    static size_t holdCur;
    for (int k = 0; k < 256 && !treasureSeen.empty(); k++) {
        if (holdCur >= treasureSeen.size()) holdCur = 0;
        const Ref& t = treasureSeen[holdCur++];
        auto e = treasureGrid.ents.find(t.o);
        if (e != treasureGrid.ents.end() && e->second.off && e->second.idx == t.idx && alive(t)) cargoSecondTickHold(t.o);
    }
    LARGE_INTEGER q1; QueryPerformanceCounter(&q1);
    const double ms = (q1.QuadPart - q0.QuadPart) * 1000.0 / hz.QuadPart;
    static double msMax, msSum; static int nPass, sOff, sOn, iOff, iOn;
    msMax = ms > msMax ? ms : msMax; msSum += ms; nPass++;
    sOff += spawnerGrid.offNow; sOn += spawnerGrid.onNow; iOff += treasureGrid.offNow; iOn += treasureGrid.onNow;
    static DWORD saidAt;
    if (GetTickCount() - saidAt > 10000) {
        saidAt = GetTickCount();
        const size_t sN = spawnerGrid.ents.size(), iN = treasureGrid.ents.size();
        if (sOff || sOn)
            MT_LOG("spawner ticks: %zu off, %zu on (of %zu cargo spawners; %d off and %d on just now, beyond/within %.0f m)",
                   spawnerGrid.nOff, sN - spawnerGrid.nOff, sN, sOff, sOn, range);
        if (iOff || iOn || cargoTickRelit)
            MT_LOG("treasure ticks: %zu off, %zu on (of %zu items; %d off and %d on just now, beyond/within %.0f m; %zu held or "
                   "simulating; second ticks found on again and switched off: %d)", treasureGrid.nOff, iN - treasureGrid.nOff, iN,
                   iOff, iOn, range, treasureGrid.watch.size(), cargoTickRelit);
        MT_LOG("tick grid: spawners %zu on / %zu off, items %zu on / %zu off, %zu cells active (%.0f m cells, %zu + %zu cells held), "
               "%d passes, pass %.3f ms mean / %.3f ms max%s", sN - spawnerGrid.nOff, spawnerGrid.nOff, iN - treasureGrid.nOff, treasureGrid.nOff,
               spawnerGrid.active.size(), kSpawnerCellM, spawnerGrid.cells.size(), treasureGrid.cells.size(), nPass, msSum / nPass, msMax,
               tickGridsBusy() ? ", still settling in" : "");
        cargoTickRelit = 0; msMax = msSum = 0; nPass = sOff = sOn = iOff = iOn = 0;
    }
}
static void settleTreasure(const Vec& at) {
    if (!fBounds || oBOrg < 0 || !fTeleport || !fRot || !lifeTraceReady() || !alive(ctxVeh)) return;
    if (tickRangeM() * 100 >= kTreasureRange && !treasureGrid.ents.empty() && treasureGrid.nOff == treasureSeen.size()) return;   // 26 Dec: every item asleep, none in range
    int moved = 0;
    g_physBudget = 5;    // perf3: called 4x a second now (was 20 at 0.5 Hz): the same 20 toggles a second
    const bool skipAsleep = tickRangeM() * 100 >= kTreasureRange;
    // perf3 (25 Dec 2026): the whole list (2,000+ items, 17 traces for each one in range) ran in ONE frame every 2 s: the
    // 10 Hz block's ~4 ms spikes. Now at most ~0.8 ms a call, resuming from where the last call stopped.
    static size_t cur;
    LARGE_INTEGER q0; QueryPerformanceCounter(&q0);
    const LONGLONG deadline = q0.QuadPart + hz.QuadPart * 8 / 10000;
    const size_t N = treasureSeen.size();
    for (size_t k = 0; k < N; k++) {
        if (k && (k & 7) == 0) { LARGE_INTEGER q; QueryPerformanceCounter(&q); if (q.QuadPart > deadline) break; }
        if (cur >= N) cur = 0;
        auto& t = treasureSeen[cur++];
        // review 26 Nov: stop when the budget is spent -- else an item was marked done below, its toggle refused, and it
        // stayed kinematic (unwinchable) for good, after 17 traces nobody needed.
        if (g_physBudget <= 0) break;
        if (!alive(t)) continue;
        if (skipAsleep) {   // 23 Dec: asleep in the grid = beyond the tick range, not simulating -- 2,000 location calls a lap saved
            auto e = treasureGrid.ents.find(t.o);
            if (e != treasureGrid.ents.end() && e->second.off && e->second.idx == t.idx) continue;
        }
        Vec loc = vec(t.o, fLoc);
        double dx = loc.x - at.x, dy = loc.y - at.y;
        auto sim = treasureSim.find(t.o);
        if (sim != treasureSim.end() && sim->second == t.idx && dx * dx + dy * dy > 4 * kTreasureRange * kTreasureRange
            && treasurePhysics(t.o, false)) {
            treasureSim.erase(sim);
            treasureDone.erase(t.o);   // settled and switched on again when the player is back
            MT_LOG("treasure %s #%d at %.0f %.0f: kinematic again (player %.0f m away)", objName(classOf(t.o)).c_str(), t.idx, loc.x, loc.y, sqrt(dx * dx + dy * dy) / 100);
            continue;
        }
        auto d = treasureDone.find(t.o);
        if (d != treasureDone.end() && d->second == t.idx) continue;
        if (dx * dx + dy * dy > kTreasureRange * kTreasureRange) continue;
        unsigned char b[0x60] = {0};
        b[0] = 1;  // bOnlyCollidingComponents
        api->process_event(t.o, fBounds, b);
        Vec org, ext; memcpy(&org, b + oBOrg, 24); memcpy(&ext, b + oBExt, 24);
        double bottom = org.z - ext.z;
        Vec s{org.x, org.y, bottom - 2};
        const double reach = 20000;
        if (!lifeHit(s, s + Vec{0, 0, -reach})) continue;          // no ground under it (yet)
        double lo = 0, hi = reach;                                  // the hit lies between lo and hi
        for (int i = 0; i < 16; i++) { double mid = (lo + hi) / 2; if (lifeHit(s, s + Vec{0, 0, -mid})) hi = mid; else lo = mid; }
        double drop = hi + 2 - 1.5;                                 // 1.5 cm into the ground: resting, not hovering
        if (drop >= 3) {                                            // a wreck's deck may still be streaming in: then only the sand is under it
            auto p0 = treasurePending.find(t.o);
            if (p0 == treasurePending.end() || p0->second.idx != t.idx || fabs(p0->second.drop - drop) > 5) {
                treasurePending[t.o] = {t.idx, drop, now_s};
                continue;
            }
            if (now_s - p0->second.at < 8) continue;
            treasurePending.erase(p0);
        }
        treasureDone[t.o] = t.idx;
        if (drop >= 3) {
            Vec to = loc + Vec{0, 0, -drop};
            unsigned char p[0x40] = {0};
            Vec rot = vec(t.o, fRot);
            memcpy(p, &to, 24); memcpy(p + 24, &rot, 24);
            (nanguard::okD("teleport", (const double*)p, 6) ? api->process_event(t.o, fTeleport, p) : 0);
            moved++;
            MT_LOG("treasure %s #%d at %.0f %.0f: %.0f cm down onto the ground (z %.0f -> %.0f)", objName(classOf(t.o)).c_str(), t.idx, loc.x, loc.y, drop, loc.z, to.z);
        }
        if (treasurePhysics(t.o, true)) {   // on its ground now: a winch can lift it
            treasureSim[t.o] = t.idx;
            MT_LOG("treasure %s #%d: physics on (winchable)", objName(classOf(t.o)).c_str(), t.idx);
        }
    }
    (void)moved;
}
static const double kFishTop = 120;   // cm under the still water: the troughs stay above the fish
// r7 (the user: turtles at the surface): the ocean's own deepest trough (sum of its wave amplitudes), set on the game
// thread once the wave list loads; sea life settles under it as well as under the zones' troughs.
static volatile double oceanTrough = 0;
// 24 Dec 2026: how deep the DRAWN sea can dip under the flat level at a point (cm). With SeaLiftOn the drawn sea is
// lifted by zoneTrough, so its troughs reach the flat level and only the game's own Gerstner set dips under it; the old
// sum pushed every shoal a whole swell (up to ~7 m offshore) deeper than the lowest water, squeezing the depth bands.
static double lifeDip(double x, double y) { return (sea::liftPhysics ? 0.0 : sea::zoneTrough(x, y)) + oceanTrough; }
static const double kNoBed = 70000;   // cm: no floor found this far down
static const wchar_t* kFishMesh = L"/Game/Env/Meshes/FishingVil/SM_Fish_01.SM_Fish_01";
// ---- the species: what lives in the water (26 Nov 2026) ----
// The list is a JSON the mod ships next to the ini: every model in the packs, its own length, and the sizes it is
// drawn at. Without it the sea life is the game's own fish, as it was.
static std::wstring toWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}
static std::wstring assetPath(const std::string& p) {   // "/Game/.../Name" -> L"/Game/.../Name.Name"
    std::wstring w = toWide(p);
    size_t at = w.find_last_of(L'/');
    std::wstring name = at == std::wstring::npos ? w : w.substr(at + 1);
    return w + L"." + name;
}
static void readSpecies() {
    std::wstring path = gameDir() + L"plugins\\sealife_species.json";
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    std::string all;
    if (f != INVALID_HANDLE_VALUE) {
        char buf[4096]; DWORD got = 0;
        while (ReadFile(f, buf, sizeof buf, &got, nullptr) && got) all.append(buf, got);
        CloseHandle(f);
    }
    std::vector<sealife::Species> out;
    size_t p = all.find('[');
    while (p != std::string::npos) {
        p = all.find('{', p);
        if (p == std::string::npos) break;
        size_t e = all.find('}', p);
        if (e == std::string::npos) break;
        std::string b = all.substr(p, e - p + 1);
        p = e + 1;
        auto key = [&](const char* k) -> size_t {
            size_t at = b.find(std::string("\"") + k + "\"");
            return at == std::string::npos ? std::string::npos : b.find(':', at);
        };
        auto text = [&](const char* k, std::string& v) {
            size_t at = key(k);
            if (at == std::string::npos) return false;
            size_t q1 = b.find('"', at), q2 = b.find('"', q1 + 1);
            if (q1 == std::string::npos || q2 == std::string::npos) return false;
            v = b.substr(q1 + 1, q2 - q1 - 1);
            return true;
        };
        auto num = [&](const char* k, double& v) {
            size_t at = key(k);
            if (at == std::string::npos) return false;
            v = atof(b.c_str() + at + 1);
            return true;
        };
        auto flag = [&](const char* k, bool& v) {
            size_t at = key(k);
            if (at == std::string::npos) return false;
            size_t q = at + 1;
            while (q < b.size() && (b[q] == ' ' || b[q] == '\t')) q++;
            v = b.compare(q, 4, "true") == 0;
            return true;
        };
        sealife::Species sp;
        std::string kind;
        if (!text("name", sp.name) || !text("mesh", sp.mesh)) continue;
        text("anim", sp.anim);
        num("len", sp.len); num("h", sp.height); num("lo", sp.lo); num("hi", sp.hi); num("weight", sp.weight);
        num("depthLo", sp.depthLo); num("depthHi", sp.depthHi); num("cruise", sp.cruise); num("surfaceTime", sp.surfaceTime); num("trim", sp.trim);
        double ax = 0; num("axis", ax); sp.axis = (int)ax;
        flag("upright", sp.upright); flag("surface", sp.surface); flag("flip", sp.flip);
        if (text("kind", kind)) sp.kind = kind == "small" ? 1 : kind == "shark" ? 2 : kind == "big" ? 3 : 0;
        if (sp.len < 1) sp.len = 74.4;
        if (sp.hi < sp.lo) sp.hi = sp.lo;
        out.push_back(sp);
    }
    if (out.empty()) {   // no list: the game's own fish, as it was
        sealife::Species v;
        v.name = "Vanilla"; v.mesh = "/Game/Env/Meshes/FishingVil/SM_Fish_01"; v.len = 74.4; v.height = 20;
        v.lo = 14; v.hi = 100; v.kind = 0; v.weight = 1;
        out.push_back(v);
        sealife::Species sm = v; sm.name = "VanillaSmall"; sm.kind = 1; out.push_back(sm);
        sealife::Species sh = v; sh.name = "VanillaShark"; sh.kind = 2; sh.lo = 250; sh.hi = 600; sh.surface = true;
        sh.mesh = "/Game/DC/BoaterTown/SeaLife/SK_DC_SharkWhite"; sh.anim = "/Game/DC/BoaterTown/SeaLife/SK_DC_SharkWhite_Anim";
        sh.len = 103.8; out.push_back(sh);
        MT_LOG("sea life: no species list: the game's own fish only");
    } else {
        MT_LOG("sea life: %d species", (int)out.size());
    }
    sealife::species() = out;
}

static void setCompScale(uintptr_t c, double x, double y, double z) {
    static uintptr_t fScale = findFn("SetRelativeScale3D", "SceneComponent");
    if (!fScale) return;
    double sc[3] = {x, y, z};
    alignas(16) unsigned char r[0x20] = {0};
    memcpy(r + off(fScale, "NewScale3D"), sc, 24);
    api->process_event(c, fScale, r);
}
struct FishXf { alignas(16) double q[4], t[4], s[4]; };   // FTransform
static_assert(sizeof(FishXf) == 0x60, "FTransform");
// What the plugin made, with its class: a Ref alone would take another object that got the address and slot after a GC
struct LifeRef {
    Ref r{};
    uintptr_t cls = 0;
    bool ok() const { return alive(r) && classOf(r.o) == cls; }
};
static LifeRef lifeRef(uintptr_t o) { LifeRef l; l.r = refOf(o); l.cls = classOf(o); return l; }
struct LiveShoal {
    sealife::Shoal s;
    LifeRef actor, ism;      // a school's instanced mesh and the actor that carries it; a shark has only its actor
    Vec anchor{};            // the instances are relative to this
    uint64_t id = 0;
    double sight = 0;        // nothing of it is drawn beyond this
    double movedAt = 0, bornAt = -1e9, goneAt = 0, scaleWas = -1, bed = 0;
    double dip = 0;          // r14: the trough it was placed under (cm under the still sea)
    bool dirty = true;       // moved next frame, whatever its turn
};
static std::vector<LiveShoal> shoals;
struct FishSlot { LifeRef a; uint64_t id = 0; int fish = 0; };   // an animated fish, and the one it stands in for
static std::vector<FishSlot> fishPool;
struct SpotWater { double bed = 0, at = 0; bool known = false, open = false, noBed = false; };
static std::unordered_map<uint64_t, SpotWater> spotWater;
static std::vector<sealife::Threat> lifeThreatList;
static std::vector<Ref> lifeHulls;
static std::vector<Ref> lifeMovers;         // what the spots' traces go through: boats and players move
static std::vector<uintptr_t> lifeIgnore;   // the ones of them alive this frame: the engine reads each actor it is given
static Ref lifeWorld;        // the game state: it changes with the world
static double lifeT = -1;    // the server's world time, smoothed: what the sea life runs on
static double moveCost, moveWorst;
static int moveFrames, movedFish, lifeHeld;
static bool lifeActive;

static sealife::V sv(const Vec& v) { return {v.x, v.y, v.z}; }
static Vec ev(const sealife::V& v) { return {v.x, v.y, v.z}; }

static struct LifeFns {
    uintptr_t actorCls, ismCls, smcCls, add, finish, mobility, collision, shadow, setMesh, addInst, batch, cullDist, moveTo, scale, hidden, noTick, noBudget, budgetCDO, compLoc,
        gameState, serverTime, camRot, fov, noDecals, noDFLight, noDynGI;
    int aClass, aDefer, aXf, aRet, fComp, fXf, iList, bList, mRot, mTeleport, gsRet, playerArray, pawnOf;
    bool ok;
} lf;
static bool lifeReady() {
    static bool asked;
    if (asked) return lf.ok;
    asked = true;
    lf.actorCls = api->find_object("Class", "Actor", "/Script/Engine");
    lf.ismCls = api->find_object("Class", "InstancedStaticMeshComponent", "/Script/Engine");
    lf.smcCls = api->find_object("Class", "StaticMeshComponent", "/Script/Engine");
    lf.add = findFn("AddComponentByClass", "Actor"); lf.finish = findFn("FinishAddComponent", "Actor");
    lf.mobility = findFn("SetMobility", "SceneComponent"); lf.compLoc = findFn("K2_GetComponentLocation", "SceneComponent");
    lf.collision = findFn("SetCollisionEnabled", "PrimitiveComponent"); lf.shadow = findFn("SetCastShadow", "PrimitiveComponent");
    lf.setMesh = findFn("SetStaticMesh", "StaticMeshComponent");
    lf.addInst = findFn("AddInstances", "InstancedStaticMeshComponent");
    lf.batch = findFn("BatchUpdateInstancesTransforms", "InstancedStaticMeshComponent");
    lf.cullDist = findFn("SetCullDistances", "InstancedStaticMeshComponent");
    lf.moveTo = findFn("K2_SetActorLocationAndRotation", "Actor"); lf.scale = findFn("SetActorScale3D", "Actor");
    lf.hidden = findFn("SetActorHiddenInGame", "Actor"); lf.noTick = findFn("SetActorTickEnabled", "Actor");
    lf.noBudget = findFn("UnregisterPlayerDistanceBasedActorTickable", "MTBudgetSystem");
    lf.budgetCDO = api->find_object("MTBudgetSystem", "Default__MTBudgetSystem", "/Script/MotorTown");
    lf.gameState = findFn("GetGameState", "GameplayStatics"); lf.serverTime = findFn("GetServerWorldTimeSeconds", "GameStateBase");
    lf.camRot = findFn("GetCameraRotation", "PlayerCameraManager"); lf.fov = findFn("GetFOVAngle", "PlayerCameraManager");
    // what a fish adds to the frame besides being drawn; nice to have, so not required
    lf.noDecals = findFn("SetReceivesDecals", "PrimitiveComponent");
    lf.noDFLight = findFn("SetAffectDistanceFieldLighting", "PrimitiveComponent");
    lf.noDynGI = findFn("SetAffectDynamicIndirectLighting", "PrimitiveComponent");
    for (uintptr_t f : {lf.actorCls, lf.ismCls, lf.add, lf.finish, lf.mobility, lf.compLoc, lf.collision, lf.shadow, lf.setMesh, lf.addInst,
                        lf.batch, lf.cullDist, lf.moveTo, lf.scale, lf.hidden, lf.noTick, lf.gameState, lf.serverTime, lf.camRot, lf.fov})
        if (!f) { MT_LOG("sea life: engine functions not found -- no schools"); return false; }
    lf.aClass = off(lf.add, "Class"); lf.aDefer = off(lf.add, "bDeferredFinish");
    lf.aXf = off(lf.add, "RelativeTransform"); lf.aRet = off(lf.add, "ReturnValue");
    lf.fComp = off(lf.finish, "Component"); lf.fXf = off(lf.finish, "RelativeTransform");
    lf.iList = off(lf.addInst, "InstanceTransforms"); lf.bList = off(lf.batch, "NewInstancesTransforms");
    lf.mRot = off(lf.moveTo, "NewRotation"); lf.mTeleport = off(lf.moveTo, "bTeleport");
    lf.gsRet = off(lf.gameState, "ReturnValue");
    for (int o : {lf.aClass, lf.aDefer, lf.aXf, lf.aRet, lf.fComp, lf.fXf, lf.iList, lf.bList, lf.mRot, lf.mTeleport, lf.gsRet})
        if (o < 0) { MT_LOG("sea life: engine parameters not found -- no schools"); return false; }
    uintptr_t cGS = api->find_object("Class", "GameStateBase", "/Script/Engine"), cPS = api->find_object("Class", "PlayerState", "/Script/Engine");
    lf.playerArray = cGS ? off(cGS, "PlayerArray") : -1;
    lf.pawnOf = cPS ? off(cPS, "PawnPrivate") : -1;
    if (lf.playerArray < 0 || lf.pawnOf < 0) MT_LOG("sea life: the player list is not there: fish only flee the local diver");
    if (!lf.noBudget || !lf.budgetCDO) MT_LOG("sea life: the fish budget is not there: their own steering is only frozen");
    return lf.ok = true;
}
static void setFlag(uintptr_t o, uintptr_t fn, bool on) {
    if (!fn) return;
    unsigned char p[0x10] = {(unsigned char)(on ? 1 : 0)};
    api->process_event(o, fn, p);
}
static void setScale(uintptr_t actor, double x, double y, double z) {
    double p[4] = {x, y, z, 0};
    if (!nanguard::okD("sea life scale", p, 3)) return;
    api->process_event(actor, lf.scale, p);
}
// the game's fish as a puppet: its own blueprint steers in 2D, toward targets of its own, and only within 20 m of a player
static uintptr_t spawnPuppet(const Vec& at) {
    if (!fishClass()) return 0;
    uintptr_t a = spawnActorAt(fishCls, at.x, at.y, at.z);
    if (!a) return 0;
    if (lf.noBudget && lf.budgetCDO) {   // else the budget switches its tick back on
        struct { uintptr_t ctx, actor; } p = {a, a};
        api->process_event(lf.budgetCDO, lf.noBudget, &p);
    }
    const double still = 0, noTurn = 1e-9;   // and if it ticks anyway it neither moves nor turns
    int oSpeed = off(fishCls, "Speed"), oTurn = off(fishCls, "TurnSpeed");
    if (oSpeed >= 0) wr(a + oSpeed, &still, 8);
    if (oTurn >= 0) wr(a + oTurn, &noTurn, 8);
    setFlag(a, lf.noTick, false);
    noCollision(a);
    return a;
}
// a teleport: sea life has no collision (26 Nov 2026, a whale shoved the ferry), so nothing is swept or pushed
static void moveActor(uintptr_t a, const sealife::V& at, double yaw, double pitch, double roll = 0) {
    alignas(16) unsigned char p[0x200] = {0};
    const double rot[3] = {pitch * 180 / sealife::PI, yaw * 180 / sealife::PI, roll * 180 / sealife::PI};
    if (!nanguard::okD("sea life location", &at.x, 3) || !nanguard::okD("sea life rotation", rot, 3)) return;
    memcpy(p, &at, 24); memcpy(p + lf.mRot, rot, 24); p[lf.mTeleport] = 1;
    api->process_event(a, lf.moveTo, p);
}
static LiveShoal* shoalById(uint64_t id) {
    for (auto& h : shoals) if (h.id == id) return &h;
    return nullptr;
}
static void releaseSlot(FishSlot& k) {
    if (!k.id) return;
    if (LiveShoal* h = shoalById(k.id))
        if (k.fish < (int)h->s.fish.size()) { h->s.fish[k.fish].actor = -1; h->dirty = true; }
    k.id = 0;
    if (k.a.ok()) setFlag(k.a.r.o, lf.hidden, true);
}
static void dropShoal(size_t i) {
    for (auto& k : fishPool) if (k.id == shoals[i].id) releaseSlot(k);
    if (shoals[i].actor.ok()) destroyActor(shoals[i].actor.r);
    shoals.erase(shoals.begin() + i);
}
// another world: what was made went with the old one, so nothing is called on it
static void forgetLife() {
    shoals.clear(); fishPool.clear(); spotWater.clear();
    lifeHulls.clear(); lifeThreatList.clear(); lifeMovers.clear(); lifeIgnore.clear();
    lifeT = -1;
}

// ---- the camera ----
struct LifeEye { sealife::V at, fwd{1, 0, 0}; double half = 1.0; };
static LifeEye eyeNow(const Vec& at) {
    LifeEye e;
    e.at = sv(at);
    if (!alive(camMgr)) return e;
    double r[3] = {0, 0, 0};
    api->process_event(camMgr.o, lf.camRot, r);
    const double p = r[0] * sealife::PI / 180, y = r[1] * sealife::PI / 180;
    e.fwd = {cos(p) * cos(y), cos(p) * sin(y), sin(p)};
    float fov = 0;
    api->process_event(camMgr.o, lf.fov, &fov);
    if (fov > 20 && fov < 170) e.half = atan(tan(fov * sealife::PI / 360) * 1.3);   // out to the screen's corners
    return e;
}
static double shoalDist(const LiveShoal& h, const LifeEye& e) {   // to its nearest fish, about
    return (std::max)(0.0, sealife::len(h.s.c - e.at) - h.s.reach() - 100);
}
static bool inView(const LiveShoal& h, const LifeEye& e) {
    const sealife::V d = h.s.c - e.at;
    const double dist = sealife::len(d), r = h.s.reach() + 300;
    if (dist <= r) return true;
    return acos(sealife::clamp(sealife::dot(d, e.fwd) / dist, -1, 1)) < e.half + asin(r / dist) + 0.15;
}
static bool seen(const LiveShoal& h, const LifeEye& e) { return shoalDist(h, e) < h.sight && inView(h, e); }
// how much of a fish is drawn: grown from nothing over the last 30% of its sight, and over 5 s where that is not enough
static double grown(const LiveShoal& h) {
    const double g = sealife::clamp((now_s - h.bornAt) / 5, 0, 1);
    return h.goneAt ? g * sealife::clamp(1 - (now_s - h.goneAt) / 5, 0, 1) : g;
}
static double drawn(const LiveShoal& h, const sealife::V& p, const LifeEye& e, double g) {
    return g * sealife::smooth((h.sight - sealife::len(p - e.at)) / (0.3 * h.sight));
}
// The turn a fish needs so that its length lies along the way it swims
static double yawOf(const LiveShoal& h) {
    const sealife::Species* S = h.s.spc();
    if (!S || !S->upright) return 0;
    if (S->axis == 1) return S->flip ? sealife::PI / 2 : -sealife::PI / 2;
    if (S->axis == 2) return sealife::PI / 2;
    return 0;
}
// A big one's pose, the mesh's own turn first as in instanceXf: a body lying along Y (off +-90 deg) pitches by rolling
// about its own length -- folded into the yaw, its pitch had become a roll
static void moveBig(const LiveShoal& h, uintptr_t a, const sealife::Fish& f, double pitch) {
    const sealife::Species* S = h.s.spc();
    const double off = yawOf(h), p = pitch + (S ? S->trim * sealife::PI / 180 : 0);
    if (!off) moveActor(a, f.p, f.hy, p);
    else moveActor(a, f.p, f.hy + off, 0, off < 0 ? -p : p);
}
static FishXf instanceXf(const LiveShoal& h, const sealife::Fish& f, const LifeEye& e, double g, double beat) {
    FishXf x{};
    double y, p;
    h.s.pointing(f, lifeT, beat, y, p);
    const sealife::Species* S = h.s.spc();
    const bool up = S && S->upright;                            // the pack's fish stand up; the game's own lies on its flank
    sealife::quat(y, p + (S ? S->trim * sealife::PI / 180 : 0), !up, x.q);
    // the mesh's own turn (its length along Y) goes in FIRST, so the swim pitch tips its nose and not its flank (27 Nov
    // 2026: with the turn folded into the yaw, every Y-axis fish rolled when it should pitch)
    if (const double off = yawOf(h)) {
        const double c = cos(off / 2), s = sin(off / 2), q0 = x.q[0], q1 = x.q[1], q2 = x.q[2], q3 = x.q[3];
        x.q[0] = c * q0 + s * q1; x.q[1] = c * q1 - s * q0; x.q[2] = c * q2 + s * q3; x.q[3] = c * q3 - s * q2;
    }
    x.t[0] = f.p.x - h.anchor.x; x.t[1] = f.p.y - h.anchor.y; x.t[2] = f.p.z - h.anchor.z;
    const double k = f.actor >= 0 ? 0 : drawn(h, f.p, e, g);      // 0: its animated stand-in is drawn instead
    const double s = (std::max)(0.0001, f.scale * k);
    x.s[0] = x.s[2] = s; x.s[1] = up ? s : s * h.s.type().tall;   // the mesh lies on its flank: Y is its height
    return x;
}
static std::vector<FishXf> fishXf;
struct XfArray { FishXf* d; int n, m; };
static bool makeSchool(LiveShoal& h, const LifeEye& e) {
    static bool said;
    uintptr_t host = spawnActorAt(lf.actorCls, h.s.home.x, h.s.home.y, h.s.home.z);
    if (!host) return false;
    h.actor = lifeRef(host);
    FishXf rel{};
    rel.q[3] = 1; rel.t[0] = h.s.home.x; rel.t[1] = h.s.home.y; rel.t[2] = h.s.home.z; rel.s[0] = rel.s[1] = rel.s[2] = 1;
    alignas(16) unsigned char p[0x100] = {0};
    memcpy(p + lf.aClass, &lf.ismCls, 8); memcpy(p + lf.aXf, &rel, sizeof rel); p[lf.aDefer] = 1;
    api->process_event(host, lf.add, p);
    uintptr_t c = 0;
    memcpy(&c, p + lf.aRet, 8);
    if (!c) { destroyActor(h.actor.r); return false; }
    // looked up for each school, never cached here (see fishClass()), but rooted (27 Nov 2026 round 5): un-rooted, a species
    // whose last school left was collected and the next school of it loaded from disk on the game thread -- a 10-30 ms
    // hitch each time small groups came and went
    const sealife::Species* S = h.s.spc();
    uintptr_t mesh = rooted(loadAsset(S ? assetPath(S->mesh) : kFishMesh));
    if (!mesh) {
        if (!said) MT_LOG("sea life: the fish mesh is not there -- no schools");
        said = true;
        destroyActor(h.actor.r);
        return false;
    }
    unsigned char movable[0x10] = {2}, none[0x10] = {0}, m[0x20] = {0};
    api->process_event(c, lf.mobility, movable);
    api->process_event(c, lf.collision, none);   // before it registers: no bodies, no navigation, nothing to push or trap
    api->process_event(c, lf.shadow, none);
    setFlag(c, lf.noDecals, false); setFlag(c, lf.noDFLight, false); setFlag(c, lf.noDynGI, false);
    memcpy(m, &mesh, 8);
    api->process_event(c, lf.setMesh, m);
    neverCull(c);
    alignas(16) unsigned char f[0x100] = {0};
    memcpy(f + lf.fComp, &c, 8); memcpy(f + lf.fXf, &rel, sizeof rel);   // a bare actor: this becomes its root, at the school
    api->process_event(host, lf.finish, f);
    h.ism = lifeRef(c);
    h.anchor = vec(c, lf.compLoc);
    struct { int start, end; } cd = {(int)h.sight, (int)h.sight + 200};
    api->process_event(c, lf.cullDist, &cd);
    fishXf.clear();
    const double g = grown(h);
    for (auto& fish : h.s.fish) fishXf.push_back(instanceXf(h, fish, e, g, 0));
    XfArray list{fishXf.data(), (int)fishXf.size(), (int)fishXf.size()};
    alignas(16) unsigned char a[0x40] = {0};   // local space, no indices back, no navigation update
    memcpy(a + lf.iList, &list, sizeof list);
    api->process_event(c, lf.addInst, a);
    return true;
}
static bool makeSharkShoal(LiveShoal& h, const LifeEye& e) {
    uintptr_t fish = spawnPuppet(ev(h.s.c));
    if (!fish) return false;
    h.actor = lifeRef(fish);
    const sealife::Species* S = h.s.spc();
    const sealife::Fish& f = h.s.fish[0];
    const double sc = S && S->len > 1 ? f.len / S->len : 1;        // the mesh at the size it is drawn at
    makeShark(fish, S, sc);                                       // the same one for everyone
    h.scaleWas = (std::max)(0.0001, drawn(h, f.p, e, grown(h)));
    setScale(fish, h.scaleWas, h.scaleWas, h.scaleWas);
    moveActor(fish, f.p, f.hy, f.hp);
    return true;
}
// A creature with a body of its own: the whale, the big shark. No collision at all (26 Nov 2026: as a BlockAll wall moved
// by sweeps a whale shoved the user's ferry far forward mid-loading): boats and divers pass through it, and it keeps
// out of their way itself (the threats in sea_life_v2's swim).
static bool makeBig(LiveShoal& h, const LifeEye& e) {
    const sealife::Species* S = h.s.spc();
    if (!S) return false;
    uintptr_t host = spawnActorAt(lf.actorCls, h.s.home.x, h.s.home.y, h.s.home.z);
    if (!host) return false;
    h.actor = lifeRef(host);
    FishXf rel{};
    rel.q[3] = 1; rel.t[0] = h.s.home.x; rel.t[1] = h.s.home.y; rel.t[2] = h.s.home.z; rel.s[0] = rel.s[1] = rel.s[2] = 1;
    alignas(16) unsigned char p[0x100] = {0};
    memcpy(p + lf.aClass, &lf.smcCls, 8); memcpy(p + lf.aXf, &rel, sizeof rel); p[lf.aDefer] = 1;
    api->process_event(host, lf.add, p);
    uintptr_t c = 0; memcpy(&c, p + lf.aRet, 8);
    if (!c) { destroyActor(h.actor.r); return false; }
    uintptr_t mesh = rooted(loadAsset(assetPath(S->mesh)));   // rooted: see makeSchool
    if (!mesh) {
        MT_LOG("sea life: the big one's mesh is not there (%s)", S->mesh.c_str());
        destroyActor(h.actor.r);
        return false;
    }
    unsigned char movable[0x10] = {2}, m[0x20] = {0};
    api->process_event(c, lf.mobility, movable);
    memcpy(m, &mesh, 8);
    api->process_event(c, lf.setMesh, m);
    const sealife::Fish& f = h.s.fish[0];
    const double sc = S->len > 1 ? f.len / S->len : 1;
    setCompScale(c, sc, sc, sc);                   // the mesh at the size it is drawn at
    alignas(16) unsigned char fx[0x100] = {0};
    memcpy(fx + lf.fComp, &c, 8); memcpy(fx + lf.fXf, &rel, sizeof rel);
    api->process_event(host, lf.finish, fx);
    noCollision(host);                             // never a wall: nothing it touches is pushed
    h.ism = lifeRef(c);
    h.scaleWas = (std::max)(0.0001, drawn(h, f.p, e, grown(h)));
    setScale(host, h.scaleWas, h.scaleWas, h.scaleWas);
    moveBig(h, host, f, f.hp);
    return true;
}

// ---- the water at a spot ----
// Where the water ends under a spot: halving a hit-only trace (30 cm steps at 300 m)
static bool floorUnder(const Vec& from, double reach, double& z) {
    if (!lifeHit(from, from + Vec{0, 0, -reach}, &lifeIgnore)) return false;
    double lo = 0, hi = reach;
    while (hi - lo > 40) { double mid = (lo + hi) / 2; if (lifeHit(from, from + Vec{0, 0, -mid}, &lifeIgnore)) hi = mid; else lo = mid; }
    z = from.z - hi;
    return true;
}
// Traced the same on every machine: only the world, from the spot alone
static void surveySpot(const sealife::Shoal& shape, SpotWater& w) {
    const bool hadNoBed = w.known && w.noBed;
    const double was = w.bed;
    const bool wasKnown = w.known && !w.noBed;
    w.known = true; w.at = now_s; w.open = false; w.noBed = false;
    const double r = shape.wander(), under = sea::base - 30, x0 = shape.spot.x, y0 = shape.spot.y;
    const double ox[5] = {0, r, 0, -r, 0}, oy[5] = {0, 0, r, 0, -r};
    for (int i = 0; i < 5; i++) if (landOver(x0 + ox[i], y0 + oy[i], &lifeIgnore)) return;
    // the bed: the highest under the five
    double bed = -1e18;
    bool same = wasKnown;
    if (same) {                                                   // unchanged? two heights of it are cheaper than halving again
        bool onIt = false;
        for (int i = 0; i < 5 && same; i++) {
            const Vec from{x0 + ox[i], y0 + oy[i], under};
            if (was + 60 < under && lifeHit(from, Vec{from.x, from.y, was + 60}, &lifeIgnore)) same = false;
            else if (!onIt) onIt = lifeHit(from, Vec{from.x, from.y, was - 60}, &lifeIgnore);
        }
        same = same && onIt;
        if (same) bed = was;
    }
    if (!same)
        for (int i = 0; i < 5; i++) {
            const Vec from{x0 + ox[i], y0 + oy[i], under};
            double z;
            if (bed > -1e17 && !lifeHit(from, Vec{from.x, from.y, bed}, &lifeIgnore)) continue;   // no higher than what we have
            if (floorUnder(from, kNoBed, z) && z > bed) bed = z;
        }
    if (bed < -1e17) {                                            // none: deep water, or a world that is still streaming in
        w.noBed = true;
        w.bed = under - kNoBed;
        if (!hadNoBed) return;                                    // so only when it says so twice
        bed = w.bed;
    }
    w.bed = bed;
    if (const sealife::Species* S = shape.spc(); shape.big() && S && S->hi > 800) {   // a whale: deep, open water only
        if (sea::base - bed < kBigDeep) return;
        if (S->name == "Leviathan") {                             // 9 Dec 2026: 30 m of water, and only ever one about
            if (sea::base - bed < kBigDeep + 500) return;
            for (auto& h : shoals) if (const sealife::Species* o = h.s.spc(); o && o->name == "Leviathan" && h.s.spot.id != shape.spot.id) return;
        }
        for (int i = 0; i < 16; i++) {                            // two rings: halfway and at the margin
            const double a = i * sealife::PI / 4, d = i < 8 ? kBigMargin / 2 : kBigMargin;
            if (landOver(x0 + d * cos(a), y0 + d * sin(a), &lifeIgnore)) return;
        }
        for (auto& p : points()) if (dist2(p.at, Vec{x0, y0, 0}) < kBigMargin * kBigMargin) return;
    }
    sealife::Shoal s = shape;
    const double dip = lifeDip(shape.spot.x, shape.spot.y);   // round 2: under the wave zone's troughs too; r7: and the ocean's
    if (!s.settle(sea::base - dip, sea::base - dip - (shape.shark() ? 300 : kFishTop), bed, shape.shark() ? kSharkDeep : lifeClearAt(shape.spot.x, shape.spot.y))) return;
    const Vec mid = ev(s.home);
    for (int i = 1; i < 5; i++) {                                 // the walls: across its path and round it
        const int j = i % 4 + 1;
        const Vec a = mid + Vec{ox[i], oy[i], 0}, b = mid + Vec{ox[j], oy[j], 0};
        if (lifeHit(mid, a, &lifeIgnore) || lifeHit(a, b, &lifeIgnore)) return;
    }
    w.open = true;
}

// Who the fish get out of the way of, ten times a second: every player in the water, and the boats and submarines about
static void lifeThreats(uintptr_t pawn, const Vec& me) {
    lifeThreatList.clear();
    auto diver = [&](const Vec& p) { lifeThreatList.push_back({sv(p), {75, 75, 120}, true}); };
    if (pawn && !api->is_a(classOf(pawn), cVeh)) diver(me);
    if (alive(lifeWorld) && lf.playerArray >= 0 && lf.pawnOf >= 0) {
        uintptr_t list = get<uintptr_t>(lifeWorld.o + lf.playerArray);
        int n = get<int>(lifeWorld.o + lf.playerArray + 8);
        for (int i = 0; list && i < n && i < 128; i++) {
            uintptr_t ps = get<uintptr_t>(list + 8ull * i);
            uintptr_t other = ps ? get<uintptr_t>(ps + lf.pawnOf) : 0;
            if (!other || other == pawn || !alive(refOf(other)) || api->is_a(classOf(other), cVeh)) continue;
            Vec p = vec(other, fLoc), d = p + me * -1;
            if (dot(d, d) < kLifeView * kLifeView * 4) diver(p);
        }
    }
    for (auto& h : lifeHulls) {
        if (!alive(h)) continue;
        unsigned char b[0x60] = {0};
        b[0] = 1;                            // bOnlyCollidingComponents
        api->process_event(h.o, fBounds, b);
        Vec org, ext; memcpy(&org, b + oBOrg, 24); memcpy(&ext, b + oBExt, 24);
        lifeThreatList.push_back({sv(org), {ext.x * 1.1 + 50, ext.y * 1.1 + 50, ext.z * 1.1 + 50}, false});
    }
}
static int liveFish() {
    int n = 0;
    for (auto& h : shoals) if (!h.s.shark()) n += (int)h.s.fish.size();
    return n;
}
// r8: the lake's own schools: fixed, still, near its middle (the same on every machine), offered like the sea's spots
static std::vector<sealife::Spot> probeLifeSpots;   // the swallow probe's SPOT: a shoal put beside the player, offered like any other
template <class F> static void lakeSpots(const sealife::V& at, F&& consider) {
    if (!lakeArea.on) return;
    const double dx = at.x - lakeArea.cx, dy = at.y - lakeArea.cy, far_ = kLifeView + 2000 + (std::max)(lakeArea.hx, lakeArea.hy);
    if (dx * dx + dy * dy > far_ * far_) return;
    for (int i = 0; i < kLakeSchools && i < 32; i++) {
        sealife::Spot s;
        const uint64_t id = sealife::mix(0x1A4E5C0ULL, (uint64_t)i);
        sealife::Rng r(id);
        const double a = r.in(0, 2 * sealife::PI), k = 0.4 * sqrt(r.u()), u = k * lakeArea.hx * cos(a), v = k * lakeArea.hy * sin(a);
        s.id = id; s.kind = r.u() < 0.6 ? sealife::BAIT : sealife::CLOUD; s.n = kLakeFish;
        s.under0 = 150; s.under1 = 900;
        s.sp = sealife::pickSpecies(sealife::speciesKind(s.kind), id, s.under0, s.under1, 0);
        if (s.sp < 0) continue;
        s.x = s.bx = lakeArea.cx + lakeArea.c * u - lakeArea.s * v;
        s.y = s.by = lakeArea.cy + lakeArea.s * u + lakeArea.c * v;
        s.frac = r.u();
        consider(s);
    }
}
// Four times a second, and at once after a jump: which shoals should be here, and making or retiring them unseen
static void lifeScan(const LifeEye& e, bool fresh) {
    struct Want { sealife::Spot spot; double d; };
    static std::vector<Want> wanted;
    wanted.clear();
    // 21 Nov 2026: a diver counts as at sea; 600 m is as deep as the cells go
    const bool atSea = e.at.z < sea::base + 3000 && e.at.z > sea::base - 62000;
    auto consider = [&](const sealife::Spot& s) {
            const double dx = s.x - e.at.x, dy = s.y - e.at.y, under = sea::base - e.at.z;
            const double dz = under < s.under0 ? s.under0 - under : under > s.under1 ? under - s.under1 : 0;
            const double d = sqrt(dx * dx + dy * dy + dz * dz);
            // only as far out as fish that size can be seen, and some way on: they are made before they can be
            const double far_ = (std::min)(kLifeView, sealife::sightFor(s.kind, sealife::KINDS[s.kind].lenHi, kLifeView) + 2000);
            if (d < far_ || (d < far_ + 1500 && shoalById(s.id))) wanted.push_back({s, d});   // what is here stays a little longer
        };
    if (atSea && lifeTraceReady()) { sealife::eachSpot(e.at, sea::base, lifeT, kLifeView + 2000, consider); for (auto& s : probeLifeSpots) consider(s); try { lakeSpots(e.at, consider); } catch (...) { lakeArea.on = false; MT_LOG("sea life: the lake's schools off, an error"); } }
    std::sort(wanted.begin(), wanted.end(), [](const Want& a, const Want& b) { return a.d != b.d ? a.d < b.d : a.spot.id < b.spot.id; });

    // the water of the nearest first, a few a pass; what is known is asked again every 4 s (the world streams in)
    int surveys = fresh ? 64 : 3;
    for (int pass = 0; pass < 2; pass++)                          // what was never asked goes first
        for (auto& w : wanted) {
            if (surveys <= 0) break;
            SpotWater& sw = spotWater[w.spot.id];
            if (pass == 0 ? sw.known : (!sw.known || now_s - sw.at < 4)) continue;
            sealife::Shoal s;
            s.shape(w.spot, w.spot.kind == sealife::SHARK ? kSharkBounds : w.spot.kind == sealife::BIG ? kBigBounds : 1800);
            surveySpot(s, sw);
            surveys--;
        }
    if (spotWater.size() > 400)
        for (auto it = spotWater.begin(); it != spotWater.end();) it = now_s - it->second.at > 30 ? spotWater.erase(it) : std::next(it);

    // the nearest win, whatever the limits
    int schools = 0, small_ = 0, sharks = 0, bigs = 0, fish = 0;
    static std::vector<const Want*> chosen;
    chosen.clear();
    for (auto& w : wanted) {
        auto sw = spotWater.find(w.spot.id);
        if (sw == spotWater.end() || !sw->second.open) continue;
        if (w.spot.kind == sealife::SHARK) {
            if (sharks >= kSharks) continue;
            sharks++;
        } else if (w.spot.kind == sealife::BIG) {
            if (bigs >= kBig) continue;
            bigs++;
        } else {
            const bool big = w.spot.n > 15;
            if ((big ? schools >= kSchools : small_ >= kSmallCap) || fish + w.spot.n > kMaxFish) continue;
            (big ? schools : small_)++;
            fish += w.spot.n;
        }
        chosen.push_back(&w);
    }

    // going: unseen at once, at the edge of sight in 5 s, in plain view not until it can be
    for (size_t i = 0; i < shoals.size();) {
        LiveShoal& h = shoals[i];
        bool keep = false;
        for (auto* w : chosen)
            if (w->spot.id == h.id) { keep = h.s.rebed(spotWater[h.id].bed) || fabs(spotWater[h.id].bed - h.bed) < 150; break; }   // unless its floor moved (a travelling one takes the new floor)
        // r14 (21 Dec 2026, the user: "floating fishes after a teleport"): a school placed right after a teleport, before the
        // sea-wide wave levels / beach waves of the new place were known (levelsPhysics, the shore map), was settled under the
        // flat sea's trough alone -- and in a 2-3 m swell its top swam in the air. A school whose place now dips deeper than
        // when it was placed (by over 50 cm) is dropped at once, seen or not, and placed again under the right ceiling.
        if (keep && !h.s.shark()) {
            const double dipNow = lifeDip(h.s.c.x, h.s.c.y);
            if (dipNow > h.dip + 50) { MT_LOG("sea life: a school placed under a %.0f cm trough now sits under %.0f -- placed again", h.dip, dipNow); dropShoal(i); continue; }
        }
        if (keep) {
            if (h.goneAt) { h.bornAt = now_s - 5 * sealife::clamp(1 - (now_s - h.goneAt) / 5, 0, 1); h.goneAt = 0; }
            i++;
            continue;
        }
        if (fresh || !seen(h, e) || (h.goneAt && now_s - h.goneAt >= 5)) { dropShoal(i); continue; }
        if (!h.goneAt && shoalDist(h, e) > h.sight * 0.7) h.goneAt = now_s;
        i++;
    }

    // coming, the same way
    int live = liveFish(), makes = fresh ? 40 : 2, nSchool = 0, nSmall = 0, nShark = 0, nBig = 0;
    for (auto& h : shoals) {
        if (h.s.shark()) nShark++;
        else if (h.s.big()) nBig++;
        else if (h.s.spot.n > 15) nSchool++;
        else nSmall++;
    }
    lifeHeld = 0;
    for (auto* w : chosen) {
        if (makes <= 0) break;
        if (shoalById(w->spot.id)) continue;
        const bool shark = w->spot.kind == sealife::SHARK, whale = w->spot.kind == sealife::BIG, big = w->spot.n > 15;
        if (shark ? nShark >= kSharks : whale ? nBig >= kBig : (live + w->spot.n > kMaxFish || (big ? nSchool >= kSchools : nSmall >= kSmallCap))) continue;
        LiveShoal h;
        h.id = w->spot.id;
        h.bed = spotWater[h.id].bed;
        h.s.shape(w->spot, shark ? kSharkBounds : whale ? kBigBounds : 1800);
        const double dip = lifeDip(w->spot.x, w->spot.y);   // round 2: under the wave zone's troughs too; r7: and the ocean's
        h.dip = dip;
        if (!h.s.settle(sea::base - dip, sea::base - dip - (shark ? 300 : kFishTop), h.bed, shark ? kSharkDeep : lifeClearAt(w->spot.x, w->spot.y))) continue;
        h.sight = sealife::sightFor(h.s.spot.kind, h.s.size, kLifeView);
        sealife::V v;
        h.s.centre(lifeT, h.s.c, v);
        const char* how = "there on arrival";
        if (!fresh) {
            if (!seen(h, e)) how = "out of sight";
            else if (shoalDist(h, e) > h.sight * 0.7) { how = "fading in"; h.bornAt = now_s; }
            else { lifeHeld++; continue; }                        // in plain view: when the camera has left it
        }
        {   // its mesh first, over the coming frames: a blocking load here froze the game for good after a teleport (26 Dec 00:49)
            const sealife::Species* S = h.s.spc();
            std::vector<std::wstring> need{S ? assetPath(S->mesh) : std::wstring(kFishMesh)};
            if (shark && S && !S->anim.empty()) need.push_back(assetPath(S->anim));
            if (shark) need.push_back(kFishClass);
            if (!softload::ready(lifeWorldActor(), need)) continue;
        }
        h.s.populate(lifeT);
        h.movedAt = now_s;
        if (!(shark ? makeSharkShoal(h, e) : whale ? makeBig(h, e) : makeSchool(h, e))) break;
        MT_LOG("sea life: %s of %d (kind %d) %s at %.0f %.0f %.0f, %.0f m deep, %.0f m away, bed %.0f, id %016llx, server time %.0f",
               shark ? ((h.id >> 5) & 1 ? "a hammerhead" : "a white shark") : "a school", w->spot.n, w->spot.kind, how,
               h.s.c.x, h.s.c.y, h.s.c.z, (sea::base - h.s.c.z) / 100, sealife::len(h.s.c - e.at) / 100, h.bed,
               (unsigned long long)h.id, lifeT);
        if (shark) nShark++;
        else if (whale) nBig++;
        else { (big ? nSchool : nSmall)++; live += w->spot.n; }
        shoals.push_back(std::move(h));
        makes--;
    }
    if (!atSea && shoals.empty() && !fishPool.empty()) {          // off the sea: the parked animated fish go as well
        for (auto& k : fishPool) if (k.a.ok()) destroyActor(k.a.r);
        fishPool.clear();
    }
}
// Every 2 s: whether there is sea life at all, the boats about, the log line
static void seaLife(uintptr_t pawn, const Vec& at) {
    static bool speciesRead = false;
    if (!speciesRead) { speciesRead = true; readSpecies(); }
    lifeActive = false;
    if (kSchools <= 0 || !sea::base || !alive(ctxVeh)) return;
    static int dedicated = -1;
    if (dedicated < 0) {   // the fish are scenery of each player's own game: none on a dedicated server
        static uintptr_t fDedi = findFn("IsDedicatedServer", "KismetSystemLibrary");
        struct { uintptr_t ctx; bool ret; } d = {ctxVeh.o, false};
        if (fDedi && sysCDO) api->process_event(sysCDO, fDedi, &d);
        dedicated = d.ret;
    }
    if (dedicated || !lifeReady()) return;
    lifeActive = true;
    std::vector<std::pair<double, Ref>> hulls;
    lifeMovers.clear();
    for (auto& r : listed) {
        if (!alive(r)) continue;
        lifeMovers.push_back(r);
        Vec d = vec(r.o, fLoc) + at * -1;
        const double d2 = d.x * d.x + d.y * d.y;
        if (d2 < (kLifeView + 15000) * (kLifeView + 15000)) hulls.push_back({d2, r});
    }
    std::sort(hulls.begin(), hulls.end(), [](const std::pair<double, Ref>& a, const std::pair<double, Ref>& b) { return a.first < b.first; });
    lifeHulls.clear();
    for (auto& h : hulls) if (lifeHulls.size() < 16) lifeHulls.push_back(h.second);
    if (pawn) lifeMovers.push_back(refOf(pawn));
    if (alive(lifeWorld) && lf.playerArray >= 0 && lf.pawnOf >= 0) {
        uintptr_t list = get<uintptr_t>(lifeWorld.o + lf.playerArray);
        int n = get<int>(lifeWorld.o + lf.playerArray + 8);
        for (int i = 0; list && i < n && i < 128; i++) {
            uintptr_t ps = get<uintptr_t>(list + 8ull * i);
            uintptr_t p = ps ? get<uintptr_t>(ps + lf.pawnOf) : 0;
            if (p && alive(refOf(p))) lifeMovers.push_back(refOf(p));
        }
    }
    static double saidAt;
    if (now_s - saidAt > 60 || now_s < saidAt) {   // what there is, why there is none, and what it costs
        saidAt = now_s;
        int puppets = 0, nSharks = 0;
        for (auto& k : fishPool) if (k.id) puppets++;
        for (auto& h : shoals) if (h.s.shark()) nSharks++;
        const double rich = sealife::richness(at.x, at.y, lifeT);
        MT_LOG("sea life: %d shoal(s), %d fish (%d animated), %d shark(s), %d waiting to be out of view; here it is %s (%.2f); "
               "%.2f ms a frame, worst %.2f, %d fish moved a frame; the player %.0f m %s the sea level; server time %.0f",
               (int)shoals.size() - nSharks, liveFish(), puppets, nSharks, lifeHeld,
               rich < sealife::EMPTY ? "an empty stretch" : rich >= sealife::RICH ? "a rich one" : "normal", rich,
               moveFrames ? moveCost / moveFrames : 0, moveWorst, moveFrames ? movedFish / moveFrames : 0,
               fabs(sea::base - at.z) / 100, at.z < sea::base ? "under" : "over", lifeT);
        moveFrames = movedFish = 0;
        moveCost = moveWorst = 0;
    }
}
// The server's clock, with its small corrections eased in; false: no game state to ask. jumped: start over
static bool lifeClock(bool& jumped) {
    struct { uintptr_t ctx, ret; } g = {ctxVeh.o, 0};
    api->process_event(gameplayCDO, lf.gameState, &g);
    if (!g.ret) return false;
    if (g.ret != lifeWorld.o || !alive(lifeWorld)) {
        forgetLife();
        lifeWorld = refOf(g.ret);
    }
    double t = 0;
    api->process_event(g.ret, lf.serverTime, &t);
    if (!(t > 0 && t < 1e9)) return false;
    if (lifeT < 0 || fabs(t - lifeT) > 2) { lifeT = t; jumped = true; }
    else {
        lifeT += dt;
        lifeT += (t - lifeT) * (std::min)(1.0, dt * 2);
    }
    return true;
}
// The nearest fish in view get the swim animation, four times a second
static void pickAnimated(const LifeEye& e) {
    static double pickedAt;
    if (now_s - pickedAt < 0.25 && now_s >= pickedAt) return;
    pickedAt = now_s;
    for (auto& k : fishPool) if (k.id && !k.a.ok()) releaseSlot(k);
    struct Near { double d; LiveShoal* h; int i; };
    static std::vector<Near> cand;
    cand.clear();
    for (auto& h : shoals) {
        const sealife::Species* S = h.s.spc();
        // the game's animated fish wears the game's own mesh: it may not stand in for the pack's fish
        if (h.s.loner() || (S && S->upright) || h.goneAt || grown(h) < 1 || sealife::len(h.s.c - e.at) - h.s.reach() > 2500) continue;
        for (int i = 0; i < (int)h.s.fish.size(); i++) {
            const sealife::V d = h.s.fish[i].p - e.at;
            const double d2 = sealife::dot(d, d);
            if (d2 >= 1800.0 * 1800.0 || (d2 > 400.0 * 400.0 && sealife::dot(d, e.fwd) < 0)) continue;   // none behind the camera
            cand.push_back({d2 * (h.s.fish[i].actor >= 0 ? 0.6 : 1), &h, i});   // those that have it keep it
        }
    }
    const size_t want = (std::min)(cand.size(), (size_t)kAnimated);
    if (want && want < cand.size())
        std::nth_element(cand.begin(), cand.begin() + want, cand.end(), [](const Near& a, const Near& b) { return a.d < b.d; });
    bool kept[kAnimatedCap] = {false};
    for (size_t i = 0; i < want; i++) { int a = cand[i].h->s.fish[cand[i].i].actor; if (a >= 0 && a < kAnimatedCap) kept[a] = true; }
    for (size_t i = 0; i < fishPool.size(); i++) if (!kept[i]) releaseSlot(fishPool[i]);
    int spawns = 0;
    size_t slot = 0;
    for (size_t i = 0; i < want; i++) {
        LiveShoal& h = *cand[i].h;
        sealife::Fish& f = h.s.fish[cand[i].i];
        if (f.actor >= 0) continue;
        while (slot < fishPool.size() && fishPool[slot].id) slot++;
        if (slot >= (size_t)kAnimated) break;
        if (slot == fishPool.size()) fishPool.push_back({});
        FishSlot& k = fishPool[slot];
        if (!k.a.ok()) {
            if (spawns++ >= 2) break;       // a couple a pass: no hitch
            uintptr_t a = spawnPuppet(ev(f.p));
            if (!a) break;
            k.a = lifeRef(a);
        }
        moveActor(k.a.r.o, f.p, f.hy, f.hp);
        setScale(k.a.r.o, f.scale, f.scale, f.scale * h.s.type().tall);
        setFlag(k.a.r.o, lf.hidden, false);
        k.id = h.id; k.fish = cand[i].i;
        f.actor = (int)slot;
        h.dirty = true;
    }
}
// A fright's way out, if there is one: straight away, else to either side
static void frighten(LiveShoal& h, const sealife::V& away) {
    const sealife::V ways[3] = {away, {-away.y, away.x, 0}, {away.y, -away.x, 0}};
    const Vec c = ev(h.s.c);
    for (auto& w : ways)
        if (!lifeHit(c, c + ev(w) * (h.s.reach() + 600), &lifeIgnore)) { h.s.scare(lifeT, w); return; }
    h.s.shrug(lifeT);
}
// Every frame. The centres follow the clock; at most FishPerFrame fish move, what is in view first
static void seaMove(const Vec& eyeAt) {
    if (!lifeActive || !lf.ok || !sea::base || !alive(ctxVeh)) return;
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    bool fresh = false;
    if (!lifeClock(fresh)) return;
    const LifeEye e = eyeNow(eyeAt);
    static sealife::V eyeWas;
    static double scannedAt;
    if (sealife::len(e.at - eyeWas) > 3000) fresh = true;         // a teleport: what is there is simply there
    eyeWas = e.at;
    lifeIgnore.clear();
    for (auto& r : lifeMovers) if (alive(r)) lifeIgnore.push_back(r.o);
    for (size_t i = 0; i < shoals.size();) {
        if (!shoals[i].actor.ok() || (!shoals[i].s.shark() && !shoals[i].ism.ok())) dropShoal(i);
        else i++;
    }
    if (fresh || now_s - scannedAt > 0.25 || now_s < scannedAt) {
        scannedAt = now_s;
        lifeScan(e, fresh);
    }
    if (shoals.empty()) return;
    pickAnimated(e);
    struct Due { double late, dist; LiveShoal* h; };
    Due due[kSchoolCap + kSmallCap + kSharkCap + kBigCap];
    int nDue = 0, frights = 0;
    for (auto& h : shoals) {
        sealife::V away;
        if (h.s.steer(dt, lifeT, lifeThreatList, away) && frights < 3) { frighten(h, away); frights++; }
        const double d = shoalDist(h, e), since = now_s - h.movedAt;
        if (d > h.sight + 500 && !h.dirty) continue;              // nothing of it is drawn
        // every frame for what is seen (moved 8 times a second, they were seen to step); little for what is behind
        const bool view = inView(h, e);
        const double every = h.s.loner() ? 0 : !view ? 1 / 8.0 : d < 7000 ? 0 : 1 / 15.0;
        if (since < every && !h.dirty) continue;
        if (nDue < kSchoolCap + kSmallCap + kSharkCap + kBigCap) due[nDue++] = {h.dirty ? 1e12 : since * 1e4 / (d + 500) * (view ? 4 : 1), d, &h};
    }
    std::sort(due, due + nDue, [](const Due& a, const Due& b) { return a.late > b.late; });
    for (int i = 0, moved = 0; i < nDue; i++) {
        LiveShoal& h = *due[i].h;
        const int n = (int)h.s.fish.size();
        if (n > 1 && moved && moved + n > kPerFrame) continue;
        moved += n;
        movedFish += n;
        h.s.swim(now_s - h.movedAt, lifeT, lifeThreatList);
        h.movedAt = now_s;
        // 18 Dec 2026 sub3 (the user: fish out of the water at high waves): a shoal is settled under the troughs at its
        // spot (settle), but its fish roam tens of metres from it, pitch nose-up and ride a spectrum/zone sea that differs
        // from place to place. Every fish near the top is kept under the DRAWN surface where it is now, its body
        // (0.6 x height + 30, as settle) and its raised nose included. Fish well under the deepest trough skip the
        // height call, so a deep shoal costs nothing.
        if (sea::base) {
            const double half = 0.6 * h.s.fishHeight() + 30;
            const double reach = sea::base - 2 * lifeDip(h.s.spot.x, h.s.spot.y) - 600;
            for (auto& f : h.s.fish) {
                const double top = half + 0.5 * f.len * fabs(sin(f.hp));
                if (f.p.z + top < reach) continue;
                const double lid = sea::base + sea::height(f.p.x, f.p.y) - top;
                if (f.p.z > lid) f.p.z = lid;
            }
        }
        h.dirty = false;
        const double g = grown(h);
        if (h.s.loner()) {
            const sealife::Fish& f = h.s.fish[0];
            // a rigid body has no flex, so a big one rocks gently with its fluke stroke (~7 s, +-1.5 deg) instead
            const double bob = h.s.big() ? 0.026 * sin(2 * sealife::PI * lifeT / 7 + f.phase) : 0;
            if (h.s.big()) moveBig(h, h.actor.r.o, f, f.hp + bob);
            else moveActor(h.actor.r.o, f.p, f.hy, f.hp);
            const double s = (std::max)(0.0001, drawn(h, f.p, e, g));
            if (fabs(s - h.scaleWas) > 0.01) { setScale(h.actor.r.o, s, s, s); h.scaleWas = s; }
            continue;
        }
        fishXf.resize(n);
        const double beat = 1 - sealife::smooth((due[i].dist - 1500) / 2500);   // faded out, not switched
        for (int j = 0; j < n; j++) {
            const sealife::Fish& f = h.s.fish[j];
            fishXf[j] = instanceXf(h, f, e, g, beat);
            if (f.actor >= 0 && f.actor < (int)fishPool.size() && fishPool[f.actor].a.ok())
                moveActor(fishPool[f.actor].a.r.o, f.p, f.hy, f.hp);
        }
        XfArray list{fishXf.data(), n, n};
        alignas(16) unsigned char b[0x40] = {0};    // from 0, local space, no render state rebuild
        memcpy(b + lf.bList, &list, sizeof list);
        api->process_event(h.ism.r.o, lf.batch, b);
    }
    QueryPerformanceCounter(&t1);
    const double ms = 1000.0 * (t1.QuadPart - t0.QuadPart) / hz.QuadPart;
    moveCost += ms; moveFrames++;
    if (ms > moveWorst) moveWorst = ms;
}

// Ducks (2 Dec 2026, the user: ducks floating and roaming on Mangalia's lake and along calm coast and harbour water).
// The game has no bird actor: SM_DC_DuckBody + SM_DC_DuckHead (dc_work/sealife/make_duck.py, /Game/DC/Sea, on the fish
// material), one actor per flock with an instanced component per mesh, each duck an instance in both, the head bobbing
// and now and then dabbling on its own. A flock of 3-8 paddles slowly, rides the sea's height at its spot, turns away from
// land (and the lake's edge), boats and people, and goes beyond Range. [SeaLife.Ducks]: Enabled, Lake (flocks on the
// lake while you are within Range of it), Coast (flocks at most along calm shores near you), Range (m), Calm (cm: the
// most a wave zone may dip there). Scenery of each player's own game: none on a dedicated server. A C++ error turns
// only the ducks off.
static bool kDucks = true;
static int kDuckLake = 3, kDuckCoast = 4;
static double kDuckRange = 120000, kDuckCalm = 80;
static const wchar_t* kDuckBody = L"/Game/DC/Sea/SM_DC_DuckBody.SM_DC_DuckBody";
static const wchar_t* kDuckHead = L"/Game/DC/Sea/SM_DC_DuckHead.SM_DC_DuckHead";
struct Duck { double ox, oy, ph, yaw; };
struct Flock {
    uint64_t id = 0; bool lake = false;
    double x = 0, y = 0, hd = 0, speed = 25, lookAt = 0, fleeUntil = 0;
    Vec anchor{};
    LifeRef actor, body, head;
    std::vector<Duck> d;
};
static std::vector<Flock> flocks;
static std::unordered_map<uint64_t, char> duckCells;   // a coast cell asked once: 1 ducks there, 0 none
static uintptr_t duckIsm(uintptr_t host, uintptr_t mesh, const FishXf& rel, bool root) {
    alignas(16) unsigned char p[0x100] = {0};
    memcpy(p + lf.aClass, &lf.ismCls, 8); memcpy(p + lf.aXf, &rel, sizeof rel); p[lf.aDefer] = 1;
    api->process_event(host, lf.add, p);
    uintptr_t c = 0;
    memcpy(&c, p + lf.aRet, 8);
    if (!c) return 0;
    unsigned char movable[0x10] = {2}, none[0x10] = {0}, m[0x20] = {0};
    api->process_event(c, lf.mobility, movable);
    api->process_event(c, lf.collision, none);
    setFlag(c, lf.noDecals, false);
    memcpy(m, &mesh, 8);
    api->process_event(c, lf.setMesh, m);
    alignas(16) unsigned char f[0x100] = {0};
    memcpy(f + lf.fComp, &c, 8); memcpy(f + lf.fXf, &rel, sizeof rel);
    api->process_event(host, lf.finish, f);
    struct { int start, end; } cd = {(int)kDuckRange, (int)kDuckRange + 2000};
    api->process_event(c, lf.cullDist, &cd);
    (void)root;
    return c;
}
static void duckXf(const Flock& k, double t, std::vector<FishXf>& body, std::vector<FishXf>& head) {
    body.resize(k.d.size()); head.resize(k.d.size());
    const double ch = cos(k.hd), sh = sin(k.hd);
    for (size_t i = 0; i < k.d.size(); i++) {
        const Duck& u = k.d[i];
        const double dx = u.ox + 60 * sin(0.11 * t + u.ph), dy = u.oy + 60 * sin(0.07 * t + 2 * u.ph);   // loose: they drift
        const double x = k.x + dx * ch - dy * sh, y = k.y + dx * sh + dy * ch;
        const double yaw = k.hd + 0.35 * sin(0.23 * t + u.ph) + u.yaw;
        FishXf b{};
        b.q[2] = sin(yaw / 2); b.q[3] = cos(yaw / 2);
        b.t[0] = x - k.anchor.x; b.t[1] = y - k.anchor.y; b.t[2] = sea::base + swell(x, y) - k.anchor.z;
        b.s[0] = b.s[1] = b.s[2] = 1;
        FishXf h = b;
        const double dab = sin(0.13 * t + 3 * u.ph) > 0.96 ? 1 : 0;    // now and then the head goes under
        const double fwd = 4 * dab, up = 1.5 * sin(2.1 * t + u.ph) - 14 * dab;
        h.t[0] += cos(yaw) * fwd; h.t[1] += sin(yaw) * fwd; h.t[2] += up;
        body[i] = b; head[i] = h;
    }
}
static bool duckMake(Flock& k) {
    if (!softload::ready(lifeWorldActor(), {kDuckBody, kDuckHead})) return false;
    uintptr_t bodyMesh = rooted(loadAsset(kDuckBody)), headMesh = rooted(loadAsset(kDuckHead));
    if (!bodyMesh || !headMesh) { kDucks = false; MT_LOG("ducks: off, the duck meshes are not there (/Game/DC/Sea)"); return false; }
    const double z = sea::base;
    uintptr_t host = spawnActorAt(lf.actorCls, k.x, k.y, z);
    if (!host) return false;
    k.actor = lifeRef(host);
    FishXf rel{}; rel.q[3] = 1; rel.t[0] = k.x; rel.t[1] = k.y; rel.t[2] = z; rel.s[0] = rel.s[1] = rel.s[2] = 1;
    FishXf one{}; one.q[3] = 1; one.s[0] = one.s[1] = one.s[2] = 1;
    uintptr_t b = duckIsm(host, bodyMesh, rel, true);
    uintptr_t h = b ? duckIsm(host, headMesh, one, false) : 0;
    if (!b || !h) { destroyActor(k.actor.r); return false; }
    k.body = lifeRef(b); k.head = lifeRef(h);
    k.anchor = vec(b, lf.compLoc);
    std::vector<FishXf> bx, hx;
    duckXf(k, lifeT > 0 ? lifeT : now_s, bx, hx);
    for (auto* pr : {&bx, &hx}) {
        XfArray list{pr->data(), (int)pr->size(), (int)pr->size()};
        alignas(16) unsigned char a[0x40] = {0};
        memcpy(a + lf.iList, &list, sizeof list);
        api->process_event(pr == &bx ? b : h, lf.addInst, a);
    }
    return true;
}
static void duckSeed(Flock& k, uint64_t id, bool lake) {
    sealife::Rng r(id);
    k.id = id; k.lake = lake; k.hd = r.in(0, 2 * sealife::PI); k.speed = r.in(15, 35);
    const int n = 3 + (int)(r.u() * 6);                            // 3..8
    for (int i = 0; i < n; i++) k.d.push_back({r.in(-350, 350), r.in(-250, 250), r.in(0, 2 * sealife::PI), r.in(-0.3, 0.3)});
}
// Is a coast spot good for ducks: open, calm water within 250 m of a shore
static bool duckWater(double x, double y) {
    if (sea::zoneTrough(x, y) > kDuckCalm || landOver(x, y, nullptr)) return false;
    for (int i = 0; i < 8; i++) {
        const double a = i * sealife::PI / 4;
        if (landOver(x + 25000 * cos(a), y + 25000 * sin(a), nullptr)) return true;
    }
    return false;
}
static void ducksTick(uintptr_t pawn, Vec me, double dt) {
    if (!kDucks || !sea::base || !lifeReady() || dedicatedServer() || !lifeTraceReady()) return;
    const double t = lifeT > 0 ? lifeT : now_s, R2 = kDuckRange * kDuckRange;
    // going: beyond range, or their actor gone
    for (size_t i = 0; i < flocks.size();) {
        Flock& k = flocks[i];
        const double dx = k.x - me.x, dy = k.y - me.y;
        if (!k.body.ok() || !k.head.ok() || dx * dx + dy * dy > R2 * 1.1) {
            if (k.actor.ok()) destroyActor(k.actor.r);
            flocks.erase(flocks.begin() + i);
            continue;
        }
        i++;
    }
    auto has = [&](uint64_t id) { for (auto& k : flocks) if (k.id == id) return true; return false; };
    static double makeAt;
    if (now_s - makeAt > 0.5 || now_s < makeAt) {                 // at most one new flock (or one coast survey) a half second
        makeAt = now_s;
        bool made = false;
        if (lakeArea.on && kDuckLake > 0) {
            const double dx = me.x - lakeArea.cx, dy = me.y - lakeArea.cy;
            if (dx * dx + dy * dy < R2)
                for (int i = 0; i < kDuckLake && i < 16 && !made; i++) {
                    const uint64_t id = sealife::mix(0xD0C4A1EULL, (uint64_t)i);
                    if (has(id)) continue;
                    Flock k; duckSeed(k, id, true);
                    sealife::Rng r(sealife::mix(id, 3));
                    const double a = r.in(0, 2 * sealife::PI), q = 0.55 * sqrt(r.u()), u = q * lakeArea.hx * cos(a), v = q * lakeArea.hy * sin(a);
                    k.x = lakeArea.cx + lakeArea.c * u - lakeArea.s * v; k.y = lakeArea.cy + lakeArea.s * u + lakeArea.c * v;
                    if (duckMake(k)) { flocks.push_back(std::move(k)); made = true; }
                }
        }
        int coast = 0;
        for (auto& k : flocks) if (!k.lake) coast++;
        if (!made && coast < kDuckCoast) {                          // the 600 m cells around, nearest unasked first
            const double cell = 60000;
            const int64_t cx = (int64_t)floor(me.x / cell), cy = (int64_t)floor(me.y / cell);
            const int span = (int)(kDuckRange / cell);
            for (int ring = 0; ring <= span && !made; ring++)
                for (int64_t ix = cx - ring; ix <= cx + ring && !made; ix++)
                    for (int64_t iy = cy - ring; iy <= cy + ring && !made; iy++) {
                        if ((std::max)(llabs(ix - cx), llabs(iy - cy)) != ring) continue;
                        const uint64_t id = sealife::mix(sealife::mix(0xD0C4C0A5ULL, ix), iy);
                        if (has(id)) continue;
                        auto known = duckCells.find(id);
                        if (known != duckCells.end() && !known->second) continue;
                        sealife::Rng r(id);
                        if (r.u() > 0.35) { duckCells[id] = 0; continue; }     // most cells have none
                        const double x = (ix + r.in(0.2, 0.8)) * cell, y = (iy + r.in(0.2, 0.8)) * cell;
                        if ((x - me.x) * (x - me.x) + (y - me.y) * (y - me.y) > R2 * 0.8) continue;
                        if (lakeArea.in(x, y)) { duckCells[id] = 0; continue; }
                        if (known == duckCells.end()) {                        // the survey: a few traces, once per cell
                            duckCells[id] = duckWater(x, y) ? 1 : 0;
                            made = true;                                       // the pass's work is done either way
                            if (!duckCells[id]) continue;
                        }
                        Flock k; duckSeed(k, id, false); k.x = x; k.y = y;
                        if (duckMake(k)) flocks.push_back(std::move(k));
                        made = true;
                    }
            if (duckCells.size() > 4000) duckCells.clear();
        }
    }
    // paddling: wander, keep off land, the lake's edge, boats and people
    static std::vector<FishXf> bx, hx;
    for (auto& k : flocks) {
        if (now_s - k.lookAt > 1 || now_s < k.lookAt) {
            k.lookAt = now_s;
            const double ax = k.x + cos(k.hd) * 1200, ay = k.y + sin(k.hd) * 1200;
            const bool blocked = k.lake ? (lakeArea.on && !lakeArea.in(ax + (ax - lakeArea.cx) * 0.15, ay + (ay - lakeArea.cy) * 0.15))
                                        : landOver(ax, ay, nullptr);
            if (blocked) {                                          // the freer side
                const double l = k.hd + 1.9, rr = k.hd - 1.9;
                auto bad = [&](double h) { const double bx_ = k.x + cos(h) * 1200, by_ = k.y + sin(h) * 1200;
                    return k.lake ? !lakeArea.in(bx_, by_) : landOver(bx_, by_, nullptr); };
                k.hd = !bad(l) ? l : !bad(rr) ? rr : k.hd + sealife::PI;
            }
            Vec threat{}; bool scared = false;
            if (pawn) { const Vec p = vec(pawn, fLoc); if (fabs(p.z - sea::base) < 400 && dist2d(p, Vec{k.x, k.y, 0}) < 1500) { threat = p; scared = true; } }
            for (const Ref& b : lifeHulls) if (alive(b)) { const Vec p = vec(b.o, fLoc); if (dist2d(p, Vec{k.x, k.y, 0}) < 3000) { threat = p; scared = true; } }
            if (scared) { k.hd = atan2(k.y - threat.y, k.x - threat.x); k.fleeUntil = now_s + 6; }
        }
        k.hd += 0.05 * sin(0.03 * t + k.d[0].ph) * dt;              // a slow meander
        const double v = now_s < k.fleeUntil ? 90 : k.speed;
        k.x += cos(k.hd) * v * dt; k.y += sin(k.hd) * v * dt;
        duckXf(k, t, bx, hx);
        for (int j = 0; j < 2; j++) {
            auto& list_ = j ? hx : bx;
            XfArray list{list_.data(), (int)list_.size(), (int)list_.size()};
            alignas(16) unsigned char b[0x40] = {0};
            memcpy(b + lf.bList, &list, sizeof list);
            api->process_event(j ? k.head.r.o : k.body.r.o, lf.batch, b);
        }
    }
}
static void ducksOff(const char* why) {
    kDucks = false;
    for (auto& k : flocks) if (k.actor.ok()) destroyActor(k.actor.r);
    flocks.clear();
    MT_LOG("ducks: off, an error (%s)", why);
}

// The net davit (2026-11-19, the user: "a small crane on the back ... fish from the right or the left"): a boat with a
// DavitArm component (the fishing boat; the arm swings on a joint from the stern seat's panel) drops its net under
// the arm's NetDrop socket, so the side it lands on is where the arm points. Without one, 25 m in front as before.
static bool netDropOf(uintptr_t veh, double& x, double& y) {
    static uintptr_t fComps = findFn("K2_GetComponentsByClass", "Actor"), fSock = findFn("GetSocketLocation", "SceneComponent");
    static uintptr_t cScene = api->find_object("Class", "SceneComponent", "/Script/Engine");
    const uint32_t nDrop = subdash::cachedName("NetDrop");   // 30 Nov: no pool walk on the game thread at the first haul
    if (!fComps || !fSock || !cScene || !nDrop) return false;
    CompsParm p = {cScene, 0, 0, 0};
    api->process_event(veh, fComps, &p);
    for (int i = 0; p.data && i < p.num && i < 512; i++) {
        uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
        if (!c || objName(c).rfind("DavitArm", 0) != 0) continue;
        alignas(16) unsigned char q[0x40] = {0};
        memcpy(q + off(fSock, "InSocketName"), &nDrop, 4);
        api->process_event(c, fSock, q);
        Vec w; memcpy(&w, q + off(fSock, "ReturnValue"), 24);
        x = w.x; y = w.y;
        return true;
    }
    return false;
}

static void deployNet(void) {
    if (!alive(ctxVeh)) return;
    // in front of the boat, 25 m out
    Vec at = vec(ctxVeh.o, fLoc);
    Vec fwd{};
    api->process_event(ctxVeh.o, fFwd, &fwd);
    double len = sqrt(fwd.x * fwd.x + fwd.y * fwd.y);
    if (len < 0.01) return;
    double x = at.x + fwd.x / len * 2500, y = at.y + fwd.y / len * 2500;
    bool davit = netDropOf(ctxVeh.o, x, y);
    if (davit) MT_LOG("net: under the davit at %.0f %.0f", x, y);
    double z = sea::base ? sea::base : at.z;      // the sea's own level
    uintptr_t cls = loadClass(kNetClass);
    if (!cls) { MT_LOG("net: the class %ls did not load", kNetClass.c_str()); return; }
    uintptr_t point = spawnActorAt(cls, x, y, z);
    if (!point) { MT_LOG("net: the point did not spawn"); return; }
    // the net itself: a static mesh actor with the net's mesh, no collision
    uintptr_t meshActor = 0;
    if (uintptr_t smCls = loadClass(L"/Script/Engine.StaticMeshActor")) {
        meshActor = spawnActorAt(smCls, x, y, z);
        if (meshActor) {
            static uintptr_t fSetMesh = findFn("SetStaticMesh", "StaticMeshActor"),
                             fMobility = findFn("SetMobility", "StaticMeshActor"),
                             fCollision = findFn("SetCollisionEnabled", "StaticMeshActor");
            uintptr_t mesh = loadAsset(kNetMesh + L".SM_BT_FishNet");
            if (fSetMesh && mesh) {
                unsigned char q[0x40] = {0};
                memcpy(q + off(fSetMesh, "NewMesh"), &mesh, 8);
                api->process_event(meshActor, fSetMesh, q);
            }
            if (fMobility) { unsigned char q[0x10] = {0}; q[0] = 0; api->process_event(meshActor, fMobility, q); }   // Movable
            if (fCollision) { unsigned char q[0x10] = {0}; q[0] = 0; api->process_event(meshActor, fCollision, q); }  // NoCollision
        }
    }
    nets.push_back({point, meshActor, x, y, z});
    spawnFishAt(x, y, z, kNetFish, 150, false);      // the fish gather in it
    MT_LOG("net: deployed at %.0f %.0f %.0f (the point %p, the mesh %p, %d fish)", x, y, z, (void*)point, (void*)meshActor, kNetFish);
}

static void haulNet(void) {
    if (!alive(ctxVeh)) return;
    Vec at = vec(ctxVeh.o, fLoc);
    double best = 1e12;
    int idx = -1;
    for (size_t i = 0; i < nets.size(); i++) {
        double d = sqrt((nets[i].x - at.x) * (nets[i].x - at.x) + (nets[i].y - at.y) * (nets[i].y - at.y));
        if (d < best) { best = d; idx = (int)i; }
    }
    if (idx < 0 || best > 4000) { MT_LOG("net: there is no net within 40 m"); return; }
    Net n = nets[idx];
    nets.erase(nets.begin() + idx);
    static uintptr_t fDestroy = findFn("Destroy", "Actor");
    if (fDestroy) {
        unsigned char q[0x10] = {0};
        if (n.point) api->process_event(n.point, fDestroy, q);
        if (n.mesh) api->process_event(n.mesh, fDestroy, q);
    }
    MT_LOG("net: hauled in at %.0f %.0f %.0f", n.x, n.y, n.z);
}

static btnet::Net bnet("BOAT", 1);   // 28 Dec 2026: this plugin's messages between the players (boat_sync.hpp; netTick below)
// a boat another machine names: by its vehicle id, a rented one (no id) as the nearest of its class within 40 m of the place given
static uintptr_t boatBy(int64_t vid, const std::string& cls, const Vec& at) {
    uintptr_t v = 0; double best = 4000.0 * 4000.0;
    for (const Ref& r : listed) {
        if (!alive(r)) continue;
        const int64_t id = oNetVehId >= 0 ? get<int64_t>(r.o + oNetVehId) : -1;
        if (vid > 0) { if (id == vid) return r.o; continue; }
        if (id > 0 || objName(classOf(r.o)) != cls) continue;
        const Vec d = vec(r.o, fLoc) + at * -1;
        if (dot(d, d) < best) { best = dot(d, d); v = r.o; }
    }
    return v;
}
#include "body_diag.hpp"   // 23 Nov 2026 crash hunt: what the bodies near the player are made of
#include "sea_tow.hpp"   // 23 Nov 2026: boat-to-boat towing rope sized for the hulls (tow::frame below)
#include "swallow.hpp"   // 9 Dec 2026: the Leviathan swallows a sub, the great shark a diver (swallow::tick below)
#include "fishing.hpp"   // 20 Dec 2026: fishing nets (fishing::tick below, fishing::dragScale in the drag step)
#include "far_sea.hpp"   // 26 Dec 2026: flat sea beyond the water window, seen from the air
#include "anchor.hpp"    // 23 Dec 2026: the ship's anchor (anchor::tick below, anchor::pull after the drag step)
#include "ship_helm.hpp"   // 29 Dec 2026: the throttle lever and the panel at the wheel; a player on a boat that is taken away

static void netTick() {
    static bool on = false; static double at = -1e9;
    if (!on) {
        on = true;
        bnet.onClient = [](const std::string& t) {
            const auto w = btnet::words(t);
            if (w.empty()) return;
            if (w[0] == "S") fishing::onBoatState(w); else if (w[0] == "W") swallow::onPoses(w); else if (w[0] == "E") swallow::onEaten(w); else if (w[0] == "H") helm::onClient(w);
        };
        bnet.onServer = [](btnet::Obj pc, const std::string& t) { const auto w = btnet::words(t); if (w.empty()) return; if (w[0] == "H") helm::onServer(pc.o, w); else swallow::onGuest(pc, w); };
        bnet.start();
    }
    if (fabs(now_s - at) < 0.05) return;
    at = now_s;
    bnet.tick(btnet::localController(), now_s);
}

// ---- 23 Dec 2026: a submarine's own oxygen (the user: "the sub holds oxygen of its own, shown on screen, refilled at the
// surface, much bigger than a person's; getting back in refills the player") ----
// Each sub carries a tank of person-seconds: [Boats] SubOxygenMinutes (60 = 120 breath-holds of the game's 30 s). It drains
// one second per seated person per second while the hull is under (depth > 1 m, the dash's depth), refills to full in
// SubOxygenRefillSeconds (45) at the surface. While it holds air the local player's breath is kept full in it (this is
// also how a swimmer is refilled on re-entry: the breath he lacked is taken from the tank). Empty: the cabin stops being
// air for the game's water test (gAirOutSub) and the game's own breath and pass-out run. SubOxygenMinutes=0: the old
// endless air. The sub dash shows it under the depth gauge (subdash::oxygenOf).
// shortcut: the tank lives on this machine only (not saved, not replicated); each client keeps its own copy for its sub.
extern "C" double BT_SuitsRefillSeconds(uintptr_t character);   // suits.hpp: a tank suit's full refill, s; -1 = no tank suit
// 26 Dec 2026: what the nets, anchors, spray and swallow load in one shot is asked for from the start of the world, over the
// frames that follow (~25 MB, kept for the session): none of them loads with the game stopped later, after a teleport say.
static void preload() {
    static bool done;
    static double at;
    if (done || !lifeWorldActor() || (now_s - at < 0.5 && now_s >= at)) return;
    static double since;
    at = now_s; if (!since) since = now_s;
    std::vector<std::wstring> v = swallow::assets();
    for (auto& p : {fishing::kNetMesh, fishing::kFloatMesh, fishing::kWireMesh, fishing::kHookRingMesh, fishing::kSackMesh[0], fishing::kSackMesh[1], fishing::kSackMesh[2], fishing::kSackMesh[3], kFishClass,
                    std::wstring(kFishMesh), std::wstring(L"/Game/Particles/Environment/Water/NS_WaterSpray_Point.NS_WaterSpray_Point")}) v.push_back(p);
    for (auto* s : {L"S", L"M", L"L"}) v.push_back(L"/Game/DC/BoaterTown/DeckGear/SM_BT_Anchor" + std::wstring(s) + L".SM_BT_Anchor" + s);
    done = softload::ready(lifeWorldActor(), v);
    if (done) MT_LOG("soft load: %zu assets ready %.1f s after the first ask (nothing waited for them)", v.size(), now_s - since);
}
namespace subair {
static double kMins = 60, kRefill = 45;
struct Tank { Ref r; double left; int said; };
static std::unordered_map<uintptr_t, Tank> tanks;
static Tank* tankOf(uintptr_t v) {
    auto it = tanks.find(v);
    if (it != tanks.end() && !alive(it->second.r)) { tanks.erase(it); it = tanks.end(); }
    if (it == tanks.end()) it = tanks.emplace(v, Tank{Ref{get<int>(v + L().obj_index, -1), v}, kMins * 60, 100}).first;
    return &it->second;
}
static double fractionOf(uintptr_t v) {
    if (kMins <= 0 || !v || !swallow::isSub(v)) return -1;
    return tankOf(v)->left / (kMins * 60);
}
static int seated(uintptr_t v) {
    if (!swallow::seatInit() || swallow::oSeatChar < 0) return 1;
    const uintptr_t d = get<uintptr_t>(v + swallow::oSeats); const int n = get<int>(v + swallow::oSeats + 8);
    int k = 0;
    for (int i = 0; i < n && i < 64; i++) { const uintptr_t s = get<uintptr_t>(d + 8 * i); if (s && get<uintptr_t>(s + swallow::oSeatChar)) k++; }
    return k;
}
// polish (23 Dec 2026, the user: O2 "should refill gradually at the surface (a visible rise), not instantly"; re-entering:
// "no change to the player's own level while inside; on exit the player leaves with full breath"):
//  - The refill runs at ONE rate, a full tank in SubOxygenRefillSeconds (240 s), whatever is missing: 10 minutes used come
//    back in a minute, the gauge climbing (with 60 min and 45 s, 5 % used came back in about 2 s: "instant").
//  - The default tank, SubOxygenMinutes = 40 person-minutes. Why: subs of this class (7-8 m, ~6 t, 2-3 seats: U-Boat Worx
//    C-Explorer 3, Triton 3300/3) dive 8-10 hours on their batteries and carry 96 hours of emergency life support for the
//    crew. The game's day is 30 real minutes (1 real minute = 48 game minutes), so the normal 8-10 h dive is ~10-12 real
//    minutes; 40 person-minutes gives a full crew of three ~13 minutes (~10.5 game hours, the normal dive) and a lone pilot
//    40 minutes (~32 game hours, the dive plus a long reserve). The 96 h reserve itself (6 real hours a person) would make
//    the tank meaningless, so it is left out on purpose.
//  - 26 Dec 2026 (the user: "the sub's O2 is right, but my own oxygen stays steady instead of refilling"): the player's own
//    breath now RISES while seated, a full one in kBreath s (the game's own rate), then stays full; every bit given is taken
//    from the tank, a full breath = 30 s of it. It was held at its entry level and set full only on leaving the seat.
//    A tank suit rises at its own RefillMinutes and is never drained in the cabin; leaving early does not fill it.
//    An empty tank gives nothing: the game's own drain runs and the player leaves with whatever is left.
//    shortcut: a tank suit's fill costs the sub one breath too, not its 30-200 minutes (that would empty the sub).
constexpr double kBreath = 5, kBreathCost = 30;
struct Fill { double b, left; };
constexpr Fill fill(double b, double left, double dt, double secs) {   // one step of breath b (0..1) from a tank of `left` s
    if (left <= 0 || b >= 1) return {b, left};
    double g = dt / secs;
    if (g > 1 - b) g = 1 - b;
    if (g * kBreathCost > left) g = left / kBreathCost;
    return {b + g, left - g * kBreathCost};
}
constexpr Fill fillFor(double b, double left, double t, double secs) { Fill f{b, left}; for (int i = 0; i < 60 * t; i++) f = fill(f.b, f.left, 1.0 / 60, secs); return f; }
constexpr bool nearly(double a, double b) { return a - b < 1e-6 && b - a < 1e-6; }
static_assert(nearly(fillFor(0.77, 2400, 3, kBreath).b, 1) && nearly(fillFor(0.77, 2400, 3, kBreath).left, 2400 - 0.23 * 30), "full in time, charged once");
static_assert(nearly(fillFor(0, 2400, 2.5, kBreath).b, 0.5), "visible: half a breath in 2.5 s");
static_assert(nearly(fillFor(0, 15, 9, kBreath).b, 0.5) && nearly(fillFor(0, 15, 9, kBreath).left, 0), "never more than the tank holds");
static_assert(nearly(fillFor(0.4, 2400, 9, 180).b, 0.45) && nearly(fill(0.4, 0, 1, 5).b, 0.4), "tank suit slow; an empty tank gives nothing");
static Ref heldCh; static uintptr_t heldSub; static float heldB = -1;
static void releaseHeld() {
    if (heldCh.o && heldB >= 0 && alive(heldCh) && gBreathOff > 0) {
        Tank* t = heldSub ? tankOf(heldSub) : nullptr;
        const bool suit = BT_SuitsRefillSeconds(heldCh.o) > 0;
        if (!suit && heldB < 1 && (!t || t->left > 0)) {   // left before it was full: the rest at once
            if (t) t->left = (std::max)(0.0, t->left - (1.0 - heldB) * kBreathCost);
            airSupply(heldCh.o);   // full
        }
        MT_LOG("sub oxygen: out of the seat -- breath %.0f%%%s, tank %.0f s", 100 * get<float>(heldCh.o + gBreathOff), suit ? " (tank suit)" : "", t ? t->left : -1.0);
    }
    heldCh = {}; heldSub = 0; heldB = -1;
}
static void tick(double dt) {
    static bool init;
    if (!init) {
        init = true;
        kMins = iniNum(INI, L"Boats", L"SubOxygenMinutes", 40); kRefill = (std::max)(1.0, iniNum(INI, L"Boats", L"SubOxygenRefillSeconds", 240));
        MT_LOG("sub oxygen: %s (%.0f person-minutes, a full refill in %.0f s at the surface)", kMins > 0 ? "a tank per sub, drained by its crew under water, refilled at the surface" : "off (SubOxygenMinutes=0): endless air in a sub", kMins, kRefill);
        subdash::oxygenOf = [](uintptr_t v) { return fractionOf(v); };
    }
    gAirOutSub = 0;
    const uintptr_t v = subdash::active && subdash::live(subdash::cur.veh) ? subdash::cur.veh.o : 0;
    if (!v || !swallow::isSub(v)) { releaseHeld(); return; }
    const uintptr_t p = swallow::pawn();
    uintptr_t ch = p;
    if (p == v) { const uintptr_t s = swallow::driverSeat(v); ch = s && swallow::oSeatChar >= 0 ? get<uintptr_t>(s + swallow::oSeatChar) : 0; }
    if (kMins <= 0) { if (ch) airSupply(ch); return; }   // the old behaviour
    if (ch != heldCh.o || v != heldSub) {   // seated (or another seat / sub): hold the breath it came in with
        releaseHeld();
        if (ch && gBreathOff > 0) { heldCh = Ref{get<int>(ch + L().obj_index, -1), ch}; heldSub = v; heldB = BT_SuitsRefillSeconds(ch) > 0 ? 1.f : get<float>(ch + gBreathOff);   // a tank suit keeps and refills its own tank (suits.hpp)
            MT_LOG("sub oxygen: seated -- breath %.0f%%, filling from the tank (%.0f s in it), a full one in %.0f s", 100 * heldB, tankOf(v)->left, (std::max)(kBreath, BT_SuitsRefillSeconds(ch))); }
    }
    Tank& t = *tankOf(v);
    const double cap = kMins * 60, depth = (sea::base - vec(v, fLoc).z - subdash::kZero) / 100;
    if (depth > 1) t.left -= dt * (std::max)(1, seated(v));
    else if (depth < 0.5) t.left += dt * cap / kRefill;
    if (ch && t.left > 0 && gBreathOff > 0 && heldB >= 0 && alive(heldCh)) {   // the player's own breath rises from the tank, then stays full
        const Fill f = fill(heldB, t.left, dt, (std::max)(kBreath, BT_SuitsRefillSeconds(ch)));
        heldB = (float)f.b; t.left = f.left;
        const float b = get<float>(ch + gBreathOff);
        if (b != heldB) wr(ch + gBreathOff, &heldB, 4);
    } else if (ch && gBreathOff > 0) heldB = get<float>(ch + gBreathOff);   // an empty tank: the game's drain runs, follow it
    t.left = (std::max)(0.0, (std::min)(cap, t.left));
    if (t.left <= 0) gAirOutSub = v;
    const int pct = (int)(100 * t.left / cap);
    const int mark = pct <= 0 ? 0 : pct <= 10 ? 10 : pct <= 25 ? 25 : pct <= 50 ? 50 : 100;
    if (mark != t.said) {
        t.said = mark;
        MT_LOG("sub oxygen: %s %d%%%s", objName(classOf(v)).c_str(), pct, mark == 0 ? " -- empty: the cabin breathes like the sea, surface now" : mark == 100 ? "" : " left");
    }
}
}  // namespace subair
// Strap probe (26 Nov 2026, the user: cars strapped on the ferry look like their brakes burn). The Sea plugin writes to
// no vehicle but the boats, so this only reads, with logging on, every 5 s: each wheel strapped to a boat, its car's
// handbrake and brake input, the wheel's spin (rad/s) and the boat's speed. A wheel that turns with the handbrake on is
// the game's own brake heat (the strap holds the wheel while the deck heaves); a still one points elsewhere.
static void strapProbe() {
    static uintptr_t cStrap = api->find_object("Class", "MTStrapComponent", "/Script/MotorTown");
    static uintptr_t fSpin = findFn("GetAngularVelocity", "MHWheelComponent");
    static int oWheel = cStrap ? off(cStrap, "Net_Wheel") : -1, oTarget = cStrap ? off(cStrap, "Net_TargetComponent") : -1;
    static int oHand = cVeh ? off(cVeh, "HandBrake") : -1;
    static double at;
    if (!cStrap || !fSpin || oWheel < 0 || oTarget < 0 || now_s - at < 5) return;
    at = now_s;
    int said = 0;
    for (int i = 0, n = api->num_objects(); i < n && said < 12; i++) {
        uintptr_t o = api->object(i);
        if (!o || classOf(o) != cStrap) continue;
        uintptr_t wheel = get<uintptr_t>(o + oWheel), target = get<uintptr_t>(o + oTarget);
        if (!wheel || !target) continue;
        uintptr_t car = outerOf(wheel), boat = outerOf(target);
        if (!car || !boat || !isBoatClass(classOf(boat))) continue;
        alignas(16) unsigned char b[16] = {0}; api->process_event(wheel, fSpin, b);
        double spin; memcpy(&spin, b, 8);
        Vec bv = vec(boat, fVel);
        MT_LOG("strap probe: %s wheel %s on %s -- spin %.2f rad/s, handbrake %.2f, brake %.2f, the boat at %.1f km/h",
               objName(classOf(car)).c_str(), objName(wheel).c_str(), objName(classOf(boat)).c_str(), spin,
               oHand >= 0 ? get<float>(car + oHand) : -1.f, oBrake >= 0 ? get<float>(car + oBrake) : -1.f,
               sqrt(bv.x * bv.x + bv.y * bv.y + bv.z * bv.z) * 0.036);
        said++;
    }
}
// 27 Nov 2026 round 7: what the plugin's own tick costs, every 10 s (the loaded container ship ran at 15-35 fps and the
// Loader only reports calls over 8 ms). One counter pair a tick.
static volatile LONG dupTicks;   // perf 25 Dec 2026: ticks that found their frame already ticked
// perf 25 Dec 2026: the worst ms of each part of the tick over the 10 s log window, to name what makes the 70-200 ms spikes
static const char* kSecName[] = {"10Hz", "feeds", "dash", "life", "swallow", "fish+anchor", "sail", "(treasure)", "(sea life)", "(ducks)"};   // in brackets: within 10Hz
static double secWorst[10], secSum[10];
struct Sect { int i; LARGE_INTEGER t0; Sect(int k) : i(k) { QueryPerformanceCounter(&t0); }
    ~Sect() { LARGE_INTEGER t1; QueryPerformanceCounter(&t1); const double ms = 1000.0 * (t1.QuadPart - t0.QuadPart) / hz.QuadPart; secSum[i] += ms; if (ms > secWorst[i]) secWorst[i] = ms; } };
struct TickClock {
    LARGE_INTEGER t0;
    TickClock() { QueryPerformanceCounter(&t0); }
    ~TickClock() {
        static double sum, worst, since; static int n;
        LARGE_INTEGER t1; QueryPerformanceCounter(&t1);
        double ms = 1000.0 * (t1.QuadPart - t0.QuadPart) / hz.QuadPart, now = (double)t1.QuadPart / hz.QuadPart;
        sum += ms; n++; if (ms > worst) worst = ms;
        if (since == 0) since = now;
        if (now - since >= 10) {
            char parts[400]; int k = 0; parts[0] = 0;
            for (int j = 0; j < 10; j++) { k += sprintf_s(parts + k, sizeof parts - k, " %s %.1f (%.1f/s)", kSecName[j], secWorst[j], secSum[j] / (now - since)); secWorst[j] = secSum[j] = 0; }
            MT_LOG("sea tick: %d tick(s) in %.0f s, %.2f ms each on average, worst %.1f ms, %zu boat(s) listed, %ld same-frame tick(s) skipped; worst ms by part (ms a second):%s", n, now - since, sum / n, worst, listed.size(), InterlockedExchange(&dupTicks, 0), parts);
            sum = worst = 0; n = 0; since = now;
        }
    }
};
static volatile DWORD gameTid;          // the game thread, as seen by the tick
static volatile LONGLONG queuedAtMs;    // when the pump last asked for a tick (GetTickCount64)
// Steer probe (27 Nov 2026, round 12 test: the steering wheel shakes on several boats). The plugin never writes the
// steer input, a wheel or the steering wheel (it only reads Steer for the rudder). [Boats] SteerProbe=1, off by default:
// for 10 s after the player takes a boat's driver seat, 10 times a second, it logs the steer input, the SteeringWheel
// component's relative rotation, and each wheel component's relative rotation and yaw against the hull -- which of them
// jitters while the input holds still says where the shake comes from.
static bool kSteerProbe = false;
static void steerProbe(uintptr_t pawn) {
    static uintptr_t was; static double from, at;
    static uintptr_t cWheel = api->find_object("Class", "MHWheelComponent", "/Script/MotorTown");
    static uintptr_t fCompRot = findFn("K2_GetComponentRotation", "SceneComponent");
    static int oSW = cVeh ? off(cVeh, "SteeringWheel") : -1, oMaxSW = cVeh ? off(cVeh, "MaxSteeringWheelAngleDegree") : -1;
    bool boat = pawn && api->is_a(classOf(pawn), cVeh) && isBoatClass(classOf(pawn));
    if (!boat) { was = 0; return; }
    if (pawn != was) { was = pawn; from = now_s; at = 0; MT_LOG("steer probe: driving %s, 10 s of samples (SteeringWheel +%x, MaxSteeringWheelAngleDegree %.1f)",
                                                          objName(classOf(pawn)).c_str(), oSW, oMaxSW >= 0 ? get<float>(pawn + oMaxSW) : -1.f); }
    if (now_s - from > 10 || now_s - at < 0.1 || oRelRot < 0) return;
    at = now_s;
    char b[1600];
    int k = snprintf(b, sizeof b, "steer probe +%.1f s: steer %.3f", now_s - from, get<float>(pawn + oSteer));
    uintptr_t sw = oSW >= 0 ? get<uintptr_t>(pawn + oSW) : 0;
    if (sw) { double r[3]; rd(sw + oRelRot, r, 24); k += snprintf(b + k, sizeof b - k, "; wheel mesh %s rel P%.2f Y%.2f R%.2f", objName(sw).c_str(), r[0], r[1], r[2]); }
    else k += snprintf(b + k, sizeof b - k, "; no SteeringWheel component");
    if (cWheel && fCompsByClass && fCompRot) {
        Vec vr = vec(pawn, fRot);
        CompsParm p = {cWheel, 0, 0, 0};
        api->process_event(pawn, fCompsByClass, &p);
        for (int i = 0; p.data && i < p.num && i < 6 && k < (int)sizeof b - 120; i++) {
            uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
            if (!c) continue;
            double r[3]; rd(c + oRelRot, r, 24);
            Vec wr = vec(c, fCompRot);
            k += snprintf(b + k, sizeof b - k, "; %s rel Y%.2f, yaw vs hull %.2f", objName(c).c_str(), r[1], wr.y - vr.y);
        }
    }
    MT_LOG("%s", b);
}
// r7 Buoys ride the waves (2 Dec 2026, the user: "on big waves they sit at the top"). The seabed's marker buoys are
// foliage instances of SM_SB_Buoy at a fixed height; the scan lists every instanced-mesh component carrying that mesh,
// and here each instance within [WaveZones] BuoyRange (1500 m) is moved to its rest height + the sea at its spot, tilted
// with the slope. Budget: [WaveZones] BuoyUpdates instance moves a second (400), shared round-robin. BuoyRide=0: off.
static bool kBuoyRide = true;
static bool kBuoyHide = true;   // 18 Dec 2026 (the user: the yellow marker buoys look glitchy, remove them): [WaveZones] BuoyHide
static double kBuoyRange = 150000, kBuoyBudget = 400;
static uintptr_t cIsm;
static int oIsmMesh = -1;
static std::vector<Ref> buoysSeen;   // the scan's list (under lock)
struct BuoyInst { Ref comp; int idx; double q[4], t[3], s[3]; };
static void buoysRide(Vec me, double dt) {
    static uintptr_t fCount = findFn("GetInstanceCount", "InstancedStaticMeshComponent"),
                     fGet = findFn("GetInstanceTransform", "InstancedStaticMeshComponent"),
                     fUpd = findFn("UpdateInstanceTransform", "InstancedStaticMeshComponent");
    static int cRet = fCount ? off(fCount, "ReturnValue") : -1,
               gIdx = fGet ? off(fGet, "InstanceIndex") : -1, gT = fGet ? off(fGet, "OutInstanceTransform") : -1, gWs = fGet ? off(fGet, "bWorldSpace") : -1,
               uIdx = fUpd ? off(fUpd, "InstanceIndex") : -1, uT = fUpd ? off(fUpd, "NewInstanceTransform") : -1, uWs = fUpd ? off(fUpd, "bWorldSpace") : -1,
               uDirty = fUpd ? off(fUpd, "bMarkRenderStateDirty") : -1, uTel = fUpd ? off(fUpd, "bTeleport") : -1;
    static bool told;
    if (!told) { told = true; MT_LOG("buoys: %s (count %d, get %d/%d, update %d/%d/%d)", kBuoyRide ? "ride the waves" : "off ([WaveZones] BuoyRide=0)", cRet, gIdx, gT, uIdx, uT, uTel); }
    if (!kBuoyRide || cRet < 0 || gIdx < 0 || gT < 0 || uIdx < 0 || uT < 0 || uTel < 0 || dedicatedServer()) return;
    static std::vector<BuoyInst> all;          // every buoy instance of the listed components, at rest
    static const Ref* from = nullptr;
    static size_t fromN = 0;
    std::vector<Ref> comps;
    bool changed = false;
    {   // r9: the tick already holds `lock` (the r8 crash: locking it again threw std::system_error, deadlock)
        if (buoysSeen.data() != from || buoysSeen.size() != fromN) { from = buoysSeen.data(); fromN = buoysSeen.size(); comps = buoysSeen; changed = true; }
    }
    if (changed) {                              // the list changed: read the rests of components not seen before
        std::vector<BuoyInst> next;
        for (const Ref& c : comps) {
            if (!alive(c)) continue;
            bool kept = false;                  // an instance already moved keeps the rest it was read at
            for (auto& b : all) if (b.comp.o == c.o && b.comp.idx == c.idx) { next.push_back(b); kept = true; }
            if (kept) continue;
            unsigned char cp[0x20] = {0};
            api->process_event(c.o, fCount, cp);
            const int n = *(int*)(cp + cRet);
            for (int i = 0; i < n && i < 64; i++) {
                alignas(16) unsigned char gp[0x100] = {0};
                *(int*)(gp + gIdx) = i;
                if (gWs >= 0) gp[gWs] = 1;
                api->process_event(c.o, fGet, gp);
                BuoyInst b{c, i};
                memcpy(b.q, gp + gT, 32); memcpy(b.t, gp + gT + 32, 24); memcpy(b.s, gp + gT + 64, 24);
                next.push_back(b);
            }
        }
        if (next.size() != all.size()) MT_LOG("buoys: %zu riding the waves (%zu component(s))", next.size(), comps.size());
        all.swap(next);
    }
    if (all.empty()) return;
    if (kBuoyHide) {   // every instance scaled to nothing, once per list (126 seabed buoys; the shards still carry them)
        static const void* hidFor = nullptr; static size_t hid = 0;
        if (hidFor != all.data() || hid > all.size()) { hidFor = all.data(); hid = 0; }
        for (; hid < all.size(); hid++) {
            BuoyInst& b = all[hid];
            if (!alive(b.comp)) continue;
            alignas(16) unsigned char up[0x100] = {0};
            const double z0[3] = {0, 0, 0}, t[3] = {b.t[0], b.t[1], b.t[2] - 100000};
            memcpy(up + uT, b.q, 32); memcpy(up + uT + 32, t, 24); memcpy(up + uT + 64, z0, 24);
            *(int*)(up + uIdx) = b.idx;
            if (uWs >= 0) up[uWs] = 1;
            if (uDirty >= 0) up[uDirty] = 1;
            up[uTel] = 1;
            api->process_event(b.comp.o, fUpd, up);
        }
        return;
    }
    static double credit = 0;
    static size_t at = 0;
    credit = (std::min)(credit + kBuoyBudget * dt, 64.0);
    const double r2 = kBuoyRange * kBuoyRange;
    for (size_t tries = 0; credit >= 1 && tries < all.size(); tries++) {
        BuoyInst& b = all[at++ % all.size()];
        if ((b.t[0] - me.x) * (b.t[0] - me.x) + (b.t[1] - me.y) * (b.t[1] - me.y) > r2 || !alive(b.comp)) continue;
        credit -= 1;
        double dx, dy;
        sea::slope(b.t[0], b.t[1], dx, dy);
        dx *= kWaveScale; dy *= kWaveScale;
        // the tilt that turns up onto the water's normal (-dx, -dy, 1), eased to 70%, then the rest rotation on top
        const double al = sqrt(dx * dx + dy * dy), ang = 0.7 * atan(al);
        double tq[4] = {0, 0, 0, 1};
        if (al > 1e-6) { const double sh = sin(ang / 2) / al; tq[0] = dy * sh; tq[1] = -dx * sh; tq[3] = cos(ang / 2); }
        const double* bq = b.q;
        alignas(16) unsigned char up[0x100] = {0};
        double q[4];
        q[3] = tq[3] * bq[3] - tq[0] * bq[0] - tq[1] * bq[1] - tq[2] * bq[2];
        q[0] = tq[3] * bq[0] + tq[0] * bq[3] + tq[1] * bq[2] - tq[2] * bq[1];
        q[1] = tq[3] * bq[1] - tq[0] * bq[2] + tq[1] * bq[3] + tq[2] * bq[0];
        q[2] = tq[3] * bq[2] + tq[0] * bq[1] - tq[1] * bq[0] + tq[2] * bq[3];
        const double t[3] = {b.t[0], b.t[1], b.t[2] + swell(b.t[0], b.t[1])};
        memcpy(up + uT, q, 32); memcpy(up + uT + 32, t, 24); memcpy(up + uT + 64, b.s, 24);
        *(int*)(up + uIdx) = b.idx;
        if (uWs >= 0) up[uWs] = 1;
        if (uDirty >= 0) up[uDirty] = 1;
        up[uTel] = 1;
        api->process_event(b.comp.o, fUpd, up);
    }
}
static void tick(void*) {
    gameTid = GetCurrentThreadId();
    if (inLate) { InterlockedExchange(&queued, 0); return; }   // drained inside the switch pass: the next one does the work
    TickClock clock;
    Busy busy(inTick);
    std::lock_guard<std::mutex> g(lock);
    InterlockedExchange(&queued, 0);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    dt = last.QuadPart ? (double)(now.QuadPart - last.QuadPart) / hz.QuadPart : 0;
    dt = dt > 0.05 ? 0.05 : dt;
    last = now;
    now_s = (double)now.QuadPart / hz.QuadPart;
    // 18 Dec 2026 sub2 (the user: under water the sub's camera and dashboard shake, "twerking"): this tick ran ~1.8 times a
    // frame at irregular points (13:05 log: 1,100-1,180 sea ticks per 10 s against 58-68 fps), so the impulses one physics
    // step received (force x the time since the last tick, summed over that frame's ticks) swung frame to frame. A dived sub
    // is held up by the plugin's lift alone (~its whole weight) against the engine's steady gravity: a +-0.5 g vertical
    // judder every frame, which the cockpit camera shows. So the physics runs once per game frame, dt = the frame's time.
    {
        static uintptr_t fFrame = findFn("GetFrameCount", "KismetSystemLibrary");
        static int oFrame = fFrame ? off(fFrame, "ReturnValue") : -1;
        static long long frameWas = -1;
        static LARGE_INTEGER frameAt{};
        if (fFrame && oFrame >= 0 && sysCDO) {
            unsigned char p[0x20] = {0};
            api->process_event(sysCDO, fFrame, p);
            long long fr; memcpy(&fr, p + oFrame, 8);
            // perf (25 Dec 2026): the pump asks every 8 ms, so at 60 fps ~1 tick in 3 was a second one in the same frame,
            // and everything per frame below (water feeds, depth dark, dashes, fishing, anchor, sea sound) ran twice. A
            // second tick in a frame now does nothing at all (the queued flag is already cleared, the next frame ticks).
            if (fr == frameWas) { InterlockedIncrement(&dupTicks); return; }
            else {
                const bool resumed = dt == 0;   // the first tick after the pump paused: no stale dt, as before
                dt = !resumed && frameAt.QuadPart && frameWas >= 0 ? (double)(now.QuadPart - frameAt.QuadPart) / hz.QuadPart : 0;
                // sub3 (the user: "sometimes too buoyant, sometimes not enough"): the engine integrates at most
                // MaxPhysicsDeltaTime of gravity a frame (DefaultEngine.ini 0.033333, no substepping). A slower frame got
                // up to 50 ms of our lift against 33 ms of its gravity: the sub shot up in every slow frame. So dt is the
                // physics time those frames really ran, 1/30 s a frame at most (several frames when ticks were missed).
                const long long frames = frameWas >= 0 && fr > frameWas ? fr - frameWas : 1;
                const double physMax = 0.033333 * (frames < 3 ? frames : 3);
                dt = dt > physMax ? physMax : dt;
                frameWas = fr; frameAt = now;
            }
        }
    }
    if (!coolingOff.empty()) coolingSweep();
    static uintptr_t wavesFor;
    if (alive(oceanRef) && wavesFor != oceanRef.o) {
        wavesFor = oceanRef.o;
        bool ok = sea::load(oceanRef.o);
        MT_LOG(ok ? "sea: following the game's %zu waves" : "sea: no wave list on the ocean (%zu): own swell", sea::list.size());
        if (ok) sea::logList();
        { double a = 0; for (auto& w : sea::list) a += w.a; oceanTrough = a; }
    }
    if (!sea::list.empty() && alive(oceanRef)) sea::update(oceanRef.o);
    if (alive(oceanRef) && sea::base == 0) {
        // the water that is drawn (the query answers the collision surface, which sits above the mesh)
        std::vector<int> m;
        { std::lock_guard<std::mutex> g(sea::meshLock); m = sea::foundMeshes; }
        for (int i : m) {
            uintptr_t o = api->object(i);
            if (!o) continue;
            double v[3] = {0, 0, 0};
            if (!sea::compLocation(o, v)) continue;
            uintptr_t outer = outerOf(o);
            bool ours = outer == oceanRef.o;  // the sea's own mesh, not the zone's or a lake's
            MT_LOG("sea: a water mesh at %.0f %.0f %.0f (its outer is %s%s)", v[0], v[1], v[2], objName(outer).c_str(),
                   ours ? ", the sea's own" : "");
            if (ours && sea::base == 0) sea::base = v[2];
        }
        // 22 Nov 2026: no session ever found that mesh (no "water mesh" line in any log), so sea::base stayed 0 and sea
        // life and the depth darkness, both gated on it, never ran at all. Fall back to the ocean's own flat query surface
        // (-22374 on Jeju), the level the boats and the swim already float on when the mesh is unknown.
        static double askedAt;
        if (sea::base == 0 && alive(ctxVeh) && fBodyComp && fSurface && oSurfOut >= 0 && (now_s - askedAt > 2 || now_s < askedAt)) {
            askedAt = now_s;
            uintptr_t bc = 0;
            api->process_event(oceanRef.o, fBodyComp, &bc);
            if (bc && api->is_a(classOf(bc), cWaterBodyComp)) {
                unsigned char p[0x80] = {0};
                Vec at = vec(ctxVeh.o, fLoc);
                memcpy(p, &at, sizeof at);
                if (oSurfIncl >= 0) p[oSurfIncl] = 0;
                api->process_event(bc, fSurface, p);
                Vec s; memcpy(&s, p + oSurfOut, sizeof s);
                if (s.z != 0) { sea::base = s.z; MT_LOG("sea: no drawn water mesh found; the sea level is the ocean's surface, %.0f", s.z); }
            }
        }
    }
    if (LONG hk = InterlockedExchange(&hotkey, 0)) {
        // The test keys are off unless the ini asks for them (the user, 2026-11-17: "for the time being you can
        // remove the feature ... defaulting the debug to 0, and if manually set to 1, then you can use the keybinds").
        if (!kDebugKeys) hk = 0;
        struct { uintptr_t ctx; int i; uintptr_t ret; } p = {alive(ctxVeh) ? ctxVeh.o : 0, 0, 0};
        if (p.ctx) api->process_event(gameplayCDO, fPawn, &p);
        bool inVeh = p.ret && api->is_a(classOf(p.ret), cVeh);
        if ((hk == 4 || hk == 5) && inVeh) {
            Tune T = tuneFor(classOf(p.ret));
            double b = ballastOf(p.ret) + (hk == 4 ? -0.05 : 0.05), lo = ballastMin(T.buoy);
            b = b < lo ? lo : b > 1 ? 1 : b;
            ballast[p.ret] = b;
            MT_LOG("ballast %s: lift %.0f%%, floats with %.0f%% under", objName(classOf(p.ret)).c_str(), 100 * b, 100 / (T.buoy * b));
            return;
        }
        if ((hk == 2 || hk == 3) && inVeh) { launch(p.ret, hk == 2); return; }
        if (hk == 3 && p.ret) {  // on foot: the next summon goes to the nearest launch point, whatever the vehicle
            armedUntil = GetTickCount() + 60000;
            MT_LOG("summon armed: the next vehicle you summon in 60 s goes to the nearest launch point");
            return;
        }
        // The plain Ctrl+F8 "boat mode" toggle is gone (the user, 2026-11-13: boats must not have any toggle for
        // floating). A boat always floats; Ctrl+Shift/Alt+F8 (launch point) above stay.
    }
    refreshPlayers();
    static double pawnAt;
    { Sect sc(0);
    if (fPawn && alive(ctxVeh) && (now_s - pawnAt >= 0.1 || now_s < pawnAt)) {  // player-side checks: 10 a second
        pawnAt = now_s;
        struct { uintptr_t ctx; int i; uintptr_t ret; } pp = {ctxVeh.o, 0, 0};
        api->process_event(gameplayCDO, fPawn, &pp);
        const bool ded = dedicatedServer();
        if (ded) pp.ret = 0;                     // "player 0" is a guest there: nobody sits at this machine
        traffic::notePlayer(pp.ret, ded ? 0 : ctxVeh.o);   // the water traffic crosses in front of the player
        if (kInteractProbe) probeInteract(pp.ret);
        probeSeats(pp.ret);
        if (pp.ret && kBodyDiag) bodydiag::tick(pp.ret, listed, treasureSeen);
        static bool restored;
        if (!restored) { restored = true; restoreHeldAssists(); }
        uintptr_t pc = pp.ret;
        gLocalPawn = pc;
        seatedOffFlatWater();
        holdAssists(pc && api->is_a(classOf(pc), cVeh) && (isBoatClass(classOf(pc)) || marked.count(pc)));
        // boats5 (the user: "the problem is the FIRST spawn, not teleports"): a boat summoned or bought is a new actor, and
        // the plugin only met it at the scan thread's next walk -- 20 Dec 01:22:23 the player sat in a speedboat lying 30 m
        // down on the seabed under the garage, 01:22:26 it was listed and put back on the water. A re-summon moves an actor
        // already listed, so it was fine. The boat the player is in is listed at once (the walk keeps it).
        if (pc && api->is_a(classOf(pc), cVeh) && isBoatClass(classOf(pc))
            && std::none_of(listed.begin(), listed.end(), [&](const Ref& r) { return r.o == pc; }))
            listed.push_back({get<int>(pc + L().obj_index, -1), pc});
        if (kSteerProbe && loggingOn()) steerProbe(pc);
        // the fishing grounds: the fish swim in when the boat arrives
        if (kFishCount && alive(ctxVeh)) {
            Vec at = vec(ctxVeh.o, fLoc);
            double d = sqrt((at.x - kFishX) * (at.x - kFishX) + (at.y - kFishY) * (at.y - kFishY));
            // far away: the grounds are in another world now, so the next visit gets its own fish
            if (d > 2000000) fishSpawned = false;
            else if (!fishSpawned && d < 8000) spawnFish();
        }
        if (fCamMgr && !ded) {
            struct { uintptr_t ctx; int i; uintptr_t ret; } cm = {ctxVeh.o, 0, 0};
            api->process_event(gameplayCDO, fCamMgr, &cm);
            if (cm.ret) camMgr = Ref{get<int>(cm.ret + L().obj_index, -1), cm.ret};   // none: the last one, while it lives
        }
        if (alive(ctxVeh) && lifeActive) lifeThreats(pc, pc ? vec(pc, fLoc) : vec(ctxVeh.o, fLoc));
        preload();
        if (alive(ctxVeh)) { static double lifeAt; bool lifeNow = false; if (now_s - lifeAt > 2 || now_s < lifeAt) { lifeAt = now_s; lifeNow = true; Vec me = pc ? vec(pc, fLoc) : vec(ctxVeh.o, fLoc); { Sect sl(8); seaLife(pc, me); } } else { static double stAt; if (now_s - stAt > 0.25 || now_s < stAt) { stAt = now_s; Sect st(7); settleTreasure(pc ? vec(pc, fLoc) : vec(ctxVeh.o, fLoc)); } } charSplashes(pc); { static double duAt; const double ddt = now_s - duAt; duAt = now_s; try { Sect du(9); ducksTick(pc, pc ? vec(pc, fLoc) : vec(ctxVeh.o, fLoc), ddt > 0 && ddt < 0.25 ? ddt : 0.016); } catch (const std::exception& x) { ducksOff(x.what()); } catch (...) { ducksOff("unknown"); } } { static double buAt; const double bdt = now_s - buAt; if (bdt > 0.05 || bdt < 0) { buAt = now_s; try { buoysRide(pc ? vec(pc, fLoc) : vec(ctxVeh.o, fLoc), bdt > 0 && bdt < 1 ? bdt : 0.05); } catch (const std::exception& x) { kBuoyRide = false; MT_LOG("buoys: off, an error (%s)", x.what()); } catch (...) { kBuoyRide = false; MT_LOG("buoys: off, an error"); } } } static double spAt; if (!lifeNow && (now_s - spAt > 0.5 || now_s < spAt || tickGridsBusy())) {   /* perf 25 Dec: 2 passes a second once settled (each ~0.8 ms; the range is hundreds of metres) */ spAt = now_s; LARGE_INTEGER q; QueryPerformanceCounter(&q); tickPassEnd = q.QuadPart + hz.QuadPart * 7 / 10000; Sect st(7); tickGrids(kSpawnerFlips);   /* perf4: 0.7 ms a pass (was 1.5) */ } if (kStrapProbe && loggingOn()) strapProbe(); }
    }
    }
    // every frame, not ten a second: a day cycle that sets the sun each frame would otherwise win 5 frames in 6
    {   // always called: a lost camera, sea or light list must still hand the lights back
        Sect sc(1);
        bool see = fCamLoc && alive(camMgr) && alive(oceanRef);
        Vec eye = see ? vec(camMgr.o, fCamLoc) : Vec{};
        subdash::camOk = fCamLoc && alive(camMgr);   // 24 Dec: the dashes are drawn for whoever sees them
        if (subdash::camOk) { const Vec ce = see ? eye : vec(camMgr.o, fCamLoc); subdash::camEye[0] = ce.x; subdash::camEye[1] = ce.y; subdash::camEye[2] = ce.z; }
        depthDark(see && !sea::dryColumn(eye.x, eye.y, eye.z, 3) && !swallow::inGut() ? &eye : nullptr);   // r4: the open cockpit over the boxes too   // a dry hull or the swallow's gut: no depth darkness
        waterPick(see ? &eye : nullptr, listed);
        waterFeedFallback();
        waveZonesFeed();
        waveLevelsFeed();
        seaBoundsFeed();
        farsea::tick(see ? &eye : nullptr);
        gerstnerTimeFeed();
        camPushOut();
        dryEyeView();
        eyeSeaFeed();
        seasound::frame(see ? &eye : nullptr);
    }
    {   // 18 Dec 2026 sub2: the radar draws every vessel as its hull outline (sub_dash.hpp); 24 Dec: always, the list is
        // also who the dashes may be seen on
        static double hullAt = -1;
        if (now_s - hullAt >= 0.1 || now_s < hullAt) {
            hullAt = now_s;
            subdash::hulls.clear();
            for (auto& r : listed) {
                if (!alive(r)) continue;
                const Tune T = tuneFor(classOf(r.o));
                if (!T.hull) continue;
                const Vec o = vec(r.o, fLoc), f = vec(r.o, fFwd), rt = vec(r.o, fRight);
                const Vec c = (T.lo + T.hi) * 0.5, e = (T.hi + T.lo * -1) * 0.5, w = o + f * c.x + rt * c.y;
                subdash::hulls.push_back({r.o, w.x, w.y, atan2(f.y, f.x), fabs(e.x), fabs(e.y)});
            }
        }
    }
    { Sect sc(2); subdash::frame(alive(ctxVeh) ? ctxVeh.o : 0, sea::base, now_s); }
    if (dt > 0 && lifeActive && alive(ctxVeh)) { Sect sc(3); seaMove(fCamLoc && alive(camMgr) ? vec(camMgr.o, fCamLoc) : vec(ctxVeh.o, fLoc)); }
    if (dt > 0 && alive(ctxVeh) && sea::base != 0) { Sect sc(4); swallow::tick(); }
    if (dt > 0 && alive(ctxVeh)) subair::tick(dt);
    {   // 23 Dec: what the swim-surface hook did, once a minute while it did anything
        static double wsAt;
        if (now_s - wsAt > 60 || now_s < wsAt) {
            wsAt = now_s;
            const LONG a = InterlockedExchange(&wsSwap, 0), b = InterlockedExchange(&wsCrest, 0), c = InterlockedExchange(&wsDry, 0), g = InterlockedExchange(&wsGut, 0), o = InterlockedExchange(&wsOver, 0);
            if (a || b || c || g) MT_LOG("swim surface: %ld answers moved onto the drawn sea, %ld swimmers held in a crest, %ld dry-hull swims refused, %ld gut answers (water), %ld cut to the water (the follower stood over it; lead %.2f s) (last minute)", a, b, c, g, o, kSwimLead);
        }
    }
    { Sect sc(5); fishing::tick(); anchor::tick(); fishing::leverSync(); helm::tick(); aboard::tick(); netTick(); }
    if (InterlockedExchange(&netWant, 0)) deployNet();
    if (InterlockedExchange(&haulWant, 0)) haulNet();
    serverTestSpawn();
    if (dt <= 0) return;
    // r5 (multiplayer audit): the waves, zones, levels and wakes all run on the SERVER's world time. Read every tick
    // whenever a world is there (not only with boats listed); a tick that cannot read it carries on from the last read
    // plus the local time since, so a client never falls back to its own clock and jumps.
    {
        static double lastServer = -1, lastAt = 0;
        bool got = false;
        if (alive(ctxVeh)) {
            static uintptr_t fGS = findFn("GetGameState", "GameplayStatics"), fServer = findFn("GetServerWorldTimeSeconds", "GameStateBase");
            struct { uintptr_t ctx, ret; } q = {ctxVeh.o, 0};
            if (fGS && fServer) api->process_event(gameplayCDO, fGS, &q);
            if (q.ret) {
                double st = 0;
                api->process_event(q.ret, fServer, &st);
                if (st > 0 && st < 1e9) { netNow = st; lastServer = st; lastAt = now_s; got = true; }
            }
        }
        if (!got) netNow = lastServer >= 0 ? lastServer + (now_s - lastAt) : now_s;
        static bool said;
        if (!got && !said && lastServer < 0) { said = true; MT_LOG("clock: no server time yet -- the local clock until the game state answers"); }
    }
    sea::zoneClock = netNow;   // the wave zones run on the server clock (sea_waves.hpp)
    if (sea::gerstnerServer) { sea::t = netNow; sea::clock = "server"; }   // r6: and the ocean's own waves, when the material does
    spraysTick();
    blockShipPushes();   // r15f
    Sect scSail(6);
    for (auto& r : listed) if (alive(r)) sail(r.o);
    for (auto it = marked.begin(); it != marked.end();) {
        if (!alive({it->second, it->first})) { it = marked.erase(it); continue; }  // gone
        sail(it->first); ++it;
    }
    tow::frame();
    traffic::frame();
}

// Stall probe (27 Nov 2026 round 7, the Parts-menu "leak"): at 16:18:30 every game-thread plugin stopped logging while
// the Loader's own thread saw private memory go 12.6 -> 18.7 -> 34.6 -> 42.8 GB in 20 s with the live object count frozen
// -- the game thread stuck in a loop that allocates. When a tick the pump asked for is not run for 3 s, this samples the
// game thread's call stack (suspended for the walk only, nothing logged or allocated meanwhile) once a second, up to 8
// times per stall, as module+offset frames: the frames that repeat are the loop. [Boats] StallProbe=0 turns it off; it
// costs nothing while the game runs (a thread that wakes twice a second and reads two numbers).
// shortcut: a loading screen also stalls the game thread for seconds and gets sampled too; remove once the loop is named.
static bool kStallProbe = true;
static std::string modOff(uintptr_t pc) {
    HMODULE m = nullptr;
    char b[300];
    if (!pc || !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)pc, &m) || !m) {
        sprintf_s(b, "%llx", (unsigned long long)pc); return b;
    }
    char file[MAX_PATH] = {0};
    GetModuleFileNameA(m, file, MAX_PATH);
    const char* base = strrchr(file, '\\');
    sprintf_s(b, "%s+%llx", base ? base + 1 : file, (unsigned long long)(pc - (uintptr_t)m));
    return b;
}
// the walk itself, under SEH: a frame without unwind data or a torn stack must not take the game down with the probe
// (the Performance hitch profiler's walk faulted the same way, 28 Nov)
static int walkFrozen(CONTEXT& c, uintptr_t (&pcs)[24]) {
    int n = 0;
    __try {
        for (; n < 24 && c.Rip; n++) {
            pcs[n] = c.Rip;
            DWORD64 img = 0;
            PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &img, nullptr);
            if (!f) { c.Rip = *(DWORD64*)c.Rsp; c.Rsp += 8; continue; }   // a leaf: the return address is on top
            void* hd = nullptr; DWORD64 fr = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, img, c.Rip, f, &c, &hd, &fr, nullptr);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return n;
}
static void sampleGameThread(int k, LONGLONG stuckMs) {
    DWORD tid = gameTid;
    if (!tid) return;
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
    if (!th) return;
    uintptr_t pcs[24] = {0};
    int n = 0;
    if (SuspendThread(th) != (DWORD)-1) {
        CONTEXT c = {};
        c.ContextFlags = CONTEXT_FULL;
        if (GetThreadContext(th, &c)) n = walkFrozen(c, pcs);   // a plain x64 unwind on the frozen thread: no allocation, no lock of ours
        ResumeThread(th);
    }
    CloseHandle(th);
    PROCESS_MEMORY_COUNTERS_EX pm = {}; pm.cb = sizeof pm;
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm);
    std::string line;
    for (int i = 0; i < n; i++) line += (i ? " < " : "") + modOff(pcs[i]);
    MT_LOG("stall probe %d: the game thread has not run a tick for %.1f s, %.2f GB private; stack: %s", k, stuckMs / 1000.0,
           pm.PrivateUsage / 1073741824.0, line.empty() ? "(not read)" : line.c_str());
}
static DWORD WINAPI stallWatch(LPVOID) {
    int samples = 0; LONGLONG lastAt = 0, stallOf = 0;
    for (;;) {
        if (api->stopping()) return 0;
        Sleep(500);
        LONGLONG at = queuedAtMs, now = (LONGLONG)GetTickCount64();
        bool stuck = InterlockedCompareExchange(&queued, 0, 0) == 1 && at && now - at > 3000;
        if (!stuck) { samples = 0; continue; }
        if (stallOf != at) { stallOf = at; samples = 0; }
        if (samples >= 8 || now - lastAt < 1000) continue;
        lastAt = now;
        sampleGameThread(++samples, now - at);
    }
}
static DWORD WINAPI pump(LPVOID) {
    for (;;) {
        if (api->stopping()) return 0;   // the game is closing: this thread ends with it
        bool any;
        { std::lock_guard<std::mutex> g(lock); any = !listed.empty() || !marked.empty() || hotkey || !dimmed.empty() || (kWaterDark && alive(oceanRef)) || traffic::wanted(); }   // dimmed: never stop before the hand-back
        if (any && api->game_thread_ready() && !InterlockedCompareExchange(&queued, 1, 0)) {
            queuedAtMs = (LONGLONG)GetTickCount64();
            api->run_on_game_thread(tick, nullptr);
        }
        else if (!any) last.QuadPart = 0;  // no stale dt when the first boat appears
        Sleep(any ? 8 : 100);
    }
}

static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    sea::declareSea();  // sea.ini: the wave set the mod wants (empty = the game's own)
    cVeh = api->find_object("Class", "MTVehicle", "/Script/MotorTown");
    fLoc = api->find_object("Function", "K2_GetActorLocation", "Actor");
    fFwd = api->find_object("Function", "GetActorForwardVector", "Actor");
    fRight = api->find_object("Function", "GetActorRightVector", "Actor");
    fUp = api->find_object("Function", "GetActorUpVector", "Actor");
    fVel = api->find_object("Function", "GetVelocity", "Actor");
    fRoot = api->find_object("Function", "K2_GetRootComponent", "Actor");
    fMass = api->find_object("Function", "GetMass", "PrimitiveComponent");
    fImpulse = api->find_object("Function", "AddImpulseAtLocation", "PrimitiveComponent");
    fAngImp = api->find_object("Function", "AddAngularImpulseInRadians", "PrimitiveComponent");
    fAngVel = api->find_object("Function", "GetPhysicsAngularVelocityInRadians", "PrimitiveComponent");
    fWake = api->find_object("Function", "WakeAllRigidBodies", "PrimitiveComponent");
    fIsSim = api->find_object("Function", "IsSimulatingPhysics", "SceneComponent");
    fBodyComp = api->find_object("Function", "GetWaterBodyComponent", "WaterBody");
    fSurface = api->find_object("Function", "GetWaterSurfaceInfoAtLocation", "WaterBodyComponent");
    fBounds = api->find_object("Function", "GetActorBounds", "Actor");
    fCompBounds = api->find_object("Function", "GetComponentBounds", "KismetSystemLibrary");
    sysCDO = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    fTeleport = api->find_object("Function", "K2_TeleportTo", "Actor");
    fRot = api->find_object("Function", "K2_GetActorRotation", "Actor");
    fSetVel = api->find_object("Function", "SetPhysicsLinearVelocity", "PrimitiveComponent");
    if (fBounds) { oBOrg = off(fBounds, "Origin"); oBExt = off(fBounds, "BoxExtent"); }
    cWaterBody = api->find_object("Class", "WaterBody", "/Script/Water");
    cOcean = api->find_object("Class", "WaterBodyOcean", "/Script/Water");
    cWaterBodyComp = api->find_object("Class", "WaterBodyComponent", "/Script/Water");
    cPrim = api->find_object("Class", "PrimitiveComponent", "/Script/Engine");
    fPawn = api->find_object("Function", "GetPlayerPawn", "GameplayStatics");
    gameplayCDO = api->find_object("GameplayStatics", "Default__GameplayStatics", "/Script/Engine");
    if (cVeh) { oClutch = off(cVeh, "Clutch"); oWater = off(cVeh, "WaterBodies"); oThrottle = off(cVeh, "Throttle"); oBrake = off(cVeh, "Brake"); oSteer = off(cVeh, "Steer"); }
    if (cCargoSpace) oCargoSize = off(cCargoSpace, "CargoSpaceSize");
    if (fImpulse) oImpLoc = off(fImpulse, "Location");
    if (cVeh) {
        uintptr_t cT = api->find_object("Class", "MHTransmissionComponent", "/Script/MotorTown");
        uintptr_t sP = api->find_object("ScriptStruct", "MHTransmissionProperty", "/Script/MotorTown");
        oTrans = off(cVeh, "TransmissionComponent");
        if (cT && sP) { oGear = off(cT, "CurrentGear"); int tp = off(cT, "TransmissionProperty"), g = off(sP, "Gears"); oGears = tp >= 0 && g >= 0 ? tp + g : -1; }
        if (oTrans < 0 || oGear < 0 || oGears < 0) MT_LOG("gearbox fields not found: throttle always drives forwards");
        uintptr_t cE = api->find_object("Class", "MTEngineComponent", "/Script/MotorTown");
        uintptr_t sEP = api->find_object("ScriptStruct", "MTEngineProperty", "/Script/MotorTown");
        fGetRPM = api->find_object("Function", "GetRPM", "MTEngineComponent");
        fGetEP = api->find_object("Function", "GetEngineProperty", "MTEngineComponent");
        oEngComp = off(cVeh, "EngineComponent");
        if (fGetRPM) oRpmRet = off(fGetRPM, "ReturnValue");
        if (fGetEP) oEPRet = off(fGetEP, "ReturnValue");
        if (sEP) oMaxRpm = off(sEP, "MaxRPM");
        if (sEP) oStarterRpm = off(sEP, "StarterRPM");
        if (!cE || oEngComp < 0 || oRpmRet < 0 || oEPRet < 0 || oMaxRpm < 0) MT_LOG("engine revs not readable: thrust follows the throttle");
        fIgnition = api->find_object("Function", "IsIgnitionOn", "MTEngineComponent");
        if (fIgnition) oIgnRet = off(fIgnition, "ReturnValue");
        fToggleLights = api->find_object("Function", "ToggleLightComponents", "MTBlueprintLibrary");
        fFuelRatio = api->find_object("Function", "GetFuelRatio", "MTVehicle");
        if (uintptr_t sState = api->find_object("ScriptStruct", "MTVehicleState", "/Script/MotorTown")) {
            int a = off(cVeh, "NetLC_VehicleState"), b = off(sState, "Fuel");
            if (a >= 0 && b >= 0) oTankFuel = a + b;
            int c = off(sState, "OdoMeterKm");
            if (a >= 0 && c >= 0) oOdo = a + c;
            if (oOdo < 0) MT_LOG("odometer: OdoMeterKm not found, boats clock no distance");
        }
        MT_LOG("sub battery: %s (+%x; 1408 on build 1146)", oTankFuel >= 0 && fFuelRatio ? "ready" : "off, MTVehicle's tank was not found", oTankFuel);
        blCDO = api->find_object("MTBlueprintLibrary", "Default__MTBlueprintLibrary", "/Script/MotorTown");
        lightsFollow = iniInt(INI, L"Boats", L"LightsFollowEngine", 1) != 0;
        if (lightsFollow && (!fIgnition || !fToggleLights || !blCDO)) MT_LOG("lights cannot follow the engine: functions not found");
        oNetParts = off(cVeh, "Net_Parts");
        uintptr_t sPS = api->find_object("ScriptStruct", "MTVehiclePhysicsSettings", "/Script/MotorTown");
        int ps = off(cVeh, "PhysicsSettings"), tm = sPS ? off(sPS, "TCSMinWheelSpeed") : -1;
        oTcsMin = ps >= 0 && tm >= 0 ? ps + tm : -1;
        if (oTcsMin < 0) MT_LOG("TCSMinWheelSpeed not found: traction control stays on");
        fGetThr = api->find_object("Function", "GetThrottle", "MTEngineComponent");
        fSetThr = api->find_object("Function", "SetThrottle", "MTEngineComponent");
        kIdleShare = iniNum(INI, L"Boats", L"IdleShare", 0.3);
        kBuoyScale = iniNum(INI, L"Boats", L"BuoyancyScale", 0.765);  // 2026-11-12: -15%, then "10% less" again
        kFullRev = iniNum(INI, L"Boats", L"FullRevShare", 0.65);
        // 0.95 of critical: the hull follows the water instead of ringing on it (the user, 2026-11-15: "these lighter
        // ships jump up and down so much easier"). A light hull rings faster, so it showed most.
        kDampRatio = iniNum(INI, L"Boats", L"DampRatio", 0.95);
        fGetCom = api->find_object("Function", "GetCenterOfMass", "PrimitiveComponent");
        fSetCom = api->find_object("Function", "SetCenterOfMass", "PrimitiveComponent");
        if (uintptr_t sBI = api->find_object("ScriptStruct", "BodyInstance", "/Script/Engine")) {
            oBodyInst = off(cPrim, "BodyInstance");
            oNudge = off(sBI, "COMNudge");
        }
        if (fGetCom) pComRet = off(fGetCom, "ReturnValue");
        if (fSetCom) pSetOff = off(fSetCom, "CenterOfMassOffset");
        if (!fGetCom || !fSetCom || oBodyInst < 0 || oNudge < 0 || pComRet < 0 || pSetOff < 0) MT_LOG("centre of mass fix off: functions or fields not found");
        cSceneComp = api->find_object("Class", "SceneComponent", "/Script/Engine");
        oSeller = off(cVeh, "SellerComponent"); oRental = off(cVeh, "RentalComponent"); oOwnSet = off(cVeh, "Net_VehicleOwnerSetting");
        oMoveOwner = off(cVeh, "Net_MovementOwnerPC");
        fHasAuth = api->find_object("Function", "HasAuthority", "Actor");
        fIsLocalCtrl = api->find_object("Function", "IsLocalController", "Controller");
        cPlayerCtrl = api->find_object("Class", "PlayerController", "/Script/Engine");
        if (oMoveOwner < 0 || !fHasAuth || !fIsLocalCtrl) MT_LOG("multiplayer guard partly off: Net_MovementOwnerPC %d, HasAuthority %d, IsLocalController %d", oMoveOwner, !!fHasAuth, !!fIsLocalCtrl);
        oOwnPS = off(cVeh, "Net_OwnerPlayerState"); oOwnChar = off(cVeh, "Net_OwnerCharacterId"); oOwnCo = off(cVeh, "Net_OwnerCompanyGuid");
        fSetVis = api->find_object("Function", "SetVisibility", "SceneComponent");
        kBeaconPeriod = iniNum(INI, L"Boats", L"BeaconPeriod", 1.0);
        fCompsByClass = api->find_object("Function", "K2_GetComponentsByClass", "Actor");
        findGameFree();
        fCompLoc = api->find_object("Function", "K2_GetComponentLocation", "SceneComponent");
        fAttachParent = api->find_object("Function", "GetAttachParent", "SceneComponent");
        cCharacter = api->find_object("Class", "MTCharacter", "/Script/MotorTown");
        cIsm = api->find_object("Class", "InstancedStaticMeshComponent", "/Script/Engine");
        if (uintptr_t cSmc = api->find_object("Class", "StaticMeshComponent", "/Script/Engine")) oIsmMesh = off(cSmc, "StaticMesh");
        kBuoyRide = iniInt(INI, L"WaveZones", L"BuoyRide", 1) != 0;
        kBuoyHide = iniInt(INI, L"WaveZones", L"BuoyHide", 1) != 0;
        kBuoyRange = 100 * iniNum(INI, L"WaveZones", L"BuoyRange", 1500);
        kBuoyBudget = iniNum(INI, L"WaveZones", L"BuoyUpdates", 400);
        cInteractable = api->find_object("Class", "MTInteractableComponent", "/Script/MotorTown");
        if (cCharacter) oIxTarget = off(cCharacter, "LC_InteractionTarget");
        if (uintptr_t st = api->find_object("ScriptStruct", "MTCharacterInteractionTarget", "/Script/MotorTown")) oIxList = off(st, "Interactables");
        if (cInteractable) oIxInteractor = off(cInteractable, "LC_Interactor");
        oVehCands = off(cVeh, "LC_InteractionCandidates");
        if (uintptr_t st = api->find_object("ScriptStruct", "MTInteractionCandidate", "/Script/MotorTown")) { int sz = get<int>(st + L().struct_child_props + 8); if (sz > 0) candStride = sz; }
        kInteractProbe = iniInt(INI, L"Boats", L"InteractProbe", 0) != 0;  // a diagnostic: off unless asked for
        kStrapProbe = iniInt(INI, L"Boats", L"StrapProbe", 0) != 0;   // round 7: off unless asked for
        kStatusLog = iniInt(INI, L"Boats", L"StatusLog", 0) != 0;
        kEngDiag = iniInt(INI, L"Boats", L"EngineDiag", 0) != 0;   // r15b: off by default (a diagnostic)
        kAwakeM = iniNum(INI, L"Boats", L"AwakeMeters", 1500);   // r15c: owned boats within this of a player keep their physics
        kPushMaxT = iniNum(INI, L"Boats", L"PushMaxTonnes", 10);   // r15f
        kGovShare = iniNum(INI, L"Boats", L"Governor", 0.94); kGovBand = iniNum(INI, L"Boats", L"GovernorBand", 0.10);   // r15h
        kSeaBoundsPad = iniNum(INI, L"Boats", L"SeaBoundsPad", -1);   // water2: cm over the flat sea the water mesh bounds reach
        farsea::on = iniInt(INI, L"Boats", L"FarSea", 1) != 0;
        kUnderwaterGap = iniInt(INI, L"Boats", L"UnderwaterGap", 1) != 0;
        kEyeSnap = iniNum(INI, L"Boats", L"WaterlineSnap", 40);   // water3: no waterline across the view; above: lifted sea, the underwater look in the top layer
        kShipAwakeM = iniNum(INI, L"Boats", L"ShipAwakeMeters", 5000);   // r15d: ships (hull >= 40 m) out to this
        kDrawPerM = iniNum(INI, L"Boats", L"DrawPerMeter", 60); kDrawMinM = iniNum(INI, L"Boats", L"DrawMinMeters", 800); kDrawMaxM = iniNum(INI, L"Boats", L"DrawMaxMeters", 8000);
        kSteerProbe = iniInt(INI, L"Boats", L"SteerProbe", 0) != 0;   // a diagnostic: off unless asked for
        kOwnWheel = iniInt(INI, L"Boats", L"OwnSteeringWheel", 0) != 0;
        kPropulsion = iniInt(INI, L"Boats", L"Propulsion", 1) != 0;
        kWake = iniInt(INI, L"Boats", L"Wake", 1) != 0;
        if (!kPropulsion || !kWake) MT_LOG("native handover: propulsion %s, wake %s", kPropulsion ? "ours" : "OFF (game's)", kWake ? "ours" : "OFF (game's)");
        readWaveZones();
        readWaveLevels();
        kBodyDiag = iniInt(INI, L"Boats", L"BodyDiag", 0) != 0;    // 25 Nov: the crash-hunt diagnostic is OFF by default (it walked every spawner)
        kFarSleepM = iniNum(INI, L"Boats", L"FarSleepMeters", 500);
        kNearM = iniNum(INI, L"Boats", L"NearMeters", 500);
        fGetPC = api->find_object("Function", "GetPlayerController", "GameplayStatics");
        if (uintptr_t cC = api->find_object("Class", "Controller", "/Script/Engine")) oCtrlPawn = off(cC, "Pawn");
        fSleepBody = api->find_object("Function", "PutRigidBodyToSleep", "PrimitiveComponent");
        fBodyAwake = api->find_object("Function", "IsAnyRigidBodyAwake", "PrimitiveComponent");
        kIdleCreep = iniNum(INI, L"Boats", L"IdleCreep", 0.25);   // r2: no longer pushes (no pedal, no thrust); kept for the ini
        kKeySteer = iniInt(INI, L"Boats", L"KeySteer", 1) != 0;
        kKeepAlive = iniInt(INI, L"Boats", L"EngineKeepAlive", 1) != 0;
        kHideFlatWater = iniInt(INI, L"Boats", L"HideFlatWater", 1) != 0;
        kClutchSlip = iniInt(INI, L"Boats", L"ClutchSlip", 0) != 0;
        kFreeEngine = iniInt(INI, L"Boats", L"FreeEngine", 1) != 0;   // r15: on -- the clutch detour (hookEngineClutch) frees the engine
        kNoBoatStall = iniInt(INI, L"Boats", L"NoBoatStall", 1) != 0;
        kLiftGain = (std::max)(0.0, iniNum(INI, L"Boats", L"WakeLiftGain", 1.4));
        kOceanIgnoresVehicles = iniInt(INI, L"Boats", L"OceanIgnoresVehicles", 1) != 0;
        kSeatDry = iniInt(INI, L"Boats", L"SeatDryVolume", 1) != 0;
        kRingGain = iniNum(INI, L"Boats", L"ImpactRing", 1);
        kSeatExitFix = iniInt(INI, L"Boats", L"SeatExitFix", 1) != 0;
        kTestSpawn = iniGet(INI, L"Boats", L"ServerTestSpawn");
        kCannonProbe = iniInt(INI, L"Boats", L"CannonProbe", 0) != 0;
        fSocketLoc = api->find_object("Function", "GetSocketLocation", "SceneComponent");
        fCompFwd = api->find_object("Function", "GetForwardVector", "SceneComponent");
        if (fSocketLoc) { pSockName = off(fSocketLoc, "InSocketName"); pSockRet = off(fSocketLoc, "ReturnValue"); }
        fCollEnabled = api->find_object("Function", "GetCollisionEnabled", "PrimitiveComponent");
        if (cSceneComp) oRelLoc = off(cSceneComp, "RelativeLocation");
        sockName = (uint32_t)api->name_index("WaterCannon_Yaw");
        kCapsizeSecs = iniNum(INI, L"Boats", L"CapsizeSeconds", 5);
        kCapsizeAfterM = iniNum(INI, L"Boats", L"CapsizeAfterMeters", 20);
        kFloodSecs = iniNum(INI, L"Boats", L"FloodSeconds", 60);
        kFloodedLift = iniNum(INI, L"Boats", L"FloodedLift", 0.6);
        oNetVehId = off(cVeh, "Net_VehicleId");
        kTowedDrag = iniNum(INI, L"Boats", L"TowedDrag", 0.3);
        if (uintptr_t cPawnCls = api->find_object("Class", "Pawn", "/Script/Engine")) oPawnCtrl = off(cPawnCls, "Controller");
        cSeat = api->find_object("Class", "MTSeatComponent", "/Script/MotorTown");
        if (cSeat) { oSeatIdx = off(cSeat, "SeatIndex"); oSeatExit = off(cSeat, "SeatExitType"); oSeatPos = off(cSeat, "SeatPositionType"); }
        oPtoOn = off(cVeh, "Net_bPTOOn"); oPtoThr = off(cVeh, "Net_PTOThrottle");
        if (uintptr_t cUS = api->find_object("Class", "MotorTownUserSettings", "/Script/MotorTown")) {
            oTcsStr = off(cUS, "TractionControllStrength"); oEscStr = off(cUS, "StabilityControllStrength"); oSasStr = off(cUS, "SteeringAssistStrength");
        }
        fGetUserSettings = api->find_object("Function", "GetGameUserSettings", "GameUserSettings");
        userSettingsCDO = api->find_object("GameUserSettings", "Default__GameUserSettings", "/Script/Engine");
        kAssistsOff = iniInt(INI, L"Boats", L"AssistsOff", 1) != 0;
        MT_LOG("assists off aboard %s, pump throttle %s", kAssistsOff && oTcsStr >= 0 && fGetUserSettings && userSettingsCDO ? "on" : "OFF",
               oPtoOn >= 0 ? "kept off the propeller" : "NOT found");
        MT_LOG("interact probe %s (targets +%x/+%x)", kInteractProbe && oIxTarget >= 0 && oIxList >= 0 ? "on" : "off", oIxTarget, oIxList);
        fAttachedActors = api->find_object("Function", "GetAttachedActors", "Actor");
        if (uintptr_t cSMC = api->find_object("Class", "StaticMeshComponent", "/Script/Engine")) oSMesh = off(cSMC, "StaticMesh");
        kDumpLayout = iniNum(INI, L"Boats", L"DumpLayout", 0) != 0;  // diagnostic, off by default (2026-11-13: three crashes each came seconds after a dump)
        // The test keys (the launch points and the ballast trim) are for the development sessions, not for the
        // release (the user, 2026-11-17): off unless [Boats] DebugKeys=1 is written in the ini by hand.
        kDebugKeys = iniInt(INI, L"Boats", L"DebugKeys", 0) != 0;
        cLightComp = api->find_object("Class", "LightComponent", "/Script/Engine");
        fSetIntensity = api->find_object("Function", "SetIntensity", "LightComponent");
        cSunComp = api->find_object("Class", "DirectionalLightComponent", "/Script/Engine");
        cSkyComp = api->find_object("Class", "SkyLightComponent", "/Script/Engine");
        fSkySetIntensity = api->find_object("Function", "SetIntensity", "SkyLightComponent");
        fCamMgr = api->find_object("Function", "GetPlayerCameraManager", "GameplayStatics");
        fCamLoc = api->find_object("Function", "GetCameraLocation", "PlayerCameraManager");
        if (!fCamMgr || !fCamLoc) MT_LOG("depth dark: no camera functions -- the depth darkness is off");
        cPPComp = api->find_object("Class", "PostProcessComponent", "/Script/Engine");
        cPPVol = api->find_object("Class", "PostProcessVolume", "/Script/Engine");
        if (cPPComp) oPPCompSet = off(cPPComp, "Settings");
        if (cPPVol) oPPVolSet = off(cPPVol, "Settings");
        if (uintptr_t sPP = api->find_object("ScriptStruct", "PostProcessSettings", "/Script/Engine")) oPPMin = off(sPP, "AutoExposureMinBrightness");
        MT_LOG("depth dark: post process Settings +%x / +%x, AutoExposureMinBrightness +%x", oPPCompSet, oPPVolSet, oPPMin);
        uintptr_t cLB = api->find_object("Class", "LightComponentBase", "/Script/Engine");
        if (cLB) oIntensity = off(cLB, "Intensity");
        kHeadBoost = iniNum(INI, L"Boats", L"HeadlightBoost", 3);
        cCargoSpawner = api->find_object("Class", "MTCargoSpawner", "/Script/MotorTown");
        findTickEnable();
        MT_LOG("spawner ticks: %s", cCargoSpawner ? "cargo spawners beyond the range sleep" : "MTCargoSpawner not found -- not switched");
        {   // what waterDark reads and calls; any of it missing = no water darkness
            cPointLight = api->find_object("Class", "PointLightComponent", "/Script/Engine");
            cSpotLight = api->find_object("Class", "SpotLightComponent", "/Script/Engine");
            uintptr_t cActor = api->find_object("Class", "Actor", "/Script/Engine");
            if (cActor) oActorHidden = off(cActor, "bHidden");
            if (cPointLight) {
                oReach = off(cPointLight, "AttenuationRadius"); oUnits = off(cPointLight, "IntensityUnits");
                oInvSq = off(cPointLight, "bUseInverseSquaredFalloff"); oFallExp = off(cPointLight, "LightFalloffExponent");
                oLightColor = off(cPointLight, "LightColor");
            }
            if (cSpotLight) { oOuterCone = off(cSpotLight, "OuterConeAngle"); oInnerCone = off(cSpotLight, "InnerConeAngle"); }
            fMidScalar = api->find_object("Function", "SetScalarParameterValue", "MaterialInstanceDynamic");
            fMidVector = api->find_object("Function", "SetVectorParameterValue", "MaterialInstanceDynamic");
            uintptr_t f = api->find_object("Function", "GetUnderwaterPostProcessMaterialInstance", "WaterBodyComponent");
            uintptr_t vis = api->find_object("Function", "IsVisible", "SceneComponent");
            bool ok = f && vis && cPointLight && cSpotLight && fCompFwd && fCompLoc && fMidScalar && fMidVector && oIntensity >= 0 && oActorHidden >= 0 &&
                      oReach >= 0 && oUnits >= 0 && oInvSq >= 0 && oFallExp >= 0 && oLightColor >= 0 && oOuterCone >= 0 && oInnerCone >= 0 &&
                      off(fMidVector, "Value") == 8 && off(fMidScalar, "Value") == 8;   // an FName is 8 bytes here
            if (ok) fUwMid = f;
            fWaterMid = api->find_object("Function", "GetWaterMaterialInstance", "WaterBodyComponent");   // the dry cabin's surface
            MT_LOG("water dark: %s", !ok ? "off, functions or fields not found" : kWaterDark ? "ready" : "off ([Depth] Water=0)");
        }
        fIsVis = api->find_object("Function", "IsVisible", "SceneComponent");
        fSetRelRot = api->find_object("Function", "K2_SetRelativeRotation", "SceneComponent");
        if (fSetRelRot) pRotIn = off(fSetRelRot, "NewRotation");
        if (cSceneComp) oRelRot = off(cSceneComp, "RelativeRotation");
        kRadarRpm = iniNum(INI, L"Boats", L"RadarRpm", 24);
        kBeaconFlash = iniNum(INI, L"Boats", L"BeaconFlash", 0.1);
        kBeaconPause = iniNum(INI, L"Boats", L"BeaconPause", 5);
        kBeaconFlashes = iniInt(INI, L"Boats", L"BeaconFlashes", 1);
        oHeadArr = off(cVeh, "Headlights"); oInteriorArr = off(cVeh, "InteriorLights");
        fVehLOD = api->find_object("Function", "GetVehicleLOD", "MTVehicle");
        oLodUnreg[0] = off(cVeh, "LOD2UnregisterComponents"); oLodUnreg[1] = off(cVeh, "LOD3UnregisterComponents"); oLodUnreg[2] = off(cVeh, "LOD4UnregisterComponents");
        kKeepLights = iniInt(INI, L"Boats", L"KeepLightsRegistered", 1) != 0;
        if (!fVehLOD || oLodUnreg[0] < 0) MT_LOG("lights: MTVehicle.GetVehicleLOD / LOD2UnregisterComponents not found -- boat lights left to the vehicle LOD");
        // the dash instruments (the radar screen, the depth gauge) light up with the headlights (25 Nov 2026)
        subdash::lightsOn = [](uintptr_t veh) { return anyLit(veh, oHeadArr) > 0; };
        subdash::powered = [](uintptr_t veh) { return engineRunning(veh); };   // polish 23 Dec: no engine, no instruments
        cInteriorLight = api->find_object("Class", "MTVehicleInteriorLight", "/Script/MotorTown");
        if (cInteriorLight) oILOn = off(cInteriorLight, "bLightOn");
        uintptr_t cHeadLamp = api->find_object("Class", "MTVehicleHeadLight", "/Script/MotorTown");
        uintptr_t sCold = api->find_object("ScriptStruct", "MTVehicleColdState", "/Script/MotorTown");
        if (cHeadLamp) oHighOnly = off(cHeadLamp, "bHighBeamOnly");
        int oCold = off(cVeh, "NetLC_ColdState"), oMode = sCold ? off(sCold, "HeadLightMode") : -1;
        if (oCold >= 0 && oMode >= 0) oHeadMode = oCold + oMode;
        uintptr_t sNetHot = api->find_object("ScriptStruct", "MTNetEngineHotState", "/Script/MotorTown");
        int oHot = off(cVeh, "NetLC_EngineHotState"), oIgn = sNetHot ? off(sNetHot, "bIgnitionOn") : -1, oTog = sCold ? off(sCold, "ToggleFunctions") : -1;
        if (oHot >= 0 && oIgn >= 0) oNetIgn = oHot + oIgn;
        if (oCold >= 0 && oTog >= 0) oToggles = oCold + oTog;
        oPawnPS = off(cVeh, "PlayerState");
        if (uintptr_t cS = api->find_object("Class", "SceneComponent", "/Script/Engine")) oVisByte = off(cS, "bVisible");
        uintptr_t cEng = api->find_object("Class", "MTEngineComponent", "/Script/MotorTown");
        uintptr_t sHot = api->find_object("ScriptStruct", "MTEngineHotState", "/Script/MotorTown");
        int oEH = cEng ? off(cEng, "NetLC_EngineHotState") : -1, oEI = sHot ? off(sHot, "bIgnitionOn") : -1;
        if (oEH >= 0 && oEI >= 0) oCompIgn = oEH + oEI;
        static const char* late[] = {"BlueprintUpdateCamera"};
        if (!api->watch_functions(late, 1, onLateFrame, nullptr)) MT_LOG("switches: the camera's update cannot be watched: a press shows a frame later");
        {   // tug2 r5: vehicles the game takes out of the world (EndPlay) stop cutting the water at once
            const char* ep[] = {"ReceiveEndPlay", "ReceiveBeginPlay"};
            if (api->watch_functions(ep, 2, onActorPlay, nullptr)) MT_LOG("water cutout: watching EndPlay -- a vehicle out of the world leaves no dry gap");
            else MT_LOG("water cutout: EndPlay cannot be watched -- a vehicle streamed out keeps its dry boxes until it is collected");
        }
        MT_LOG("switches: bVisible +%x, the engine's ignition +%x", oVisByte, oCompIgn);
        MT_LOG("multiplayer: replicated ignition +%x, switches +%x, player +%x%s", oNetIgn, oToggles, oPawnPS,
               oNetIgn < 0 || oToggles < 0 || oPawnPS < 0 ? " -- NOT all found: other players' boats show less" : "");
        MT_LOG("beams: HeadLightMode +%x (14d9 on build 1146), bHighBeamOnly +%x (458)", oHeadMode, oHighOnly);
        cCargoSpace = api->find_object("Class", "MTVehicleCargoSpaceComponent", "/Script/MotorTown");
        if (cCargoSpace) {
            oLoadedType = off(cCargoSpace, "Net_LoadedItemType"); oLoadedVol = off(cCargoSpace, "Net_LoadedItemVolume");
            oDumpVol = off(cCargoSpace, "DumpVolume");
            oCargoSize = off(cCargoSpace, "CargoSpaceSize");  // how many slots the hull has
        }
        kTankFill = iniNum(INI, L"Boats", L"TankFillSeconds", 60);
    }
    // The water traffic (26 Nov 2026): a boat that now and then crosses the sea, far out. Off until the user asks.
    traffic::enabled = iniInt(INI, L"WaterTraffic", L"Enabled", 0) != 0;
    traffic::ivMin = iniNum(INI, L"WaterTraffic", L"IntervalMinSeconds", 240);
    traffic::ivMax = iniNum(INI, L"WaterTraffic", L"IntervalMaxSeconds", 720);
    traffic::minM = iniNum(INI, L"WaterTraffic", L"MinDistanceM", 2000);
    traffic::maxM = iniNum(INI, L"WaterTraffic", L"MaxDistanceM", 4000);
    traffic::spawnM = iniNum(INI, L"WaterTraffic", L"SpawnDistanceM", 2000);
    traffic::speed = iniNum(INI, L"WaterTraffic", L"Speed", 12);
    traffic::lampScale = iniNum(INI, L"WaterTraffic", L"LampScale", 20);
    traffic::yawOff = iniNum(INI, L"WaterTraffic", L"YawOffset", 0);
    {
        std::wstring cls = iniGet(INI, L"WaterTraffic", L"Class");
        if (!cls.empty()) traffic::hullPath = cls;
        else iniSet(INI, L"WaterTraffic", L"Class", traffic::hullPath.c_str());
    }
    if (traffic::enabled)
        MT_LOG("water traffic: on -- a boat every %.0f-%.0f s, passing %.0f-%.0f m from the player", traffic::ivMin, traffic::ivMax,
               traffic::minM, traffic::maxM);
    if (fIsSim) oSimRet = off(fIsSim, "ReturnValue");
    if (fSurface) { oSurfOut = off(fSurface, "OutWaterSurfaceLocation"); oSurfIncl = off(fSurface, "bIncludeDepth"); }
    uintptr_t need[] = {cVeh, fLoc, fFwd, fRight, fUp, fVel, fRoot, fMass, fImpulse, fWake, fIsSim, fBodyComp, fSurface, fPawn, gameplayCDO, fBounds, cWaterBody, cWaterBodyComp, cPrim, fTeleport, fRot};
    bool ok = oWater >= 0 && oThrottle >= 0 && oBrake >= 0 && oSteer >= 0 && oImpLoc >= 0 && oSimRet >= 0 && oSurfOut >= 0 && oBOrg >= 0 && oBExt >= 0;
    for (uintptr_t p : need) ok = ok && p;
    if (!ok) { MT_LOG("FAILED: functions or fields not found -- no boats"); return 0; }
    QueryPerformanceFrequency(&hz);
    CloseHandle(CreateThread(nullptr, 0, pump, nullptr, 0, nullptr));
    kStallProbe = iniInt(INI, L"Boats", L"StallProbe", 1) != 0;
    if (kStallProbe) CloseHandle(CreateThread(nullptr, 0, stallWatch, nullptr, 0, nullptr));
    MT_LOG("stall probe %s: a tick not run for 3 s gets the game thread's stack logged", kStallProbe ? "on" : "off");
    CloseHandle(CreateThread(nullptr, 0, [](LPVOID) -> DWORD {
        static const char* fn[] = {"ServerSpawnVehicle"}, *fc[] = {"ClientSpawnVehicle"}, *fch[] = {"ServerChangeVehicle"};
        static const char* fv[] = {"BlueprintModifyCamera"};
        bool a = false, b = false, c = false, d = false;
        for (int i = 0; i < 600 && !(a && b && c && d); i++) {
            if (!d && api->watch_functions(fch, 1, onChangeVehicle, nullptr)) { d = true; MT_LOG("watching owned-vehicle summons (level cap)"); hookSummon();
                static const char* fm[] = {"ClientShowErrorMessage", "ClientShowPopupMessage", "ClientShowSystemMessage"};
                findFailedTexts();   // one scan of the exe, here on this thread, before the watcher can fire
                if (api->watch_functions(fm, 3, onGameMessage, nullptr)) MT_LOG("watching the game's error/popup messages (stack trace)"); }
            if (!c && api->watch_functions(fv, 1, onCameraUpdate, nullptr)) { c = true; MT_LOG("watching the camera update (water lamps)"); }
            if (!a && api->watch_functions(fn, 1, onSpawn, nullptr)) { a = true; MT_LOG("watching vehicle summons (server)"); }
            if (!b && api->watch_functions(fc, 1, onClientSpawn, nullptr)) { b = true; MT_LOG("watching vehicle summons (client)"); }
            if (!(a && b && c && d)) Sleep(500);
        }
        if (a && b) return 0;
        MT_LOG("ServerSpawnVehicle never found: boats summon where the game puts them");
        return 0;
    }, nullptr, 0, nullptr));
    int key = iniInt(INI, L"Boats", L"Hotkey", 8);
    if (key < 1 || key > 12) key = 8;
    MT_LOG("Boats ready: every boat floats (no toggle); Ctrl+Shift/Alt+F%d for launch points; %zu class word(s)", key, words.size());
    bool down = false, downPD = false, downPU = false;
    for (int beat = 0;; beat++) {
        if (api->stopping()) return 0;   // the game is closing: this thread ends with it
        if (beat % (camUnder ? 120 : 300) == 0 || (!alive(ctxVeh) && beat % 60 == 0)) {  // ~5 s: the listed boat classes, and a world object
            std::vector<Ref> v, tr, sp, chars;
            std::vector<DayLight> daylights;
            std::vector<PPRef> pps;
            std::vector<Ref> locals, bu;
            Ref any{};
            // Per class, decided once (the performance research, 2026-11-10: is_a on every one of ~680k objects every
            // pass is what made the Suspension scan cost a second). 0 not a vehicle, 1 a vehicle, 2 a boat.
            // A class whose boat row was not loaded yet stays undecided (3) and is asked again.
            struct Kind { char k = 3; unsigned scan = 0; uint64_t who = 0; };   // keyed by address: who that is, asked once a scan
            static std::unordered_map<uintptr_t, Kind> kind;
            static unsigned scan;
            scan++;
            for (int i = 0, n = api->num_objects(); i < n; i++) {
                uintptr_t o = api->object(i);
                if (!o) continue;
                uintptr_t c = classOf(o);
                Kind& known = kind[c];
                if (known.scan != scan) {
                    known.scan = scan;
                    const uint64_t who = whoIs(c);
                    if (known.who != who) { known.who = who; known.k = 3; }
                }
                char k = known.k;
                if (k == 3) {
                    k = !api->is_a(c, cVeh) ? (objName(c).rfind("BP_TR_", 0) == 0 ? 4
                        : cSunComp && api->is_a(c, cSunComp) ? 5 : cSkyComp && api->is_a(c, cSkyComp) ? 6
                        : cPPComp && api->is_a(c, cPPComp) ? 7 : cPPVol && api->is_a(c, cPPVol) ? 8
                        : fUwMid && api->is_a(c, cPointLight) ? 9 : cCargoSpawner && api->is_a(c, cCargoSpawner) ? 10
                        : cCharacter && api->is_a(c, cCharacter) ? 11 : cIsm && api->is_a(c, cIsm) ? 12 : 0) : isBoatClass(c) ? 2 : vehTable ? 1 : 3;
                    known.k = k;
                }
                if (k == 0 || isCDO(o)) continue;
                if (k == 4) { tr.push_back({i, o}); continue; }   // a treasure / junk cargo actor (BP_TR_<Id>_C)
                if (k == 10) { if (!(get<uint32_t>(o + L().obj_flags) & 0x20)) sp.push_back({i, o}); continue; }   // a cargo spawner, not a template
                if (k == 11) { if (!(get<uint32_t>(o + L().obj_flags) & 0x20)) chars.push_back({i, o}); continue; }   // r5: a character
                if (k == 12) {   // r7: an instanced mesh component; a buoy one if its mesh is SM_SB_Buoy (asked once per mesh)
                    if (oIsmMesh < 0 || (get<uint32_t>(o + L().obj_flags) & 0x20)) continue;
                    const uintptr_t m = get<uintptr_t>(o + oIsmMesh);
                    if (!m) continue;
                    static std::unordered_map<uintptr_t, std::pair<uint64_t, bool>> isBuoy;
                    auto& ib = isBuoy[m];
                    if (ib.first != whoIs(m)) ib = {whoIs(m), objName(m) == "SM_SB_Buoy"};
                    if (ib.second) bu.push_back({i, o});
                    continue;
                }
                if (k == 5 || k == 6) {   // sun/moon, sky light; never a template (RF_ArchetypeObject): every later spawn copies it
                    if (!(get<uint32_t>(o + L().obj_flags) & 0x20)) daylights.push_back({{i, o}, k == 6});
                    continue;
                }
                if (k == 9) {   // a point or spot light, not a template
                    if (!(get<uint32_t>(o + L().obj_flags) & 0x20)) locals.push_back({i, o});
                    continue;
                }
                if (k == 7 || k == 8) { int os = k == 7 ? oPPCompSet : oPPVolSet; if (os >= 0) pps.push_back({{i, o}, os}); continue; }
                if (!any.o) any = {i, o};
                if (k == 2) v.push_back({i, o});
            }
            sea::resolveClasses();  // the water's classes: found here, on this thread, never on the game's
            sea::waterSubsystem();
            sea::scanSeaMeshes();
            resolveWaterNames();   // 30 Nov: the water material's ~210 names, here, not on the game thread
            resolveZoneNames();
            resolveLevelNames();
            resolveGerstnerName();
            farsea::names();
            resolveWakeNames();
            subdash::prewarmNames();
            static bool looked;
            if (!looked) { looked = true; findInteractLimit(); }
            Ref sea = oceanRef;
            if (!alive(sea) && cOcean)
                for (int i = 0, n = api->num_objects(); i < n; i++) {
                    uintptr_t o = api->object(i);
                    if (o && !isCDO(o) && api->is_a(classOf(o), cOcean)) { sea = {i, o}; break; }
                }
            std::lock_guard<std::mutex> g(lock);
            listed.swap(v);
            { std::lock_guard<std::mutex> c(listedCopyLock); listedCopy = listed; }   // owner_share's copy (its own lock)
            if (!sameRefs(treasureSeen, tr)) { treasureSeen.swap(tr); treasureGen++; }   // 26 Dec: an unchanged list no longer re-stamps 10,000 items
            if (!sameRefs(spawnersSeen, sp)) { spawnersSeen.swap(sp); spawnersGen++; }
            charsSeen.swap(chars);
            dayLights.swap(daylights);
            lampsSeen.swap(locals);
            buoysSeen.swap(bu);
            if (pps.size() != ppList.size()) MT_LOG("depth dark: %zu post process(es) to hold the exposure with", pps.size());
            ppList.swap(pps);
            ctxVeh = any;
            oceanRef = sea;
        }
        // 23 Nov 2026 (user): only while the game's window has the keyboard -- alt-tabbed, typing elsewhere drives nothing
        const bool focus = gameFocused();
        auto held = [focus](int vk) { return focus && typing::down(vk); };
        bool k = held(VK_CONTROL) && held(VK_F1 + key - 1);
        if (k && !down) InterlockedExchange(&hotkey, held(VK_SHIFT) ? 2 : held(VK_MENU) ? 3 : 1);
        down = k;
        // Ctrl+F6 puts a net in the water, Ctrl+F7 takes the nearest one out (F9/F10 belong to MTNet / Vehicle Parker)
        bool ctl = held(VK_CONTROL);
        static bool downNet = false, downHaul = false;
        bool netKey = ctl && held(VK_F6);   // not F9: MTNet has that one
        bool haulKey = ctl && held(VK_F7);
        if (netKey && !downNet) { downNet = true; InterlockedExchange(&netWant, 1); }
        else if (!netKey) downNet = false;
        if (haulKey && !downHaul) { downHaul = true; InterlockedExchange(&haulWant, 1); }
        else if (!haulKey) downHaul = false;
        InterlockedExchange(&subKeys, held(VK_SPACE) ? 1 : (ctl && !netKey && !haulKey) ? 2 : 0);
        InterlockedExchange(&leverKeys, held(VK_SHIFT) && ctl ? 0 : held(VK_SHIFT) && !held('4') ? 1 : ctl && !netKey && !haulKey && !held(VK_NEXT) && !held(VK_PRIOR) ? 2 : 0);   // Shift+4 is the game's high beam
        InterlockedExchange(&subDrive, (held('W') || held(VK_UP) ? 1 : 0) | (held('S') || held(VK_DOWN) ? 2 : 0) | (held('A') || held(VK_LEFT) ? 4 : 0) | (held('D') || held(VK_RIGHT) ? 8 : 0));
        {   // r3: the swallow test keys (swallow.hpp kTestKeys), Ctrl+Shift+L / K / G, once per press
            static int swWas = 0;
            const bool cs = ctl && held(VK_SHIFT);
            const int sw = cs && held('L') ? 1 : cs && held('K') ? 2 : cs && held('G') ? 3 : 0;
            if (sw && sw != swWas) InterlockedExchange(&swallow::testKey, sw);
            swWas = sw;
        }
        bool pd = ctl && held(VK_NEXT), pu = ctl && held(VK_PRIOR);
        if (pd && !downPD) InterlockedExchange(&hotkey, 4);
        if (pu && !downPU) InterlockedExchange(&hotkey, 5);
        downPD = pd; downPU = pu;
        Sleep(16);
    }
}

static void demo() {
    words = {"tugboat", "ferry"};
    if (lower("BP_Tugboat_01_C").find(words[0]) == std::string::npos) MT_LOG("SELF-CHECK FAILED: class words");
    Vec a{1, 2, 3}, b{4, 5, 6};
    if (dot(a, b) != 32 || (a + b * 2).z != 15) MT_LOG("SELF-CHECK FAILED: vectors");
    {   // r8: a life area's local axes are design.py's to_world: u along (c, s), v along (-s, c)
        LifeArea A; A.c = cos(-0.785398); A.s = sin(-0.785398); A.hx = 19000; A.hy = 13000; A.on = A.ellipse = true;
        if (!A.in(0, 0) || !A.in(A.c * 18000, A.s * 18000) || A.in(-A.s * 18000, A.c * 18000)) MT_LOG("SELF-CHECK FAILED: life area");
    }
    if (fabs(lampCandela(30000, 0, 0.7193, true) - 48) > 1e-6 || fabs(lampCandela(1000, 2, 0, true) - 159.155) > 0.01)
        MT_LOG("SELF-CHECK FAILED: lamp units");
    {   // the depth hold: a key held follows, released it springs back to where it was let go, a teleport re-aims it
        uintptr_t t = 1;
        bool ok = depthHold(t, -5000, 0, 3, true) == 0 && depthHold(t, -5000, 0, 3, false) == 0
                  && fabs(depthHold(t, -4900, 0, 3, false) + 225) < 1e-9 && fabs(depthHold(t, -5000, 10, 3, false) + 30) < 1e-9
                  && fabs(depthHold(t, -9000, 0, 3, false)) < 1e-9 && fabs(depthHold(t, -8000, 0, 3, false) + 675) < 1e-9;
        subHoldZ.erase(t);
        if (!ok) MT_LOG("SELF-CHECK FAILED: sub depth hold");
    }
    {   // smooth: a full ring of one chain evicts the chain's tail (the point nothing links to), never a linked point
        WakePt keep[kWakeSlots]; memcpy(keep, wakeRing, sizeof keep); uintptr_t keepSrc[kWakeSlots]; memcpy(keepSrc, slotSrc, sizeof keepSrc);
        const int n0 = wakeNext, d0 = wakeDirty; const bool w0 = kWake; kWake = true;
        for (int i = 0; i < kWakeSlots; i++)   // slot i at time 100 + i, linked to slot i-1; slot 0 is the oldest, the tail
            wakeRing[i] = WakePt{{1, 1, (float)(100 + i), 1}, {0, 0, 0, 0}, {7, (float)(i - 1), 0, 0}, {0, 0, 60, 0}};
        wakeRing[0].s[2] = 70;   // the tail has MORE life left than slot 1: least-life alone would take slot 1
        wakeNext = 5;
        const int got = wakePush(WakePt{{1, 1, 140, 1}, {0, 0, 0, 0}, {8, -1, 0, 0}, {0, 0, 60, 0}});
        memcpy(wakeRing, keep, sizeof keep); memcpy(slotSrc, keepSrc, sizeof keepSrc); wakeNext = n0; wakeDirty = d0; kWake = w0;
        if (got != 0) MT_LOG("SELF-CHECK FAILED: wake slot reuse (took %d, the tail is 0)", got);
    }
}

int BoatsInit(const MtApi* a) {
    if (!attach(a)) return 1;
    if (iniDisabled(INI)) return 0;
    demo();
    {
        // the fishing grounds: where the fish swim (Arini2's Fishing_Grounds_West, 5 km west of Dasa)
        wchar_t g[128] = {0};
        GetPrivateProfileStringW(L"Fishing", L"Grounds", L"-1319546,1177122,-22374", g, 128, (gameDir() + L"plugins\\" + INI).c_str());
        double gx = 0, gy = 0, gz = 0;
        if (swscanf_s(g, L"%lf,%lf,%lf", &gx, &gy, &gz) == 3) { kFishX = gx; kFishY = gy; kFishZ = gz; }
        kFishCount = (int)iniNum(INI, L"Fishing", L"Fish", 0);
        kNetFish = (int)iniNum(INI, L"Fishing", L"NetFish", 8);
        std::wstring nc = iniGet(INI, L"Fishing", L"NetClass");
        if (!nc.empty()) kNetClass = nc;
        std::wstring nm = iniGet(INI, L"Fishing", L"NetMesh");
        if (!nm.empty()) kNetMesh = nm;
        kFishRadius = iniNum(INI, L"Fishing", L"Radius", 1500);
        auto count = [](const wchar_t* key, int def, int lo, int hi) {
            return (int)sealife::clamp(iniNum(INI, L"SeaLife", key, def), lo, hi);
        };
        kSchools = count(L"Schools", 10, 0, kSchoolCap); kMaxFish = count(L"MaxFish", 2400, 0, kFishCap);
        kAnimated = count(L"Animated", 24, 0, kAnimatedCap); kPerFrame = count(L"FishPerFrame", 2000, 100, kFishCap);
        kLifeView = sealife::clamp(iniNum(INI, L"SeaLife", L"View", 13000), 6000, 20000);
        // 26 Nov 2026: shoals ride currents for kilometres (sea_life_v2.hpp); Roam=0: they stay where they are, RoamSpeed scales the currents
        sealife::roamOn = iniNum(INI, L"SeaLife", L"Roam", 1) != 0;
        sealife::roamSpeed = sealife::clamp(iniNum(INI, L"SeaLife", L"RoamSpeed", 1), 0.1, 4);
        kLifeClear = iniNum(INI, L"SeaLife", L"Clear", 800);
        {   // r8: Mangalia's lake and coast (defaults: design.py's frame, lake.py's ellipse)
            auto pair = [](const wchar_t* sec, const wchar_t* key, double& a, double& b) {
                std::wstring v = iniGet(INI, sec, key);
                double x, y;
                if (swscanf_s(v.c_str(), L"%lf,%lf", &x, &y) == 2) { a = x; b = y; }
            };
            auto frame = [&](LifeArea& A, const wchar_t* sec, double cx, double cy, double hx, double hy, const wchar_t* half) {
                A.cx = cx; A.cy = cy; A.hx = hx; A.hy = hy;
                pair(sec, L"Centre", A.cx, A.cy);
                pair(sec, half, A.hx, A.hy);
                const double yaw = iniNum(INI, sec, L"Yaw", -45) * 3.14159265358979 / 180;
                A.c = cos(yaw); A.s = sin(yaw);
            };
            frame(lakeArea, L"SeaLife.Lake", -2341527, -1241213, 19000, 13000, L"Radii");
            lakeArea.ellipse = true;
            kLakeSchools = iniInt(INI, L"SeaLife.Lake", L"Schools", 6);
            kLakeFish = iniInt(INI, L"SeaLife.Lake", L"Fish", 40);
            lakeArea.on = kLakeSchools > 0 && lakeArea.hx > 0 && lakeArea.hy > 0;
            frame(coastArea, L"SeaLife.Coast", -2169700, -1359300, 516700, 357700, L"Half");
            kCoastDensity = iniNum(INI, L"SeaLife.Coast", L"Density", 2.5);
            coastArea.on = kCoastDensity > 1 && coastArea.hx > 0 && coastArea.hy > 0;
            sealife::densityAt = coastArea.on ? coastBoost : nullptr;
            kDucks = iniInt(INI, L"SeaLife.Ducks", L"Enabled", 1) != 0;
            kDuckLake = iniInt(INI, L"SeaLife.Ducks", L"Lake", 3);
            kDuckCoast = iniInt(INI, L"SeaLife.Ducks", L"Coast", 4);
            kDuckRange = 100 * iniNum(INI, L"SeaLife.Ducks", L"Range", 1200);
            kDuckCalm = iniNum(INI, L"SeaLife.Ducks", L"Calm", 80);
            MT_LOG("ducks: %s (lake %d flock(s), coast up to %d, range %.0f m)", kDucks ? "on" : "off", kDuckLake, kDuckCoast, kDuckRange / 100);
            MT_LOG("sea life: Mangalia lake %s (%d school(s) of %d), coast x%.1f %s", lakeArea.on ? "on" : "off", kLakeSchools, kLakeFish,
                   kCoastDensity, coastArea.on ? "on" : "off");
        }
        kTreasureRange = iniNum(INI, L"SeaLife", L"TreasureRange", 15000);
        kSpawnerTickM = iniNum(INI, L"SeaLife", L"SpawnerTickRange", -1);   // m; -1 = 2 x TreasureRange, 0 = off
        kSpawnerCellM = sealife::clamp(iniNum(INI, L"SeaLife", L"SpawnerCellM", 256), 32, 4096);   // m: the spawn grid's cells
        kSpawnerFlips = (int)sealife::clamp(iniNum(INI, L"SeaLife", L"SpawnerFlips", 400), 1, 100000);   // tick switches a pass at most
        kDepthFade = iniNum(INI, L"Depth", L"Fade", 1500); kDepthFloor = iniNum(INI, L"Depth", L"Floor", 0);
        kExposureMin = iniNum(INI, L"Depth", L"ExposureMin", 8);
        if (iniNum(INI, L"Depth", L"Dark", 0) <= 0) kDepthFade = 1e12;   // the old sun dimmer: off unless asked for
        kWaterDark = iniNum(INI, L"Depth", L"Water", 1) > 0;             // darkness in the water's own material
        kMurkVis = iniNum(INI, L"Depth", L"MurkVisibility", 30); kMurkDepth = iniNum(INI, L"Depth", L"MurkDepth", 40);
        kMurkDark = iniNum(INI, L"Depth", L"MurkDarkDepth", 45);                // polish 23 Dec: underwater sight (0 = the material's)
        kWakeBand = (std::max)(0.2, iniNum(INI, L"Boats", L"WakeBandScale", 1.0));
        kDryRange = iniNum(INI, L"Depth", L"DryMeters", 400) * 100;      // boats whose insides are kept dry
        kDryBoxRange = iniNum(INI, L"Depth", L"DryBoxMeters", 130) * 100;   // ... and of those, the ones near enough for boxes
        kDryBoxes = (int)iniNum(INI, L"Depth", L"DryBoxes", 64);          // what the water-clip material takes (Crisp Sky)
        kDryBoxes = kDryBoxes < 0 ? 0 : kDryBoxes > kDryCap ? kDryCap : kDryBoxes;
        kDryAwash = iniNum(INI, L"Depth", L"DryAwash", 100);            // seethru2: a hull whose highest dry box is this far under for 3 s is wet (-1 = never)
        kSharks = count(L"Sharks", 2, 0, kSharkCap);
        kBigDeep = iniNum(INI, L"SeaLife", L"BigDeep", 2500); kBigMargin = iniNum(INI, L"SeaLife", L"BigMargin", 40000);
        swallow::readIni();   // 9 Dec 2026: [Swallow], and plugins\swallow_probe.txt if it is there
        kSharkDeep = iniNum(INI, L"SeaLife", L"SharkDeep", 2500); kSharkBounds = iniNum(INI, L"SeaLife", L"SharkBounds", 3000);
        kBig = count(L"Big", 2, 0, kBigCap); kBigBounds = iniNum(INI, L"SeaLife", L"BigBounds", 8000);
        std::wstring fc = iniGet(INI, L"Fishing", L"Class");
        if (!fc.empty()) kFishClass = fc;
    }
    kBuoy = iniNum(INI, L"Boats", L"Buoyancy", 3.5);
    kRight = iniNum(INI, L"Boats", L"Righting", 2);
    kSwell = iniNum(INI, L"Boats", L"Swell", 90);
    kWaveScale = iniNum(INI, L"Boats", L"WaveScale", 1);
    kWaveDrift = (std::max)(0.0, iniNum(INI, L"Boats", L"WaveDrift", 1));
    // The Arini session's Harbor Tug (Tugboat_DC_Kuda1, ~25 t, hull box 25.4 x 11.9 x 7.85 m, keel 4.85 m under its
    // origin, which sits at the drawn waterline): Buoyancy 1/(485/785) puts the water at that line.
    if (iniNum(INI, L"Boats.tugboat", L"Buoyancy", 0) == 0) {
        iniSet(INI, L"Boats.tugboat", L"Buoyancy", L"1.62", true);
        iniSet(INI, L"Boats.tugboat", L"Thrust", L"0.2", true);
        iniSet(INI, L"Boats.tugboat", L"Rudder", L"0.1", true);
        iniSet(INI, L"Boats.tugboat", L"DragSide", L"1.5", true);
        iniSet(INI, L"Boats.tugboat", L"Righting", L"1", true);
        iniSet(INI, L"Boats.tugboat", L"Hull", L"-1192,1352,-597,597,-485,300", true);
    }
    // the Coastal Freighter (Ship_Container01, ~300 t, hull box 131.5 x 29.7 x 17.3 m, waterline at +121 of -818..+910)
    if (iniNum(INI, L"Boats.ship_", L"Buoyancy", 0) == 0) {
        static const wchar_t* kv[][2] = {{L"Hull", L"-6563,6588,-1483,1483,-818,910"}, {L"Buoyancy", L"1.84"}, {L"Thrust", L"0.08"},
            {L"Reverse", L"0.4"}, {L"Rudder", L"0.04"}, {L"DragForward", L"0.1"}, {L"DragSide", L"1"}, {L"DragTilt", L"2"},
            {L"DragTurn", L"1"}, {L"Righting", L"0.5"}};
        for (auto& e : kv) iniSet(INI, L"Boats.ship_", e[0], e[1], true);
    }
    kThrust = iniNum(INI, L"Boats", L"Thrust", 0.45);
    kReverse = iniNum(INI, L"Boats", L"Reverse", 0.5);
    kRudder = iniNum(INI, L"Boats", L"Rudder", 0.15);
    kFwd = iniNum(INI, L"Boats", L"DragForward", 0.25);
    kSide = iniNum(INI, L"Boats", L"DragSide", 2.5);
    kUp = iniNum(INI, L"Boats", L"DragUp", 2);
    kTurn = iniNum(INI, L"Boats", L"DragTurn", 1.5);
    kTilt = iniNum(INI, L"Boats", L"DragTilt", 4);
    kSquat = iniNum(INI, L"Boats", L"Squat", 3.5);
    kPropRoll = iniNum(INI, L"Boats", L"PropRoll", 0.8);
    kWaveRide = iniNum(INI, L"Boats", L"WaveRide", 0.7);
    kPlaneLift = iniNum(INI, L"Boats", L"PlaneLift", 0.35);
    kAirPitch = iniNum(INI, L"Boats", L"AirPitch", 3.0); kAirNoseDeg = iniNum(INI, L"Boats", L"AirNoseUpDeg", 4.0);
    kLandDamp = iniNum(INI, L"Boats", L"LandDamp", 1.5);
    wchar_t buf[512] = {0};
    GetPrivateProfileStringW(L"Boats", L"Vehicles", L"\x01", buf, 512, iniPath(INI).c_str());
    if (buf[0] == 1) { wcscpy_s(buf, L"tugboat|ferry|boat_|ship_|containership|grain|tanker|sub_"); iniSet(INI, L"Boats", L"Vehicles", buf); }
    words.clear();
    std::string w;
    for (wchar_t* c = buf;; c++) {
        if (!*c || *c == L'|') { if (!w.empty()) words.push_back(lower(w)); w.clear(); if (!*c) break; }
        else w += (char)*c;
    }
    CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr));
    return 0;
}
}  // namespace boats
