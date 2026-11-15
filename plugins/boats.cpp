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
// Keys in a boat: Ctrl+PageDown ballasts it lower in the water (5% steps, the deck stays above it), Ctrl+PageUp raises it.
//
// shortcut: impulses once a frame on the game thread, like Water Physics; physics substeps between get none. Move to
// a physics callback if heavy hulls bob.
// shortcut: single player / host, wherever the vehicle is simulated. Other players see the host's result.
// shortcut: hull = the root mesh's bounds box; a hull shape of its own when a real boat asset exists.

#include <algorithm>
#include <cmath>
#include <utility>
#include <map>
#include <set>
#include <unordered_map>
#include <mutex>
#include <string>
#include <vector>
#include "../include/mt_plugin.hpp"
#include "sea_waves.hpp"

// The boats half of the Sea plugin (2026-11-15: one DLL with the Swim half -- see swim.cpp).
namespace boats {

using namespace mt;

static const wchar_t* INI = L"boats.ini";
struct Vec { double x, y, z; };
static Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static Vec operator*(Vec a, double k) { return {a.x * k, a.y * k, a.z * k}; }
static double dot(Vec a, Vec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
struct Ref { int idx; uintptr_t o; };
static bool alive(const Ref& r) { return r.o && api->object(r.idx) == r.o; }

static uintptr_t cOcean, cWaterBody, cWaterBodyComp, cPrim, cVeh, fLoc, fFwd, fRight, fUp, fVel, fRoot, fMass, fImpulse, fAngImp, fAngVel, fWake, fBodyComp, fSurface,
    fPawn, gameplayCDO, fIsSim;
static int oWater = -1, oThrottle = -1, oBrake = -1, oSteer = -1, oImpLoc = -1, oSimRet = -1, oSurfOut = -1, oSurfIncl = -1;
static double kTilt, kRight, kBuoy, kThrust, kReverse, kRudder, kFwd, kSide, kUp, kTurn, dt;
// 2026-11-12 test: "make everything slightly less buoyant"; small boats bobbed ("tip up, and then down"); at full
// throttle every boat engine settled near 65% of its rev limit, so the propeller never gave its rated push and the
// small boats topped out at half their speed.
static double kBuoyScale = 0.765, kFullRev = 0.65, kDampRatio = 0.95;
static std::vector<std::string> words;
static std::mutex lock;
static std::vector<Ref> listed;     // vehicles whose class names a boat
static std::map<uintptr_t, int> marked;  // switched to boat mode by hand: vehicle -> object index
static Ref ctxVeh, oceanRef;  // oceanRef: the map's WaterBodyOcean, for boats the game lists no water for                  // any live vehicle: GetPlayerPawn needs an object in the world, not a default object
static volatile LONG queued, hotkey;
static LARGE_INTEGER last, hz;

static std::string lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
static Vec vec(uintptr_t o, uintptr_t fn) { Vec v{}; api->process_event(o, fn, &v); return v; }
static void impulse(uintptr_t root, Vec force, Vec at) {
    unsigned char p[0x60] = {0};
    Vec i = force * dt;
    memcpy(p, &i, sizeof i);
    memcpy(p + oImpLoc, &at, sizeof at);
    api->process_event(root, fImpulse, p);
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
static double kWaveScale = 1;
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
struct RowBoat { bool boat = false; double f[11] = {0}; int nf = 0; Vec lo{}, hi{}; bool hull = false; };
static std::unordered_map<uintptr_t, RowBoat> rowBoats;
static uintptr_t vehTable;
static int oRowMap = -1, oVClass = -1, oPV = -1, oPVF = -1, oPVS = -1, oPVV = -1;
static bool sparseUsed(uintptr_t sparse, int i) {  // TSparseArray: Data(16), AllocationFlags: inline 4 words, secondary ptr, NumBits, MaxBits
    int maxBits = get<int>(sparse + 16 + 28);
    uintptr_t words = maxBits <= 128 ? sparse + 16 : get<uintptr_t>(sparse + 16 + 16);
    return words && (get<uint32_t>(words + 4ull * (i / 32)) >> (i % 32) & 1);
}
static bool findVehicleTable() {
    if (vehTable) return true;
    static DWORD tried;
    if (tried && GetTickCount() - tried < 30000) return false;  // a walk over every object: not more than twice a minute
    tried = GetTickCount();
    uintptr_t cDT = api->find_object("Class", "DataTable", "/Script/Engine");
    uintptr_t sRow = api->find_object("ScriptStruct", "VehicleRow", "/Script/MotorTown");
    uintptr_t sPV = api->find_object("ScriptStruct", "MTVehicleRowPartValues", "/Script/MotorTown");
    if (!cDT || !sRow || !sPV) return false;
    int oRS = off(cDT, "RowStruct");
    oVClass = off(sRow, "VehicleClass"); oPV = off(sRow, "PartValues");
    oPVF = off(sPV, "FloatValues"); oPVS = off(sPV, "StringValues"); oPVV = off(sPV, "VectorValues");
    if (oRS < 0 || oVClass < 0 || oPV < 0 || oPVF < 0 || oPVS < 0 || oPVV < 0) return false;
    oRowMap = oRS + 8;  // UDataTable: RowStruct, then RowMap
    int best = 0;
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        uintptr_t o = api->object(i);
        if (!o || isCDO(o) || get<uintptr_t>(o + oRS) != sRow || !api->is_a(classOf(o), cDT)) continue;
        int rows = get<int>(o + oRowMap + 8);
        if (rows > best) { best = rows; vehTable = o; }  // the composite: every parent's rows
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
    if (it != rowBoats.end()) return it->second;
    RowBoat rb;
    if (findVehicleTable()) {
        std::string want = objName(cls);
        uintptr_t map = vehTable + oRowMap, data = get<uintptr_t>(map);
        int num = get<int>(map + 8);
        for (int i = 0; data && i < num; i++) {
            if (!sparseUsed(map, i)) continue;
            uintptr_t row = get<uintptr_t>(data + 24ull * i + 8);
            if (!row || name(get<uint32_t>(row + oVClass + 16)) != want) continue;  // FSoftObjectPtr: weak ptr, PackageName, AssetName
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
                }
            }
            break;
        }
    }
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
struct Tune { double buoy, right, thrust, reverse, rudder, fwd, side, up, turn, tilt; bool hull = false; Vec lo{}, hi{}; double propR0 = 0, scale = 1; };
static std::unordered_map<uintptr_t, Tune> tunes;
static Tune tuneFor(uintptr_t cls) {
    auto it = tunes.find(cls);
    if (it != tunes.end()) return it->second;
    Tune t{kBuoy, kRight, kThrust, kReverse, kRudder, kFwd, kSide, kUp, kTurn, kTilt};
    {   // [Boats.<Class>] BuoyancyScale: a per-boat multiplier that applies even over the row's values (2026-11-12: the
        // ship and the tug "so much under the sea level" after the global cut -> 1.1 each)
        std::string bare = objName(cls);
        if (bare.size() > 2 && bare.compare(bare.size() - 2, 2, "_C") == 0) bare.resize(bare.size() - 2);
        double k = iniNum(INI, (L"Boats." + std::wstring(bare.begin(), bare.end())).c_str(), L"BuoyancyScale", 1);
        if (k > 0) t.scale = k;
    }
    RowBoat rb = rowBoatOf(cls);
    if (rb.boat) {
        double* dst[10] = {&t.buoy, &t.thrust, &t.reverse, &t.rudder, &t.fwd, &t.side, &t.up, &t.turn, &t.tilt, &t.right};
        for (int k = 0; k < rb.nf && k < 10; k++) if (rb.f[k] > 0) *dst[k] = rb.f[k];
        if (rb.nf > 10) t.propR0 = rb.f[10];  // FloatValues[10]: the stock propeller's radius, cm
        if (rb.hull) { t.hull = true; t.lo = rb.lo; t.hi = rb.hi; }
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
    tunes[cls] = t;
    return t;
}

// The hull box in the car's own frame, from its world bounds (GetActorBounds, colliding parts only) and its heading:
// a box of half-length a and half-width b turned by yaw t has world half-extents a|cos|+b|sin| and a|sin|+b|cos|.
// Solved once at a heading where that is well conditioned (not near 45 degrees); until then a guess from the smaller
// side. (2026-11-11: asking the root for its skeletal mesh asset crashed the game -- reflection calls only on objects
// whose class is checked.)
struct Hull { Vec c, e; bool ok = false, solved = false; };
static std::unordered_map<uintptr_t, Hull> hulls;
static uintptr_t fBounds, fCompBounds, sysCDO;
static int oBOrg = -1, oBExt = -1;
static Hull hullOf(uintptr_t v, uintptr_t root, const Tune& T, Vec loc, Vec f, Vec r, Vec u) {
    Hull& h = hulls[v];
    if (h.solved) return h;
    if (T.hull) {
        h.c = (T.lo + T.hi) * 0.5; h.e = (T.hi + T.lo * -1) * 0.5;
        h.ok = h.solved = true;
        if (loggingOn()) MT_LOG("boat %s: hull %.0f x %.0f x %.0f cm from the ini", objName(classOf(v)).c_str(), 2 * h.e.x, 2 * h.e.y, 2 * h.e.z);
        return h;
    }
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
    if (h.solved && loggingOn()) MT_LOG("boat %s: hull %.0f x %.0f x %.0f cm", objName(classOf(v)).c_str(), 2 * h.e.x, 2 * h.e.y, 2 * h.e.z);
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
    }
    if (it->second <= 0) return -1;
    unsigned char r[0x10] = {0};
    api->process_event(e, fGetRPM, r);
    float rpm; memcpy(&rpm, r + oRpmRet, 4);
    double k = rpm / (it->second * (kFullRev > 0.1 ? kFullRev : 1));  // the revs an engine actually reaches flat out = full push
    k = k < 0 ? 0 : k > 1 ? 1 : k;
    return k * k;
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

// Lights follow the engine (the user: "flipping lights depending if the engine's on or off"): on the moment the
// ignition goes on, off when it goes off. Only on the change, so the light switch still works in between.
static uintptr_t fIgnition, fToggleLights, blCDO;
static int oIgnRet = -1;
static std::unordered_map<uintptr_t, int> ignitionWas;
static bool lightsFollow = true;
static void lightsWithEngine(uintptr_t v) {
    if (!lightsFollow || !fIgnition || !fToggleLights || !blCDO || oEngComp < 0) return;
    uintptr_t e = get<uintptr_t>(v + oEngComp);
    if (!e) return;
    unsigned char r[0x10] = {0};
    api->process_event(e, fIgnition, r);
    int on = r[oIgnRet < 0 ? 0 : oIgnRet] ? 1 : 0;
    auto it = ignitionWas.find(v);
    if (it == ignitionWas.end()) { ignitionWas[v] = on; return; }  // first sight: leave the lights as they are
    if (it->second == on) return;
    it->second = on;
    struct { uintptr_t actor; bool en; } p = {v, on != 0};
    api->process_event(blCDO, fToggleLights, &p);
    MT_LOG("boat %s: engine %s, lights %s", objName(classOf(v)).c_str(), on ? "on" : "off", on ? "on" : "off");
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
    struct { uintptr_t cls; uintptr_t data; int num, max; } p = {cLightComp, 0, 0, 0};
    api->process_event(v, fCompsByClass, &p);
    int done = 0;
    for (int i = 0; p.data && i < p.num && i < 64; i++) {
        uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
        if (!c || objName(c).rfind("HeadLight", 0) != 0) continue;
        float in = get<float>(c + oIntensity) * (float)kHeadBoost;
        api->process_event(c, fSetIntensity, &in);
        done++;
    }
    MT_LOG("boat %s: %d headlight(s) x%.1f", objName(classOf(v)).c_str(), done, kHeadBoost);
}

// Idle governor (2026-11-11: the ship's 600 rpm MaK dies at idle whatever its IdleThrottle; the tug's 1600 rpm one
// idles). While the ignition is on and the revs sag under [Boats] IdleShare of the limit (0.3), the plugin opens the
// throttle just enough to hold them there; the driver's own throttle wins whenever it is higher.
static uintptr_t fGetThr, fSetThr;
static double kIdleShare = 0.3;
// [Boats.<Class>] <key>: a per-boat number over the [Boats] one (2026-11-13: the ship's 600 rpm MaK stalls long before
// 0.3 of its limit, ~117 rpm; it needs IdleShare 0.8, ~312 rpm, over its 285 rpm starter speed).
static std::unordered_map<uintptr_t, double> idleShares;
static double classNum(uintptr_t cls, const wchar_t* key, double def) {
    std::string bare = objName(cls);
    if (bare.size() > 2 && bare.compare(bare.size() - 2, 2, "_C") == 0) bare.resize(bare.size() - 2);
    wchar_t b[64] = {0};
    GetPrivateProfileStringW((L"Boats." + std::wstring(bare.begin(), bare.end())).c_str(), key, L"", b, 64, iniPath(INI).c_str());
    return b[0] ? _wtof(b) : def;
}
// Returns whether it had to push (the revs under idle): the caller only calls it every frame while that is so.
static bool idleGovernor(uintptr_t v) {
    if (kIdleShare <= 0 || !fGetThr || !fSetThr || !fIgnition || oEngComp < 0) return false;
    uintptr_t e = get<uintptr_t>(v + oEngComp);
    if (!e) return false;
    unsigned char r[0x10] = {0};
    api->process_event(e, fIgnition, r);
    if (!r[oIgnRet < 0 ? 0 : oIgnRet]) return false;
    double ps = propShare(v);  // (rpm/limit)^2
    if (ps < 0) return false;
    double share = sqrt(ps);
    auto is = idleShares.find(classOf(v));
    if (is == idleShares.end()) is = idleShares.emplace(classOf(v), classNum(classOf(v), L"IdleShare", kIdleShare)).first;
    double idle = is->second;
    if (share >= idle || share < 0.02) return false;  // above idle, or not turning at all (starting: the starter's job)
    float want = (float)((idle - share) * 4);
    want = want > 1 ? 1 : want < 0.05f ? 0.05f : want;
    float cur = 0;
    api->process_event(e, fGetThr, &cur);
    if (cur < want) api->process_event(e, fSetThr, &want);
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
static int oPawnCtrl = -1;  // Pawn.Controller: none = nobody drives it
static void noTcs(uintptr_t v) {
    if (oTcsMin < 0) return;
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
        struct { uintptr_t cls; uintptr_t data; int num, max; } p = {cSceneComp, 0, 0, 0};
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
    rot[1] = fmod(rot[1] + kRadarRpm * 6 * dt, 360);
    alignas(16) unsigned char q[0x200] = {0};
    memcpy(q + pRotIn, rot, 24);
    api->process_event(it->second.o, fSetRelRot, q);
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
        struct { uintptr_t cls; uintptr_t data; int num, max; } p = {cSceneComp, 0, 0, 0};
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
    int lit = !running ? 0 : alternate ? beaconCycle(now_s) : (fmod(now_s, kBeaconPeriod) < 0.2 ? 1 : 0);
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
    std::string& was = ownerSeen[v];
    if (was == b) return;
    was = b;
    Vec at = vec(v, fLoc);
    MT_LOG("owner %s #%d at %.0f %.0f %.0f: %s", objName(classOf(v)).c_str(), get<int>(v + L().obj_index), at.x, at.y, at.z, b);
}

// Centre of mass on the keel line (the user, 2026-11-12: the ship listed; buoyancy should come from the hull, not from
// how the collision pieces happen to sit). The hull box lifts symmetrically, so a body whose mass centre sits off to one
// side lists by that much. Once per boat: the sideways part of the offset is nudged away, the rest left as built.
static uintptr_t fGetCom, fSetCom;
static int oBodyInst = -1, oNudge = -1, pComBone = -1, pComRet = -1, pSetOff = -1, pSetBone = -1;
static std::unordered_map<uintptr_t, int> centred;
static void centreMass(uintptr_t v, uintptr_t root, Vec loc, Vec r) {
    int idx = get<int>(v + L().obj_index, -1);
    auto it = centred.find(v);
    if (it != centred.end() && it->second == idx) return;
    centred[v] = idx;
    if (!fGetCom || !fSetCom || oBodyInst < 0 || oNudge < 0 || pComRet < 0 || pSetOff < 0) return;
    unsigned char p[0x40] = {0};
    api->process_event(root, fGetCom, p);
    Vec com; memcpy(&com, p + pComRet, 24);
    double side = dot(com + loc * -1, r);
    if (fabs(side) < 3) return;  // under 3 cm: nothing to do
    Vec nudge = get<Vec>(root + oBodyInst + oNudge);
    nudge.y -= side;  // component space: +Y is the vehicle's right, the same axis as r
    unsigned char q[0x40] = {0};
    memcpy(q + pSetOff, &nudge, 24);
    api->process_event(root, fSetCom, q);
    MT_LOG("boat %s: centre of mass %.0f cm to the %s, moved onto the keel line", objName(classOf(v)).c_str(), fabs(side), side > 0 ? "right" : "left");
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
        struct { uintptr_t cls; uintptr_t data; int num, max; } p = {cSceneComp, 0, 0, 0};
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
        struct { uintptr_t data; int num, max; bool reset, recurse; } q = {0, 0, 0, true, true};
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
    struct { uintptr_t cls; uintptr_t data; int num, max; } p = {cSceneComp, 0, 0, 0};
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
    struct { uintptr_t cls; uintptr_t data; int num, max; } q = {cSeat, 0, 0, 0};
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
    api->process_event(pawn, fTeleport, p);
    Vec l = local(v, to), was = local(v, me);
    MT_LOG("seat exit fix: player was dropped at %.1f %.1f %.1f, put by the seat at %.1f %.1f %.1f (boat frame, m)", was.x, was.y, was.z, l.x, l.y, l.z);
    return true;
}
struct Where { uintptr_t veh = 0, seat = 0; bool driving = false; };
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

static void probeInteract(uintptr_t pawn) {
    if (!kInteractProbe || !loggingOn() || oIxTarget < 0 || oIxList < 0 || !cCharacter || !pawn || !api->is_a(classOf(pawn), cCharacter)) return;
    struct { uintptr_t data; int num, max; } a = get<decltype(a)>(pawn + oIxTarget + oIxList);
    std::vector<uintptr_t> now;
    for (int i = 0; a.data && i < a.num && i < 16; i++) now.push_back(get<uintptr_t>(a.data + 8ull * i));
    static bool keyWas;
    bool key = ((GetAsyncKeyState('E') | GetAsyncKeyState('F')) & 0x8000) != 0;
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
static int oTcsStr = -1, oEscStr = -1;
static bool kAssistsOff = true, assistsHeld;
static float heldTcs, heldEsc;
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
        heldTcs = get<float>(us + oTcsStr); heldEsc = get<float>(us + oEscStr);
        swprintf_s(b, L"%g,%g", heldTcs, heldEsc);
        iniSet(INI, L"Boats", L"AssistsHeld", b, true);
        float zero = 0;
        wr(us + oTcsStr, &zero, 4); wr(us + oEscStr, &zero, 4);
        MT_LOG("aboard: traction control %.2f and stability control %.2f off", heldTcs, heldEsc);
    } else {
        wr(us + oTcsStr, &heldTcs, 4); wr(us + oEscStr, &heldEsc, 4);
        iniSet(INI, L"Boats", L"AssistsHeld", L"", true);
        MT_LOG("ashore: traction control %.2f and stability control %.2f back", heldTcs, heldEsc);
    }
    assistsHeld = boat;
}
// At start: a hold left by a crash is put back (only where the setting still reads 0, so a change since stays).
static void restoreHeldAssists() {
    std::wstring h = iniGet(INI, L"Boats", L"AssistsHeld");
    float t, e;
    if (h.empty() || swscanf_s(h.c_str(), L"%f,%f", &t, &e) != 2) return;
    uintptr_t us = settingsObj();
    if (!us || oTcsStr < 0 || oEscStr < 0) return;
    if (get<float>(us + oTcsStr) == 0) wr(us + oTcsStr, &t, 4);
    if (get<float>(us + oEscStr) == 0) wr(us + oEscStr, &e, 4);
    iniSet(INI, L"Boats", L"AssistsHeld", L"", true);
    MT_LOG("assists put back from the last session: traction %.2f, stability %.2f", t, e);
}

static uintptr_t cPlayerCtrl;
static bool simulatesHere(uintptr_t v) {
    uintptr_t pc = oMoveOwner >= 0 ? get<uintptr_t>(v + oMoveOwner) : 0;
    // Only a real player controller counts as the movement owner (2026-11-13 18:48: alone on a listen server, a respawned
    // tug's owner field held something that was not the local controller, and the boat was left unfloated).
    if (pc && cPlayerCtrl && !api->is_a(classOf(pc), cPlayerCtrl)) pc = 0;
    if (pc && fIsLocalCtrl) { bool local = false; api->process_event(pc, fIsLocalCtrl, &local); return local; }
    if (!fHasAuth) return true;  // shortcut: function missing (renamed in an update) -> the old single-player behaviour
    bool auth = false; api->process_event(v, fHasAuth, &auth);
    return auth;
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
            struct { uintptr_t data; int num, max; bool reset, recurse; } q = {0, 0, 0, true, true};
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
    return 0;
}

static void deckLights(uintptr_t v) {
    if (!fIsVis || !fSetVis || !fCompsByClass || !cLightComp) return;
    int idx = get<int>(v + L().obj_index, -1);
    auto it = qxLights.find(v);
    if (it == qxLights.end() || (!it->second.deck.empty() && it->second.deck[0].o && !alive(it->second.deck[0]))) {
        QxLights q;
        struct { uintptr_t cls; uintptr_t data; int num, max; } p = {cLightComp, 0, 0, 0};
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
static uintptr_t cCargoSpace;
static int oLoadedType = -1, oLoadedVol = -1, oDumpVol = -1;
static double kTankFill = 60;
static std::unordered_map<uintptr_t, Ref> waterTank;  // vehicle -> its "WaterTank" (o 0 = it has none)
static void fillTank(uintptr_t v) {
    if (!cCargoSpace || oLoadedType < 0 || oLoadedVol < 0 || oDumpVol < 0 || kTankFill <= 0) return;
    auto it = waterTank.find(v);
    if (it == waterTank.end() || (it->second.o && !alive(it->second))) {
        Ref t{-1, 0};
        struct { uintptr_t cls; uintptr_t data; int num, max; } p = {cCargoSpace, 0, 0, 0};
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
        struct { uintptr_t cls; uintptr_t data; int num, max; } p = {cSceneComp, 0, 0, 0};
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
    bool asleep = false, idling = false, floodRead = false;
    const char* why = nullptr;
    double capsizedSince = 0, flood = 0, outSince = 0, lastSub = 0;  // flooding: 0 dry .. 1 full of water
    double floatingSince = 0;  // when this plugin last began floating it without a break (0: not floating it now)
    Vec floatedFrom{};         // where that was: capsize is judged only once it has moved 20 m across from here
};
// Flooding (the user, 2026-11-13): a boat that truly capsizes -- past ~100 degrees, in the water, for [Boats]
// CapsizeSeconds (5) straight, not a roll that comes back -- fills with water: its lift drains over [Boats]
// FloodSeconds (60, for a 40 t boat; sqrt of its weight, so the ship ~3 min, a small boat seconds) down to
// FloodedLift (0.6 of its weight), so it goes to the sea floor. No righting help while flooded. It stays flooded --
// saved in boats.ini [Flooded] by Net_VehicleId -- until it is pulled fully out of the water for 3 s; then it drains.
static double kCapsizeSecs = 5, kFloodSecs = 60, kFloodedLift = 0.6, kCapsizeAfterM = 20;
static int oNetVehId = -1;
static std::unordered_map<uintptr_t, BoatRun> runs;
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
    if (why) { Vec at = vec(v, fLoc); MT_LOG("boat %s at %.0f %.0f %.0f: not floated -- %s", objName(classOf(v)).c_str(), at.x, at.y, at.z, why); }
}
static void sail(uintptr_t v) {
    if (!simulatesHere(v)) { stopped(v, "simulated elsewhere (its driver's machine)"); return; }
    BoatRun& br = runs[v];
    bool house = now_s - br.house >= 0.1 || now_s < br.house;
    if (house) {
        br.house = now_s;
        br.nearM = nearestPlayerM(vec(v, fLoc));
        deckLights(v);
        noTcs(v);
        lightsWithEngine(v);
        boostHeadlights(v);
        probeOwner(v);
        dumpLayout(v);
    }
    // The idle governor: checked 10 times a second; only while the revs sag under idle does it push every frame (the
    // game sets the engine's throttle from the pedal each frame, so a push 10x a second barely lands). Engine off, or
    // revs above idle -- most of the time -- it costs nothing per frame.
    if (house || br.idling) br.idling = idleGovernor(v);
    bool isNear = br.nearM < kNearM;
    if (isNear && house) probeCannon(v);
    if (isNear || house) blinkBeacons(v);
    if (isNear) spinRadar(v);
    if (br.asleep) {  // stays asleep until a player comes near, someone drives it, or its body is woken
        if (!house) return;
        bool driven = oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl);
        uintptr_t rt = 0; api->process_event(v, fRoot, &rt);
        bool awake = false;
        if (rt && fBodyAwake) { unsigned char q[0x10] = {0}; api->process_event(rt, fBodyAwake, q); awake = q[off(fBodyAwake, "ReturnValue")] != 0; }
        if (br.nearM > kFarSleepM && !driven && !awake) return;
        br.asleep = false; br.settledSince = 0;
        MT_LOG("boat %s: awake again (%s)", objName(classOf(v)).c_str(), driven ? "driven" : awake ? "knocked" : "a player came near");
    }
    const Tune T = tuneFor(classOf(v));
    double kTilt = T.tilt, kUp = T.up;
    const double kBuoy = T.buoy * kBuoyScale * T.scale * ballastOf(v), kRight = T.right, kThrust = T.thrust, kReverse = T.reverse, kRudder = T.rudder, kFwd = T.fwd,
                 kSide = T.side, kTurn = T.turn;
    // in water at all? the game keeps the water bodies a vehicle overlaps
    uintptr_t arr = get<uintptr_t>(v + oWater);
    int n = get<int>(v + oWater + 8);
    uintptr_t body = arr && n > 0 ? get<uintptr_t>(arr) : 0, bodyComp = 0;
    if (!body) {  // a dealer display or a parked boat may overlap nothing: fall back to the sea (2026-11-11, Daza)
        body = alive(oceanRef) ? oceanRef.o : 0;
        static DWORD told;
        if (loggingOn() && GetTickCount() - told > 3000) {
            told = GetTickCount();
            Vec at = vec(v, fLoc);
            MT_LOG("boat %s at %.0f %.0f %.0f: the game lists no water around it, %s", objName(classOf(v)).c_str(), at.x, at.y, at.z, body ? "using the sea" : "no sea loaded");
        }
        if (!body) return;
        // 2026-11-12: a dealer's preview boat sits at the world origin, 220 m over the sea; it is not afloat, leave it
        Vec at = vec(v, fLoc), sea = vec(body, fLoc);
        if (fabs(at.z - sea.z) > 3000) { stopped(v, "over 30 m from the sea level (on land, or a dealer preview)"); return; }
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
    centreMass(v, root, loc, r);
    auto world = [&](double x, double y, double z) { return loc + f * x + r * y + u * z; };
    const double g = 980, m = mass.ret;
    // Lift comes from the hull, not from what is aboard (2026-11-13: lift was m*g*k with m the body's current mass,
    // cargo included, so a load lifted itself and never sank the boat deeper, while cargo resting on deck as its own
    // actor was not counted at all). m0: the lightest the boat has been -- its own weight -- so a load sits it lower,
    // and the reserve is (Buoyancy - 1) x its own weight: about 34 t for the tug, several hundred for the ship.
    auto& lm = lightestMass[v];
    int vi = get<int>(v + L().obj_index, -1);
    if (lm.first != vi || lm.second <= 0 || m < lm.second) lm = {vi, m};  // a new boat at a reused address starts afresh
    const double m0 = lm.second;
    if (kFarSleepM > 0 && fSleepBody && br.nearM > kFarSleepM && !(oPawnCtrl >= 0 && get<uintptr_t>(v + oPawnCtrl))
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
            br.flood = 1;
            MT_LOG("boat %s #%lld: still flooded from before -- it stays down until pulled out of the water", objName(classOf(v)).c_str(), id);
        }
    }
    // Judged only after 10 s of being floated without a break (2026-11-13 18:01: a tug that had just loaded read as
    // upside down while it rose off the sea floor, was flagged flooded and spent the whole session sunk).
    // Not by time but by distance (the user, 2026-11-13): judged only once it has moved more than [Boats]
    // CapsizeAfterMeters (20) across -- forwards, back or sideways; rising or sinking does not count -- from where the
    // plugin began floating it. A boat that loads lying wrong, or rises off the sea floor, is not "capsized".
    if (br.floatingSince == 0) { br.floatingSince = now_s; br.floatedFrom = loc; }
    double mx = loc.x - br.floatedFrom.x, my = loc.y - br.floatedFrom.y;
    bool settledIn = sqrt(mx * mx + my * my) > kCapsizeAfterM * 100;
    if (br.flood < 1) {
        bool capsized = settledIn && u.z < -0.17 && br.lastSub > 0.2;  // past ~100 degrees (its own up vector), in the water
        if (br.flood > 0) br.flood += dt / (kFloodSecs * sqrt(m0 / 40000 > 0.01 ? m0 / 40000 : 0.01));  // once started it keeps filling
        else if (capsized) {
            if (br.capsizedSince == 0) br.capsizedSince = now_s;
            if (now_s - br.capsizedSince > kCapsizeSecs) {
                br.flood = 1e-6;
                long long id = oNetVehId >= 0 ? get<long long>(v + oNetVehId) : 0;
                if (id > 0) iniSet(INI, L"Flooded", std::to_wstring(id).c_str(), L"1", true);
                MT_LOG("boat %s #%lld: capsized -- flooding over ~%.0f s; it will sink", objName(classOf(v)).c_str(), id,
                       kFloodSecs * sqrt(m0 / 40000 > 0.01 ? m0 / 40000 : 0.01));
            }
        } else br.capsizedSince = 0;
        if (br.flood > 1) br.flood = 1;
    }
    const double liftK = kBuoy * (1 - br.flood) + kFloodedLift * br.flood;
    double sub = 0;
    // Six columns through the whole box, floor to roof. Each lifts by the share of it under the surface, at the middle
    // of that submerged part: as the hull heels, the lift moves to the low side and rights it (2026-11-11: lifting at
    // floor points only floated a car upside down just as happily as upright).
    static const double X[3] = {0.8, 0, -0.8}, Y[2] = {0.8, -0.8};
    for (double xs : X)
        for (double ys : Y) {
            Vec a = world(h.c.x + h.e.x * xs, h.c.y + h.e.y * ys, h.c.z - h.e.z);
            Vec b = world(h.c.x + h.e.x * xs, h.c.y + h.e.y * ys, h.c.z + h.e.z);
            if (a.z > b.z) std::swap(a, b);
            double sz, span = b.z - a.z;
            if (span < 1 || !cachedSurface(v, bodyComp, world(h.c.x, h.c.y, h.c.z), (a + b) * 0.5, sz)) continue;
            double d = (sz - a.z) / span;
            d = d < 0 ? 0 : d > 1 ? 1 : d;
            sub += d / 6;
            if (d > 0) impulse(root, {0, 0, m0 * g * liftK * d / 6}, a + (b + a * -1) * (d / 2));
        }
    static std::unordered_map<uintptr_t, DWORD> toldAt;  // per boat: with one shared clock only the first boat was ever logged
    DWORD& told = toldAt[v];
    if (loggingOn() && GetTickCount() - told > 1000) {
        told = GetTickCount();
        double lim = 0, rpm = rpmNow(v, &lim);
        MT_LOG("boat %s: %.0f%% under, %.0f km/h (ahead %.1f), throttle %.2f brake %.2f steer %.2f, mass %.0f kg, gear %+d, prop %.2f, engine %s %.0f/%.0f rpm, pump %s %.2f; game surface z %.0f..%.0f", objName(classOf(v)).c_str(),
               100 * sub, sqrt(dot(vel, vel)) * 0.036, dot(vel, f) * 0.036, get<float>(v + oThrottle), get<float>(v + oBrake), get<float>(v + oSteer), m, gearDir(v), propShare(v),
               engineRunning(v) ? "on" : "off", rpm, lim, oPtoOn >= 0 && get<uint8_t>(v + oPtoOn) ? "ON" : "off", oPtoThr >= 0 ? get<float>(v + oPtoThr) : -1.0f, gameLo, gameHi);
        gameLo = 1e18; gameHi = -1e18;
    }
    if (sub <= 0) return;
    Vec mid = world(h.c.x, h.c.y, h.c.z);
    Vec rel = vel;  // the water's own vertical motion is not drag: damp the hull against the moving surface
    rel.z -= swellRate(mid.x, mid.y);
    double vf = dot(vel, f), vs = dot(vel, r), vu = dot(rel, u);
    double w = sub > 0.5 ? 1 : sub * 2;  // the drag of a hull that sits in the water, not of one barely touching it
    // Towed (the user, 2026-11-13: "it's all water", a tug should pull a boat easily): nobody aboard driving it and its
    // engine off, its fore-and-aft drag is [Boats] TowedDrag of the usual (0.3). Side drag stays: that is what makes it follow.
    double fwdDrag = kFwd;
    if (kTowedDrag < 1 && oPawnCtrl >= 0 && !get<uintptr_t>(v + oPawnCtrl) && !engineRunning(v)) fwdDrag *= kTowedDrag;
    impulse(root, f * (-m * fwdDrag * w * vf) + r * (-m * kSide * w * vs) + u * (-m * kUp * w * vu), mid);
    if (fAngVel && fAngImp) {
        unsigned char p[0x40] = {0};
        api->process_event(root, fAngVel, p);
        Vec om; memcpy(&om, p + 8, 24);
        unsigned char q[0x40] = {0};
        Vec yaw{0, 0, om.z}, tilt{om.x, om.y, 0};  // roll and pitch damped harder than turning: what keeps a small hull from flopping
        Vec dv = yaw * (-kTurn * w * dt) + tilt * (-kTilt * w * dt);
        memcpy(q, &dv, 24);
        q[32] = 1;  // bVelChange: a rate, whatever the mass
        api->process_event(root, fAngImp, q);
    }
    // the little help the user asked for: a pull back upright while in the water, stronger the further it leans --
    // but only while it is still upright-ish. Full to 60 degrees of heel, fading to nothing at 90; a capsized boat
    // stays capsized (the user, 2026-11-13: "it doesn't automatically come back by itself ... you have to figure it
    // out"). The old roll-it-over-when-on-its-roof branch is gone.
    double fade = u.z <= 0 ? 0 : u.z >= 0.5 ? 1 : u.z / 0.5;
    // salvage: flooded and pulled fully out of the water for 3 s -> drained, floats again
    br.lastSub = sub;
    if (br.flood > 0) {
        if (sub < 0.02) {
            if (br.outSince == 0) br.outSince = now_s;
            if (now_s - br.outSince > 3) {
                br.flood = 0; br.capsizedSince = 0; br.outSince = 0;
                long long id = oNetVehId >= 0 ? get<long long>(v + oNetVehId) : 0;
                if (id > 0) iniSet(INI, L"Flooded", std::to_wstring(id).c_str(), L"", true);
                MT_LOG("boat %s #%lld: pulled out of the water -- drained, it floats again", objName(classOf(v)).c_str(), id);
            }
        } else br.outSince = 0;
        fade = 0;  // no righting help for a flooded boat
    }
    if (fAngImp && kRight > 0 && fade > 0) {
        Vec ax{u.y, -u.x, 0};  // up x world up: the axis that turns the car's up towards the sky
        unsigned char q[0x40] = {0};
        Vec dv = ax * (kRight * w * dt * fade);
        memcpy(q, &dv, 24);
        q[32] = 1;
        api->process_event(root, fAngImp, q);
    }
    // propeller and rudder at the stern, a third of the hull's height under the deck line's bottom
    float thr = get<float>(v + oThrottle), st = get<float>(v + oSteer);
    Vec stern = world(h.c.x - h.e.x * 0.9, h.c.y, h.c.z - h.e.z * 0.6);
    // the gearbox picks the way the propeller turns: a reverse gear (negative ratio) backs as hard as ahead, neutral
    // idles (2026-11-11: throttle in R drove it forwards). The brake does nothing -- a boat has none; you stop by
    // going astern. The user, same day: "reverse should literally be the same", "brakes that do nothing".
    int dir = gearDir(v);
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
    if (mag < kIdleCreep) mag = kIdleCreep;
    double input = dir * mag;
    double push = input * kThrust * propFactor(v) * m0 * g * w;  // the engine does not grow with the load
    if (push != 0) impulse(root, f * push, stern);
    double bite = 0.25 + fabs(thr) + fabs(vf) / 1500;
    if (st != 0) impulse(root, r * (-st * kRudder * m0 * g * w * bite), stern);
}

// Launch point: Ctrl+Shift+F<Hotkey> saves where the vehicle you drive is (once, afloat in a harbour), Ctrl+Alt+F<Hotkey>
// puts the vehicle you drive there, 3 m up, facing the saved way, still, and in boat mode -- how a boat that spawns on
// land at a dealer gets to the sea.
static void beep(int hz, int n) {
    struct B { int hz, n; };
    CloseHandle(CreateThread(nullptr, 0, [](LPVOID p) -> DWORD { auto b = (B*)p; for (int i = 0; i < b->n; i++) { Beep(b->hz, 120); Sleep(60); } delete b; return 0; }, new B{hz, n}, 0, nullptr));
}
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

static void launch(uintptr_t v, bool save) {
    Vec here = vec(v, fLoc);
    if (save) {
        Vec rot = vec(v, fRot);
        auto ps = points();
        size_t i = 0;
        while (i < ps.size() && dist2(ps[i].at, here) > 30000.0 * 30000.0) i++;
        if (i == ps.size()) {
            if (ps.size() >= 20) { MT_LOG("launch points: 20 saved already"); beep(300, 2); return; }
            ps.push_back({});
        }
        ps[i] = {here, rot.y};
        savePoints(ps);
        MT_LOG("launch point %zu of %zu saved: %.0f %.0f %.0f, yaw %.0f", i + 1, ps.size(), here.x, here.y, here.z, rot.y);
        beep(1500, 2);
        return;
    }
    LPoint lp;
    if (!nearestPoint(here, lp)) { MT_LOG("launch: no launch point saved yet (Ctrl+Shift+F8 afloat in a harbour)"); beep(300, 2); return; }
    Vec to = lp.at;
    to.z += 300;
    // The hull, not the origin: the ship's actor origin sits in its tower (2026-11-15), so teleporting the origin to
    // the point would put the hull 55 m away. The offset is the hull's own centre in the boat's frame, turned by the
    // saved heading.
    {
        Tune T = tuneFor(classOf(v));
        if (T.hull) {
            Vec c = (T.lo + T.hi) * 0.5;
            double a = lp.yaw * 3.14159265358979 / 180.0, cs = cos(a), sn = sin(a);
            to.x += c.x * cs - c.y * sn;
            to.y += c.x * sn + c.y * cs;
            to.z += c.z;
        }
    }
    unsigned char p[0x40] = {0};
    Vec rot{0, lp.yaw, 0};
    memcpy(p, &to, 24); memcpy(p + 24, &rot, 24);
    api->process_event(v, fTeleport, p);
    uintptr_t root = 0;
    api->process_event(v, fRoot, &root);
    if (root && fSetVel && api->is_a(classOf(root), cPrim)) { unsigned char q[0x30] = {0}; api->process_event(root, fSetVel, q); }
    marked[v] = get<int>(v + L().obj_index, -1);
    MT_LOG("launch: %s to %.0f %.0f %.0f (%s)", objName(classOf(v)).c_str(), to.x, to.y, to.z, p[48] ? "ok" : "the game refused");
    beep(p[48] ? 1200 : 300, p[48] ? 1 : 2);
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
static int onClientSpawn(uintptr_t, uintptr_t, void* parms, void*) {
    unsigned char* P = (unsigned char*)parms;
    Vec at; memcpy(&at, P + 8, 24);
    bool armed = takeArmed();
    if (loggingOn()) MT_LOG("client spawn request vehicle %lld at %.0f %.0f %.0f%s", *(long long*)P, at.x, at.y, at.z, armed ? " (armed)" : "");
    // A spawn or summon is a fresh boat (the user, 2026-11-13: a spawned boat went straight to the bottom -- it was
    // still marked flooded from sinking earlier). Its flooding is cleared, as if pulled out of the water.
    if (long long id = *(long long*)P; id > 0 && !iniGet(INI, L"Flooded", std::to_wstring(id).c_str()).empty()) {
        iniSet(INI, L"Flooded", std::to_wstring(id).c_str(), L"", true);
        MT_LOG("vehicle %lld spawned again: its flooding is cleared", id);
    }
    if (long long id = *(long long*)P; id > 0 && oNetVehId >= 0)  // the same boat moved rather than respawned
        for (auto& [k, br] : runs)
            if (get<long long>(k + oNetVehId) == id && br.flood > 0) { br.flood = 0; br.capsizedSince = 0; br.outSince = 0; }
    if (!armed) return 0;
    LPoint lp;
    if (!nearestPoint(at, lp)) { MT_LOG("summon armed, but no launch point saved"); return 0; }
    Vec to = lp.at; to.z += 300;
    Vec rot{0, lp.yaw, 0};
    memcpy(P + 8, &to, 24); memcpy(P + 32, &rot, 24);
    MT_LOG("summon moved to the launch point %.0f %.0f %.0f", to.x, to.y, to.z);
    return 0;
}
static int onSpawn(uintptr_t, uintptr_t, void* parms, void*) {
    if (oSpKey < 0) {
        uintptr_t st = api->find_object("ScriptStruct", "MTVehicleSpawnParams", "/Script/MotorTown");
        if (!st) return 0;
        oSpKey = off(st, "VehicleKey"); oSpLoc = off(st, "AbsoluteLocation"); oSpRot = off(st, "Rotation");
        if (oSpKey < 0 || oSpLoc < 0 || oSpRot < 0) { oSpKey = -2; return 0; }
    }
    if (oSpKey < 0) return 0;
    unsigned char* P = (unsigned char*)parms;
    std::string key = lower(name(*(uint32_t*)(P + oSpKey)));
    bool boat = false;
    for (auto& w : words) if (!w.empty() && key.find(w) != std::string::npos) boat = true;
    Vec at; memcpy(&at, P + oSpLoc, 24);
    if (loggingOn()) MT_LOG("spawn request %s at %.0f %.0f %.0f%s", key.c_str(), at.x, at.y, at.z, boat ? " (a boat)" : "");
    if (!boat && takeArmed()) boat = true;
    if (!boat) return 0;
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

static void tick(void*) {
    std::lock_guard<std::mutex> g(lock);
    InterlockedExchange(&queued, 0);
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    dt = last.QuadPart ? (double)(now.QuadPart - last.QuadPart) / hz.QuadPart : 0;
    dt = dt > 0.05 ? 0.05 : dt;
    last = now;
    now_s = (double)now.QuadPart / hz.QuadPart;
    static uintptr_t wavesFor;
    if (alive(oceanRef) && wavesFor != oceanRef.o) {
        wavesFor = oceanRef.o;
        bool ok = sea::load(oceanRef.o);
        MT_LOG(ok ? "sea: following the game's %zu waves" : "sea: no wave list on the ocean (%zu): own swell", sea::list.size());
        if (ok) sea::logList();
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
    }
    if (LONG hk = InterlockedExchange(&hotkey, 0)) {
        struct { uintptr_t ctx; int i; uintptr_t ret; } p = {alive(ctxVeh) ? ctxVeh.o : 0, 0, 0};
        if (p.ctx) api->process_event(gameplayCDO, fPawn, &p);
        bool inVeh = p.ret && api->is_a(classOf(p.ret), cVeh);
        if ((hk == 4 || hk == 5) && inVeh) {
            Tune T = tuneFor(classOf(p.ret));
            double b = ballastOf(p.ret) + (hk == 4 ? -0.05 : 0.05), lo = ballastMin(T.buoy);
            b = b < lo ? lo : b > 1 ? 1 : b;
            ballast[p.ret] = b;
            MT_LOG("ballast %s: lift %.0f%%, floats with %.0f%% under", objName(classOf(p.ret)).c_str(), 100 * b, 100 / (T.buoy * b));
            beep(hk == 4 ? 700 : 1100, 1);
            return;
        }
        if ((hk == 2 || hk == 3) && inVeh) { launch(p.ret, hk == 2); return; }
        if (hk == 3 && p.ret) {  // on foot: the next summon goes to the nearest launch point, whatever the vehicle
            armedUntil = GetTickCount() + 60000;
            MT_LOG("summon armed: the next vehicle you summon in 60 s goes to the nearest launch point");
            beep(1500, 3);
            return;
        }
        // The plain Ctrl+F8 "boat mode" toggle is gone (the user, 2026-11-13: boats must not have any toggle for
        // floating). A boat always floats; Ctrl+Shift/Alt+F8 (launch point) above stay.
    }
    refreshPlayers();
    static double pawnAt;
    if (fPawn && alive(ctxVeh) && (now_s - pawnAt >= 0.1 || now_s < pawnAt)) {  // player-side checks: 10 a second
        pawnAt = now_s;
        struct { uintptr_t ctx; int i; uintptr_t ret; } pp = {ctxVeh.o, 0, 0};
        api->process_event(gameplayCDO, fPawn, &pp);
        if (kInteractProbe) probeInteract(pp.ret);
        probeSeats(pp.ret);
        static bool restored;
        if (!restored) { restored = true; restoreHeldAssists(); }
        uintptr_t pc = pp.ret;
        holdAssists(pc && api->is_a(classOf(pc), cVeh) && (isBoatClass(classOf(pc)) || marked.count(pc)));
    }
    serverTestSpawn();
    if (dt <= 0) return;
    for (auto& r : listed) if (alive(r)) sail(r.o);
    for (auto it = marked.begin(); it != marked.end();) {
        if (!alive({it->second, it->first})) { it = marked.erase(it); continue; }  // gone
        sail(it->first); ++it;
    }
}

static DWORD WINAPI pump(LPVOID) {
    for (;;) {
        bool any;
        { std::lock_guard<std::mutex> g(lock); any = !listed.empty() || !marked.empty() || hotkey; }
        if (any && api->game_thread_ready() && !InterlockedCompareExchange(&queued, 1, 0)) api->run_on_game_thread(tick, nullptr);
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
    if (cVeh) { oWater = off(cVeh, "WaterBodies"); oThrottle = off(cVeh, "Throttle"); oBrake = off(cVeh, "Brake"); oSteer = off(cVeh, "Steer"); }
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
        if (!cE || oEngComp < 0 || oRpmRet < 0 || oEPRet < 0 || oMaxRpm < 0) MT_LOG("engine revs not readable: thrust follows the throttle");
        fIgnition = api->find_object("Function", "IsIgnitionOn", "MTEngineComponent");
        if (fIgnition) oIgnRet = off(fIgnition, "ReturnValue");
        fToggleLights = api->find_object("Function", "ToggleLightComponents", "MTBlueprintLibrary");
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
        fCompLoc = api->find_object("Function", "K2_GetComponentLocation", "SceneComponent");
        fAttachParent = api->find_object("Function", "GetAttachParent", "SceneComponent");
        cCharacter = api->find_object("Class", "MTCharacter", "/Script/MotorTown");
        cInteractable = api->find_object("Class", "MTInteractableComponent", "/Script/MotorTown");
        if (cCharacter) oIxTarget = off(cCharacter, "LC_InteractionTarget");
        if (uintptr_t st = api->find_object("ScriptStruct", "MTCharacterInteractionTarget", "/Script/MotorTown")) oIxList = off(st, "Interactables");
        if (cInteractable) oIxInteractor = off(cInteractable, "LC_Interactor");
        oVehCands = off(cVeh, "LC_InteractionCandidates");
        if (uintptr_t st = api->find_object("ScriptStruct", "MTInteractionCandidate", "/Script/MotorTown")) { int sz = get<int>(st + L().struct_child_props + 8); if (sz > 0) candStride = sz; }
        kInteractProbe = iniInt(INI, L"Boats", L"InteractProbe", 0) != 0;  // a diagnostic: off unless asked for
        kFarSleepM = iniNum(INI, L"Boats", L"FarSleepMeters", 500);
        kNearM = iniNum(INI, L"Boats", L"NearMeters", 500);
        fGetPC = api->find_object("Function", "GetPlayerController", "GameplayStatics");
        if (uintptr_t cC = api->find_object("Class", "Controller", "/Script/Engine")) oCtrlPawn = off(cC, "Pawn");
        fSleepBody = api->find_object("Function", "PutRigidBodyToSleep", "PrimitiveComponent");
        fBodyAwake = api->find_object("Function", "IsAnyRigidBodyAwake", "PrimitiveComponent");
        kIdleCreep = iniNum(INI, L"Boats", L"IdleCreep", 0.25);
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
            oTcsStr = off(cUS, "TractionControllStrength"); oEscStr = off(cUS, "StabilityControllStrength");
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
        cLightComp = api->find_object("Class", "LightComponent", "/Script/Engine");
        fSetIntensity = api->find_object("Function", "SetIntensity", "LightComponent");
        uintptr_t cLB = api->find_object("Class", "LightComponentBase", "/Script/Engine");
        if (cLB) oIntensity = off(cLB, "Intensity");
        kHeadBoost = iniNum(INI, L"Boats", L"HeadlightBoost", 3);
        fIsVis = api->find_object("Function", "IsVisible", "SceneComponent");
        fSetRelRot = api->find_object("Function", "K2_SetRelativeRotation", "SceneComponent");
        if (fSetRelRot) pRotIn = off(fSetRelRot, "NewRotation");
        if (cSceneComp) oRelRot = off(cSceneComp, "RelativeRotation");
        kRadarRpm = iniNum(INI, L"Boats", L"RadarRpm", 24);
        kBeaconFlash = iniNum(INI, L"Boats", L"BeaconFlash", 0.1);
        kBeaconPause = iniNum(INI, L"Boats", L"BeaconPause", 5);
        kBeaconFlashes = iniInt(INI, L"Boats", L"BeaconFlashes", 1);
        oHeadArr = off(cVeh, "Headlights"); oInteriorArr = off(cVeh, "InteriorLights");
        cInteriorLight = api->find_object("Class", "MTVehicleInteriorLight", "/Script/MotorTown");
        if (cInteriorLight) oILOn = off(cInteriorLight, "bLightOn");
        cCargoSpace = api->find_object("Class", "MTVehicleCargoSpaceComponent", "/Script/MotorTown");
        if (cCargoSpace) { oLoadedType = off(cCargoSpace, "Net_LoadedItemType"); oLoadedVol = off(cCargoSpace, "Net_LoadedItemVolume"); oDumpVol = off(cCargoSpace, "DumpVolume"); }
        kTankFill = iniNum(INI, L"Boats", L"TankFillSeconds", 60);
    }
    if (fIsSim) oSimRet = off(fIsSim, "ReturnValue");
    if (fSurface) { oSurfOut = off(fSurface, "OutWaterSurfaceLocation"); oSurfIncl = off(fSurface, "bIncludeDepth"); }
    uintptr_t need[] = {cVeh, fLoc, fFwd, fRight, fUp, fVel, fRoot, fMass, fImpulse, fWake, fIsSim, fBodyComp, fSurface, fPawn, gameplayCDO, fBounds, cWaterBody, cWaterBodyComp, cPrim, fTeleport, fRot};
    bool ok = oWater >= 0 && oThrottle >= 0 && oBrake >= 0 && oSteer >= 0 && oImpLoc >= 0 && oSimRet >= 0 && oSurfOut >= 0 && oBOrg >= 0 && oBExt >= 0;
    for (uintptr_t p : need) ok = ok && p;
    if (!ok) { MT_LOG("FAILED: functions or fields not found -- no boats"); return 0; }
    QueryPerformanceFrequency(&hz);
    CloseHandle(CreateThread(nullptr, 0, pump, nullptr, 0, nullptr));
    CloseHandle(CreateThread(nullptr, 0, [](LPVOID) -> DWORD {
        static const char* fn[] = {"ServerSpawnVehicle"}, *fc[] = {"ClientSpawnVehicle"};
        bool a = false, b = false;
        for (int i = 0; i < 600 && !(a && b); i++) {
            if (!a && api->watch_functions(fn, 1, onSpawn, nullptr)) { a = true; MT_LOG("watching vehicle summons (server)"); }
            if (!b && api->watch_functions(fc, 1, onClientSpawn, nullptr)) { b = true; MT_LOG("watching vehicle summons (client)"); }
            if (!(a && b)) Sleep(500);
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
        if (beat % 300 == 0 || (!alive(ctxVeh) && beat % 60 == 0)) {  // ~5 s: the listed boat classes, and a world object
            std::vector<Ref> v;
            Ref any{};
            // Per class, decided once (the performance research, 2026-11-10: is_a on every one of ~680k objects every
            // pass is what made the Suspension scan cost a second). 0 not a vehicle, 1 a vehicle, 2 a boat.
            // A class whose boat row was not loaded yet stays undecided (3) and is asked again.
            static std::unordered_map<uintptr_t, char> kind;
            for (int i = 0, n = api->num_objects(); i < n; i++) {
                uintptr_t o = api->object(i);
                if (!o) continue;
                uintptr_t c = classOf(o);
                auto it = kind.find(c);
                char k;
                if (it != kind.end() && it->second != 3) k = it->second;
                else {
                    k = !api->is_a(c, cVeh) ? 0 : isBoatClass(c) ? 2 : vehTable ? 1 : 3;
                    kind[c] = k;
                }
                if (k == 0 || isCDO(o)) continue;
                if (!any.o) any = {i, o};
                if (k == 2) v.push_back({i, o});
            }
            sea::resolveClasses();  // the water's classes: found here, on this thread, never on the game's
            sea::waterSubsystem();
            sea::scanSeaMeshes();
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
            ctxVeh = any;
            oceanRef = sea;
        }
        bool k = (GetAsyncKeyState(VK_CONTROL) & 0x8000) && (GetAsyncKeyState(VK_F1 + key - 1) & 0x8000);
        if (k && !down) InterlockedExchange(&hotkey, (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 2 : (GetAsyncKeyState(VK_MENU) & 0x8000) ? 3 : 1);
        down = k;
        bool ctl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        bool pd = ctl && (GetAsyncKeyState(VK_NEXT) & 0x8000), pu = ctl && (GetAsyncKeyState(VK_PRIOR) & 0x8000);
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
}

int BoatsInit(const MtApi* a) {
    if (!attach(a)) return 1;
    if (iniDisabled(INI)) return 0;
    demo();
    kBuoy = iniNum(INI, L"Boats", L"Buoyancy", 3.5);
    kRight = iniNum(INI, L"Boats", L"Righting", 2);
    kSwell = iniNum(INI, L"Boats", L"Swell", 90);
    kWaveScale = iniNum(INI, L"Boats", L"WaveScale", 1);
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
    wchar_t buf[512] = {0};
    GetPrivateProfileStringW(L"Boats", L"Vehicles", L"\x01", buf, 512, iniPath(INI).c_str());
    if (buf[0] == 1) { wcscpy_s(buf, L"tugboat|ferry|boat_|ship_|containership"); iniSet(INI, L"Boats", L"Vehicles", buf); }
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
