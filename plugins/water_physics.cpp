// Water Physics -- ordinary vehicles (cars, trucks) in the water. Part of mt_plugin_BoaterTown.dll (sea.cpp starts it).
//
// History (what cost frames before, and why this file looks the way it does):
//  - v1 (Nov 2026): every vehicle near sea level paid a GetActorBounds every frame or two; "land lower than the sea"
//    counted as water, so parked cars were woken and pushed every frame. Fixed then with a per-car doze timer.
//  - 30 Nov - 21 Dec: splash + wake + bow spray against the drawn sea, floating only with a hand-set SeaLevel (off by
//    default). Still walked EVERY vehicle every 16 ms on the game thread, and asked SeaIsBoat for each -- a class-name
//    string build + lower + substring search per vehicle per frame -- plus a K2_GetActorLocation per vehicle per
//    doze. A car's trail laid a wake point every 3 m with a 10 s life: one car could hold all 32 wake slots.
//  - 0.7.21: boats.cpp makes the ocean ignore the Vehicle channel (OceanIgnoresVehicles), so the game's own flat-sea
//    reaction no longer reaches any vehicle at sea -- cars at sea fell through the water at full gravity.
//
// 23 Dec 2026 (carwater), the user: drag that slows a car progressively, a splash by speed and mass, wakes on the
// surface, a splash when it jumps out, slow settling to the bottom by weight (never deleted: a winch gets it back),
// splashes in lakes/rivers too -- and "as fast as possible".
//
// Design (cost is per vehicle STATE, not per vehicle):
//  - Broad pass, 4 times a second, over the vehicle list (refreshed every 5 s on the plugin's own thread): one memory
//    read of the root component's world position (ComponentToWorld, checked once against K2_GetActorLocation) and of
//    the WaterBodies count. No engine calls. Only a vehicle within ~7 m over the drawn sea (sea::surface, the same
//    height the swim and the boats use) or one the game lists in a lake/river becomes a CANDIDATE.
//  - Candidate: looked at 10 times a second (bounds once, mass every 3 s). Under the surface it is confirmed by ONE
//    downward trace (at most 2 a second): the ground under it must lie at or below the flat sea level and 40 cm under
//    the drawn surface -- low land, beaches under a drawn crest, tunnels stay dry.
//  - Wet, simulated on this machine: every frame 2 reads (velocity, angular velocity) + 4 impulses at the footprint's
//    corners (lift x local depth, drag on each corner's own velocity, so pitch and roll are damped too). Lift starts
//    at Buoyancy x weight and floods over SinkSeconds down to a residual set by mass (1 t: 0.9, 16 t: 0.42), so a car
//    floats briefly, then sinks at ~65 cm/s (1.5 t), a 16 t truck at ~2.2 m/s.
//  - Settled on the bottom (still for 2 s): no pushes at all, looked at twice a second; moved again (a winch) it wakes.
//  - Effects (every machine but a dedicated server, any vehicle, at 10 Hz): entry splash (spray round the footprint, a
//    foam ring, an impact ring) by speed and mass, bow spray and a rate-limited trail while driving, an exit splash by
//    weight. Lakes/rivers: the spray only, at their own height (the wake rings are the ocean material's).
//  - Physics only where the vehicle is simulated (its movement owner, else the authority); never a boat (the Sea half
//    floats those), never an AI-driven vehicle (the Mangalia link's traffic runs under the sea floor on purpose).
//    Lakes/rivers keep the game's own reaction (they still list vehicles); no physics from here there.
// Settings: water_physics.ini [WaterPhysics] Physics (1), Effects (1), Buoyancy (1.5), SinkSeconds (20), Drag (0.6 /s),
// QuadDrag (0.0015 per cm/s), VerticalDrag (2.5 /s).
// shortcut: one surface sample per car (its middle) -- a car on a steep crest tips by its corners' depth only, fine at car size.
// shortcut: the game has no puddle water bodies in 0.7.21 (Jeju imports only Ocean/Lake/River), so no puddle splashes.

#include <algorithm>
#include <cmath>
#include <mutex>
#include <utility>
#include <unordered_map>
#include <vector>
#include "../include/mt_plugin.hpp"
#include "nan_guard.hpp"
#include "sea_waves.hpp"   // sea::surface / sea::base: inline, shared with boats.cpp and swim.cpp

using namespace mt;

extern "C" int SeaIsBoat(uintptr_t veh);
extern "C" void SeaWakeSplashSized(double x, double y, double impact, double radiusCm);
extern "C" void SeaWakeTrail(uintptr_t who, double x, double y, double vx, double vy, double widthCm);
extern "C" void SeaSprayFootprint(double x, double y, double fx, double fy, double hl, double hw, double k);
extern "C" void SeaSpray(double x, double y, double k);
extern "C" double SeaSplashK(double impact);
extern "C" void SeaSprayAtZ(double x, double y, double z, double k);
extern "C" void SeaImpactRing(double x, double y, double L, double B, double impact);

namespace waterphysics {

struct Vec { double x, y, z; };
static Vec operator+(Vec a, Vec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static Vec operator-(Vec a, Vec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static Vec operator*(Vec a, double k) { return {a.x * k, a.y * k, a.z * k}; }
static Vec cross(Vec a, Vec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static double len(Vec a) { return sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
static double clamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }
struct Ref { int index; uintptr_t ptr; };
static bool alive(const Ref& r) { return r.ptr && api->object(r.index) == r.ptr; }

static uintptr_t fLoc, fFwd, fRight, fVel, fAngVel, fRoot, fMass, fImpulse, fIsSim, fCompBounds, fTrace, fHasAuth, fIsLocalCtrl,
                 fBodyComp, fSurface, fDedi, kslCDO, cVeh, cAICtl, cPlayerCtrl, cOcean;
static int oRoot = -1, oWater = -1, oCtl = -1, oMoveOwner = -1, oImpLoc = -1, oAngRet = -1, oSimRet = -1, oMassRet = -1,
           oCbComp = -1, oCbOrg = -1, oCbExt = -1, oTrCtx = -1, oTrS = -1, oTrE = -1, oTrCh = -1, oTrSelf = -1, oTrHit = -1, oTrRet = -1,
           oHitImp = -1, oSurfIn = -1, oSurfOut = -1, oSurfIncl = -1;
static bool kPhysics = true, kEffects = true;
static double kBuoy = 1.5, kSink = 20, kDrag = 0.6, kQuad = 0.0015, kVz = 2.5;
static int rawPose = -1;      // -1 unchecked, 1 read ComponentToWorld from memory, 0 ask the engine
static int dedicated = -1;

enum State { Near, Wet, Settled };
struct Car {
    int idx = -1; State st = Near;
    bool open = false;                  // an open steel frame (the rescue cage): no air in it, so it sinks at once, and little drag
    bool skip = false;                  // a boat or AI-driven: nothing from here
    bool geom = false; double a = 200, b = 90, hz = 70; Vec c{};   // half extents (fwd, right, up) and middle, in the root's frame
    double mass = 0, massAt = -1e9;
    double next = 0, traceAt = -1e9, outSince = -1, stillSince = -1, farSince = -1;
    double simAt = -1e9, madeAt = 0; bool sim = false;
    double soak = 0, fxAt = 0, trailAt = 0, sprayAt = 0;
    bool sawDry = false;                // seen above the water first: only then is going under an ENTRY (a splash)
    uintptr_t lake = 0; double lakeZ = 0, lakeAt = -1e9;   // a lake/river body (component) and its surface
    Vec vel{};
};
static std::unordered_map<uintptr_t, Car> cars;
static std::vector<Ref> vehicles;
static std::mutex lock;
static double now, dt, broadAt, trailAnyAt;
static LARGE_INTEGER lastTick, hz;
static volatile LONG queued, anyActive;

static Vec callVec(uintptr_t obj, uintptr_t fn) { Vec v{}; api->process_event(obj, fn, &v); return v; }

struct Pose { Vec p, f, r, u; };
// The root's ComponentToWorld (FTransform, doubles): rotation quat at +0x220, translation at +0x240 -- where the game's
// own code reads it (boats.cpp wsDetour). Checked against the engine on the first vehicle; any mismatch -> engine calls.
static bool poseOf(uintptr_t v, uintptr_t root, Pose& P) {
    if (rawPose == 1 && root) {
        double q[4]; Vec t;
        if (!rd(root + 0x220, q, sizeof q) || !rd(root + 0x240, &t, sizeof t)) return false;
        const double x = q[0], y = q[1], z = q[2], w = q[3];
        P.p = t;
        P.f = {1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y)};
        P.r = {2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x)};
        P.u = {2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)};
        return std::isfinite(t.z);
    }
    P.p = callVec(v, fLoc); P.f = callVec(v, fFwd); P.r = callVec(v, fRight); P.u = cross(P.f, P.r);
    return true;
}
static void checkRawPose(uintptr_t v, uintptr_t root) {
    rawPose = 1;
    Pose raw;
    bool ok = poseOf(v, root, raw);
    const Vec loc = callVec(v, fLoc), f = callVec(v, fFwd);
    ok = ok && len(raw.p - loc) < 1 && len(raw.f - f) < 0.01;
    rawPose = ok ? 1 : 0;
    MT_LOG("water physics: vehicle pose read %s", ok ? "from memory (ComponentToWorld)" : "through the engine (ComponentToWorld did not match)");
}
static double rootZ(uintptr_t v, uintptr_t root, double& x, double& y) {
    if (rawPose == 1) { Vec t = get<Vec>(root + 0x240); x = t.x; y = t.y; return t.z; }
    Vec l = callVec(v, fLoc); x = l.x; y = l.y; return l.z;
}

static bool simulatesHere(uintptr_t v) {   // as boats.cpp: the movement owner's machine, else the authority
    uintptr_t pc = oMoveOwner >= 0 ? get<uintptr_t>(v + oMoveOwner) : 0;
    if (pc) { int ix = get<int>(pc + L().obj_index, -1); if (ix < 0 || api->object(ix) != pc) pc = 0; }
    if (pc && cPlayerCtrl && !api->is_a(classOf(pc), cPlayerCtrl)) pc = 0;
    if (pc && fIsLocalCtrl) { bool local = false; api->process_event(pc, fIsLocalCtrl, &local); return local; }
    if (!fHasAuth) return true;
    bool auth = false; api->process_event(v, fHasAuth, &auth);
    return auth;
}
static bool aiDriven(uintptr_t v) {
    uintptr_t c = oCtl >= 0 ? get<uintptr_t>(v + oCtl) : 0;
    return c && cAICtl && api->is_a(classOf(c), cAICtl);
}
static bool isCage(uintptr_t v) { return objName(classOf(v)).find("RescueCage") != std::string::npos; }
// The root body's own box in its frame, from its world bounds and yaw (boats.cpp hullOf); once, when first a candidate.
static void measure(uintptr_t v, uintptr_t root, const Pose& P, Car& k) {
    unsigned char b[0x60] = {0};
    memcpy(b + oCbComp, &root, 8);
    api->process_event(kslCDO, fCompBounds, b);
    Vec org, ext; memcpy(&org, b + oCbOrg, 24); memcpy(&ext, b + oCbExt, 24);
    if (ext.x <= 10 || ext.y <= 10 || ext.z <= 10 || ext.x > 3000 || ext.y > 3000) return;
    const double c = fabs(P.f.x), s = fabs(P.f.y), det = c * c - s * s;
    const Vec d = org - P.p;
    k.c = {d.x * P.f.x + d.y * P.f.y + d.z * P.f.z, d.x * P.r.x + d.y * P.r.y + d.z * P.r.z, d.x * P.u.x + d.y * P.u.y + d.z * P.u.z};
    if (fabs(det) > 0.3) { k.a = (ext.x * c - ext.y * s) / det; k.b = (ext.y * c - ext.x * s) / det; }
    if (fabs(det) <= 0.3 || k.a < 30 || k.b < 30) { const double m = (ext.x < ext.y ? ext.x : ext.y) / 1.2; k.a = m * 1.6; k.b = m * 0.7; }
    if (k.b > k.a) std::swap(k.a, k.b);   // shortcut: assumes vehicles are longer than wide (all MT vehicles are)
    k.hz = ext.z * 0.9;   // the box includes mirrors/antennas; a bit under is the body
    k.geom = true;
}
// The ground under a point: Visibility trace down, the vehicle itself ignored. -1e18 = nothing within 50 m.
static double groundUnder(uintptr_t v, Vec at) {
    alignas(16) unsigned char q[0x400] = {0};
    const Vec s{at.x, at.y, at.z + 100}, e{at.x, at.y, at.z - 5000};
    memcpy(q + oTrCtx, &v, 8); memcpy(q + oTrS, &s, 24); memcpy(q + oTrE, &e, 24);
    if (oTrCh >= 0) q[oTrCh] = 0;   // Visibility
    if (oTrSelf >= 0) q[oTrSelf] = 1;
    api->process_event(kslCDO, fTrace, q);
    if (!q[oTrRet]) return -1e18;
    Vec p; memcpy(&p, q + oTrHit + oHitImp, 24);
    return p.z;
}
// The lake or river the game lists the vehicle in (the ocean never: it ignores vehicles), 0 = none.
static uintptr_t lakeOf(uintptr_t v) {
    if (oWater < 0 || get<int>(v + oWater + 8) <= 0) return 0;
    uintptr_t body = get<uintptr_t>(get<uintptr_t>(v + oWater));
    if (!body || (cOcean && api->is_a(classOf(body), cOcean))) return 0;
    return body;
}
static double lakeSurface(uintptr_t body, Vec at) {
    uintptr_t bc = 0;
    api->process_event(body, fBodyComp, &bc);
    if (!bc) return -1e18;
    unsigned char p[0x80] = {0};
    memcpy(p + oSurfIn, &at, 24);
    if (oSurfIncl >= 0) p[oSurfIncl] = 0;
    api->process_event(bc, fSurface, p);
    Vec s; memcpy(&s, p + oSurfOut, 24);
    return s.z != 0 ? s.z : -1e18;
}
static void impulse(uintptr_t root, Vec j, Vec at) {
    if (!nanguard::okD("car impulse", &j.x, 3, 1e13) || !nanguard::okD("car impulse point", &at.x, 3)) return;
    unsigned char parms[0x60] = {0};
    memcpy(parms, &j, 24);
    memcpy(parms + oImpLoc, &at, 24);
    api->process_event(root, fImpulse, parms);
}

static bool effectsHere() { return kEffects && dedicated == 0; }
static double massFactor(double m) { return clamp(pow((m > 0 ? m : 1500) / 1500, 1.0 / 6), 0.8, 1.6); }

static void entrySplash(const Car& k, Vec mid, Vec vel, double surf) {
    if (!effectsHere()) return;
    const double vh = sqrt(vel.x * vel.x + vel.y * vel.y);
    const double impact = sqrt(vel.z * vel.z + 0.25 * vh * vh) * massFactor(k.mass);
    const double kk = SeaSplashK(impact);
    const double fx = vh > 50 ? vel.x / vh : 1, fy = vh > 50 ? vel.y / vh : 0;
    if (k.lake) {   // the spray only, at the lake's own height
        SeaSprayAtZ(mid.x, mid.y, surf, kk);
        SeaSprayAtZ(mid.x + fx * k.a, mid.y + fy * k.a, surf, kk * 1.2);
        return;
    }
    SeaWakeSplashSized(mid.x, mid.y, impact, clamp(sqrt(k.a * k.b) * 0.8, 100, 600));
    SeaSprayFootprint(mid.x, mid.y, fx, fy, k.a, k.b, kk);
    if (impact > 300) SeaImpactRing(mid.x, mid.y, 2 * k.a, 2 * k.b, impact);
    MT_LOG("water physics: splash in, %.1f m/s into the water, %.0f kg, k %.2f", impact / 100, k.mass, kk);
}
static void exitSplash(const Car& k, Vec mid, Vec vel, double surf) {
    if (!effectsHere()) return;
    const double vh = sqrt(vel.x * vel.x + vel.y * vel.y);
    const double impact = sqrt((vel.z > 0 ? vel.z * vel.z : 0) + 0.25 * vh * vh) * massFactor(k.mass);
    const double kk = SeaSplashK(impact) * 0.8;
    if (kk <= 0) return;
    const double fx = vh > 50 ? vel.x / vh : 1, fy = vh > 50 ? vel.y / vh : 0;
    if (k.lake) { SeaSprayAtZ(mid.x - fx * k.a, mid.y - fy * k.a, surf, kk); return; }
    SeaSprayFootprint(mid.x, mid.y, fx, fy, k.a, k.b, kk);
    SeaWakeSplashSized(mid.x, mid.y, impact * 0.7, clamp(sqrt(k.a * k.b) * 0.6, 100, 500));
    MT_LOG("water physics: splash out, %.1f m/s, %.0f kg", impact / 100, k.mass);
}
// Driving through: a bow spray and a sheet off each side (~3 a second a car), a trail point every second (and at most
// 2 a second in all: each lives 10 s, and the wake has 32 slots for every ship, swimmer and splash).
static void wading(uintptr_t v, Car& k, Vec mid, Vec vel, double surf, double bottom) {
    if (!effectsHere()) return;
    const double vh = sqrt(vel.x * vel.x + vel.y * vel.y), depth = surf - bottom;
    if (vh < 150 || depth < 10) return;
    const double fx = vel.x / vh, fy = vel.y / vh, rx = -fy, ry = fx;
    if (now - k.sprayAt > 0.33 && vh > 200) {
        k.sprayAt = now;
        const double kk = clamp(vh / 1500, 0, 1) * clamp(depth / 80, 0, 1) * 0.6;
        const Vec bow{mid.x + fx * k.a, mid.y + fy * k.a, 0}, sl{mid.x + fx * k.a * 0.4 + rx * k.b, mid.y + fy * k.a * 0.4 + ry * k.b, 0},
                  sr{mid.x + fx * k.a * 0.4 - rx * k.b, mid.y + fy * k.a * 0.4 - ry * k.b, 0};
        if (k.lake) { SeaSprayAtZ(bow.x, bow.y, surf, kk); }
        else { SeaSpray(bow.x, bow.y, kk); SeaSpray(sl.x, sl.y, kk * 0.7); SeaSpray(sr.x, sr.y, kk * 0.7); }
    }
    if (!k.lake && now - k.trailAt > 1.0 && now - trailAnyAt > 0.5) {
        k.trailAt = trailAnyAt = now;
        SeaWakeTrail(v, mid.x, mid.y, vel.x, vel.y, 2 * k.b);
    }
}

// 29 Dec 2026 (the user: the rescue cage "shouldn't be buoyant at all"; a diver goes down with it): at its 700 kg it got a car's lift,
// 1.05 x its weight for the first seconds and 0.9 for good. Open steel: 0.13 of its weight, no soaking phase, a grating's drag: about 4 m/s down.
static const double OPEN_LIFT = 0.13, OPEN_VZ = 1.2;
static double liftOf(const Car& k, double m) {
    if (k.open) return OPEN_LIFT;
    const double tf = clamp(kSink * pow(1000 / m, 0.25), 6, 2 * kSink), lamEnd = clamp(0.9 - 0.12 * log2(m / 1000), 0.35, 0.9);
    return k.soak < tf ? kBuoy + (lamEnd - kBuoy) * k.soak / tf : lamEnd;
}
// Lift and drag at the four corners of the footprint, as impulses for this frame.
static void push(uintptr_t root, Car& k, const Pose& P, Vec mid, Vec vel, double surf, bool& still) {
    const double m = k.mass, g = 980;
    Vec w{};
    if (oAngRet >= 0) {
        unsigned char q[0x40] = {0};   // BoneName None
        api->process_event(root, fAngVel, q);
        memcpy(&w, q + oAngRet, 24);
        if (!std::isfinite(w.x + w.y + w.z)) w = {};
    }
    const double hzEff = (std::max)(30.0, k.hz * fabs(P.u.z) + k.a * fabs(P.f.z) * 0.2);
    const double lam = liftOf(k, m), vz = k.open ? OPEN_VZ : kVz;
    const double qm = kQuad * cbrt(1500 / m);
    double sunk = 0;
    for (int i = 0; i < 4; i++) {
        const double sa = i < 2 ? 0.8 * k.a : -0.8 * k.a, sb = (i & 1) ? 0.8 * k.b : -0.8 * k.b;
        const Vec rel = P.f * sa + P.r * sb;
        const Vec p = mid + rel;
        const double d = clamp((surf - (p.z - hzEff)) / (2 * hzEff), 0, 1);
        sunk += d / 4;
        if (d <= 0) continue;
        const Vec vi = vel + cross(w, rel * (1.0 / 100.0)) * 100.0;   // w rad/s x rel (m) -> m/s, back to cm/s
        const double vih = sqrt(vi.x * vi.x + vi.y * vi.y);
        const double kh = (std::min)(0.8, d * (kDrag + qm * vih) * dt), kz = (std::min)(0.8, d * (vz + qm * fabs(vi.z)) * dt);
        const double mi = m / 4;
        impulse(root, {-mi * kh * vi.x, -mi * kh * vi.y, mi * g * lam * d * dt - mi * kz * vi.z}, p);
    }
    k.soak += dt * sunk;
    still = sunk > 0.9 && len(vel) < 10 && len(w) < 0.05;
}

static void step(uintptr_t v, Car& k) {
    uintptr_t root = get<uintptr_t>(v + oRoot);
    if (!root) return;
    if (rawPose < 0) checkRawPose(v, root);
    Pose P;
    if (!poseOf(v, root, P)) return;
    if (!k.geom) measure(v, root, P, k);
    if (now - k.massAt > 3) {
        k.massAt = now;
        struct { float ret; } ms = {0};
        api->process_event(root, fMass, &ms);
        k.mass = ms.ret > 50 ? ms.ret : 1500;
    }
    const Vec mid = P.p + P.f * k.c.x + P.r * k.c.y + P.u * k.c.z;
    uintptr_t lake = lakeOf(v);
    if (lake != k.lake) { k.lake = lake; k.lakeAt = -1e9; }
    double surf;
    if (lake) {
        if (now - k.lakeAt > 0.25) { k.lakeAt = now; k.lakeZ = lakeSurface(lake, mid); }
        surf = k.lakeZ;
    } else surf = sea::base ? sea::surface(mid.x, mid.y, sea::base) : -1e18;
    const double ext = k.hz * fabs(P.u.z) + k.a * fabs(P.f.z) + k.b * fabs(P.r.z);
    const double bottom = mid.z - ext, top = mid.z + ext;
    const bool under = bottom < surf - 2;

    if (k.st == Near) {
        if (!under) {
            k.sawDry = true;
            if (bottom - surf > 900 || surf < -1e17) { if (k.farSince < 0) k.farSince = now; }
            else k.farSince = -1;
            k.next = now + 0.1;
            return;
        }
        k.farSince = -1;
        bool water = lake != 0;
        if (!water) {   // sea: one trace confirms there is water under it, not land below the drawn crest
            if (now - k.traceAt < 0.5) { k.next = now + 0.1; return; }
            k.traceAt = now;
            const double gz = groundUnder(v, mid);
            water = gz < sea::base + 20 && surf - gz > 40;
        }
        if (!water) { k.next = now + 0.1; return; }
        k.vel = callVec(v, fVel);
        k.st = Wet; k.stillSince = -1; k.outSince = -1;
        if (k.sawDry && top > surf - 300) entrySplash(k, mid, k.vel, surf);   // a car first met under water (the link) makes none
        k.sawDry = true;
    }
    // Wet or Settled
    if (!under) {
        if (k.outSince < 0) k.outSince = now;
        if (now - k.outSince > 0.3) {
            if (top > surf) exitSplash(k, mid, k.vel, surf);
            k.st = Near; k.next = now + 0.1;
        }
    } else k.outSince = -1;

    if (now - k.simAt > 0.5) {
        k.simAt = now;
        unsigned char s[0x20] = {0};
        api->process_event(root, fIsSim, s);
        k.sim = kPhysics && !lake && s[oSimRet] && simulatesHere(v);
    }
    if (k.st == Settled) {
        if (now < k.next) return;
        k.vel = callVec(v, fVel);
        if (len(k.vel) > 25) { k.st = Wet; k.stillSince = -1; } else { k.next = now + 0.5; return; }
    }
    // Wet: physics every frame where simulated; effects at 10 Hz
    if (k.sim && under) {
        k.vel = callVec(v, fVel);
        bool still = false;
        push(root, k, P, mid, k.vel, surf, still);
        if (!still) k.stillSince = -1;
        else if (k.stillSince < 0) k.stillSince = now;
        else if (now - k.stillSince > 2) { k.st = Settled; k.next = now + 0.5; return; }
        k.next = 0;
        anyActive = 1;
    } else k.next = now + 0.1;
    if (now - k.fxAt >= 0.1 && top > surf - 300) {
        k.fxAt = now;
        if (!k.sim) k.vel = callVec(v, fVel);
        wading(v, k, mid, k.vel, surf, bottom);
    }
}

// 4 times a second: who is near the water at all, from memory reads only.
// an aircraft meets the water in the aircraft plugin, part by part
static bool isAircraft(uintptr_t v) {
    typedef int (*Fn)(uintptr_t); static Fn fn = nullptr;
    if (!fn) if (HMODULE m = GetModuleHandleW(L"mt_plugin_AircraftLab.dll")) fn = (Fn)GetProcAddress(m, "BT_IsAircraft");
    return fn && fn(v);
}
static void broad() {
    const double base = sea::base;
    for (auto& r : vehicles) {
        if (!alive(r) || cars.count(r.ptr)) continue;
        uintptr_t root = get<uintptr_t>(r.ptr + oRoot);
        if (!root) continue;
        if (rawPose < 0) checkRawPose(r.ptr, root);
        bool cand = lakeOf(r.ptr) != 0;
        if (!cand && base) {
            double x, y, z = rootZ(r.ptr, root, x, y);
            cand = z < base + 3000 && z > base - 200000 && z - sea::surface(x, y, base) < 700;
        }
        if (!cand) continue;
        Car k; k.idx = r.index; k.madeAt = now;
        k.open = isCage(r.ptr);
        k.skip = SeaIsBoat(r.ptr) || aiDriven(r.ptr) || isAircraft(r.ptr);   // once per candidate, never per frame
        cars.emplace(r.ptr, k);
    }
    for (auto it = cars.begin(); it != cars.end();) {
        Car& k = it->second;
        const bool gone = api->object(k.idx) != it->first;
        const bool drained = k.st == Near && (k.soak -= 0.5 /* 0.25 s x 2: drains twice as fast */) <= 0;
        if (k.soak < 0) k.soak = 0;
        // dropped once well clear for 3 s (a boat/AI record: after 10 s, to look again); re-found by the next pass if it comes back
        if (gone || (k.skip && now - k.madeAt > 10) || (!k.skip && drained && k.farSince >= 0 && now - k.farSince > 3)) it = cars.erase(it);
        else ++it;
    }
}

static void tick(void*) {
    std::lock_guard<std::mutex> g(lock);
    InterlockedExchange(&queued, 0);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    dt = lastTick.QuadPart ? (double)(t.QuadPart - lastTick.QuadPart) / hz.QuadPart : 0;
    dt = dt > 0.05 ? 0.05 : dt;   // a hitch must not land as one huge kick
    lastTick = t;
    now = (double)t.QuadPart / hz.QuadPart;
    if (dedicated < 0 && fDedi && kslCDO && !vehicles.empty() && alive(vehicles[0])) {
        struct { uintptr_t ctx; bool ret; } p = {vehicles[0].ptr, false};
        api->process_event(kslCDO, fDedi, &p);
        dedicated = p.ret ? 1 : 0;
        MT_LOG("water physics: %s", dedicated ? "dedicated server -- physics only, no effects" : "physics + effects");
    }
    if (now - broadAt >= 0.25) { broadAt = now; broad(); }
    anyActive = 0;
    for (auto& [v, k] : cars) {
        if (k.skip || now < k.next) continue;
        step(v, k);
    }
}

// Queues the tick: every frame (16 ms) while a car is being pushed, else 20 times a second (the broad pass runs at 4).
static DWORD WINAPI pump(LPVOID) {
    for (;;) {
        if (api->stopping()) return 0;
        if (api->game_thread_ready() && !InterlockedCompareExchange(&queued, 1, 0)) api->run_on_game_thread(tick, nullptr);
        Sleep(anyActive ? 16 : 50);
    }
}

static DWORD WINAPI run(LPVOID) {
    kPhysics = iniInt(L"water_physics.ini", L"WaterPhysics", L"Physics", 1) != 0;
    kEffects = iniInt(L"water_physics.ini", L"WaterPhysics", L"Effects", 1) != 0;
    kBuoy = iniNum(L"water_physics.ini", L"WaterPhysics", L"Buoyancy", 1.5);
    kSink = (std::max)(1.0, iniNum(L"water_physics.ini", L"WaterPhysics", L"SinkSeconds", 20));
    kDrag = iniNum(L"water_physics.ini", L"WaterPhysics", L"Drag", 0.6);
    kQuad = iniNum(L"water_physics.ini", L"WaterPhysics", L"QuadDrag", 0.0015);
    kVz = iniNum(L"water_physics.ini", L"WaterPhysics", L"VerticalDrag", 2.5);
    QueryPerformanceFrequency(&hz);
    if (!api->wait_engine(INFINITE)) { MT_LOG("water physics: FAILED, no engine"); return 0; }
    auto fn = [](const char* n, const char* c) { return api->find_object("Function", n, c); };
    cVeh = api->find_object("Class", "MTVehicle", "/Script/MotorTown");
    cAICtl = api->find_object("Class", "AIController", "/Script/AIModule");
    cPlayerCtrl = api->find_object("Class", "PlayerController", "/Script/Engine");
    cOcean = api->find_object("Class", "WaterBodyOcean", "/Script/Water");
    fLoc = fn("K2_GetActorLocation", "Actor"); fFwd = fn("GetActorForwardVector", "Actor"); fRight = fn("GetActorRightVector", "Actor");
    fVel = fn("GetVelocity", "Actor"); fRoot = fn("K2_GetRootComponent", "Actor"); fHasAuth = fn("HasAuthority", "Actor");
    fMass = fn("GetMass", "PrimitiveComponent"); fImpulse = fn("AddImpulseAtLocation", "PrimitiveComponent");
    fAngVel = fn("GetPhysicsAngularVelocityInRadians", "PrimitiveComponent"); fIsSim = fn("IsSimulatingPhysics", "SceneComponent");
    fCompBounds = fn("GetComponentBounds", "KismetSystemLibrary"); fTrace = fn("LineTraceSingle", "KismetSystemLibrary");
    fDedi = fn("IsDedicatedServer", "KismetSystemLibrary"); fIsLocalCtrl = fn("IsLocalController", "Controller");
    fBodyComp = fn("GetWaterBodyComponent", "WaterBody"); fSurface = fn("GetWaterSurfaceInfoAtLocation", "WaterBodyComponent");
    kslCDO = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    uintptr_t cActor = api->find_object("Class", "Actor", "/Script/Engine"), cPawn = api->find_object("Class", "Pawn", "/Script/Engine");
    uintptr_t sHit = api->find_object("ScriptStruct", "HitResult", "/Script/Engine");
    oRoot = cActor ? off(cActor, "RootComponent") : -1;
    oCtl = cPawn ? off(cPawn, "Controller") : -1;
    if (cVeh) { oWater = off(cVeh, "WaterBodies"); oMoveOwner = off(cVeh, "Net_MovementOwnerPC"); }
    if (fImpulse) oImpLoc = off(fImpulse, "Location");
    if (fAngVel) oAngRet = off(fAngVel, "ReturnValue");
    if (fIsSim) oSimRet = off(fIsSim, "ReturnValue");
    if (fCompBounds) { oCbComp = off(fCompBounds, "Component"); oCbOrg = off(fCompBounds, "Origin"); oCbExt = off(fCompBounds, "BoxExtent"); }
    if (fTrace) { oTrCtx = off(fTrace, "WorldContextObject"); oTrS = off(fTrace, "Start"); oTrE = off(fTrace, "End"); oTrCh = off(fTrace, "TraceChannel");
                  oTrSelf = off(fTrace, "bIgnoreSelf"); oTrHit = off(fTrace, "OutHit"); oTrRet = off(fTrace, "ReturnValue"); }
    if (sHit) oHitImp = off(sHit, "ImpactPoint");
    if (fSurface) { oSurfIn = off(fSurface, "InLocation"); oSurfOut = off(fSurface, "OutWaterSurfaceLocation"); oSurfIncl = off(fSurface, "bIncludeDepth"); }
    if (oSurfIn < 0) oSurfIn = 0;
    const bool ok = cVeh && kslCDO && fLoc && fFwd && fRight && fVel && fMass && fImpulse && fIsSim && fCompBounds && fTrace && oRoot >= 0 &&
                    oImpLoc >= 0 && oSimRet >= 0 && oCbComp >= 0 && oCbOrg >= 0 && oCbExt >= 0 && oTrCtx >= 0 && oTrS >= 0 && oTrE >= 0 &&
                    oTrHit >= 0 && oTrRet >= 0 && oHitImp >= 0;
    if (!ok) { MT_LOG("water physics: FAILED, functions not found -- vehicles in the water as the game has them"); return 0; }
    if (!(fBodyComp && fSurface && oSurfOut >= 0 && oWater >= 0)) MT_LOG("water physics: lakes/rivers off (water body functions not found) -- the sea only");
    if (oAngRet < 0) MT_LOG("water physics: no angular velocity -- corners damp the car's travel only");
    MT_LOG("water physics: on (physics %d, effects %d, buoyancy %.2f, sink %.0f s, drag %.2f + %.4f |v|, vertical %.2f)",
           kPhysics, kEffects, kBuoy, kSink, kDrag, kQuad, kVz);
    if (!(fBodyComp && fSurface && oSurfOut >= 0)) oWater = -1;

    CloseHandle(CreateThread(nullptr, 0, pump, nullptr, 0, nullptr));
    for (;;) {   // the vehicle list, every 5 s, on this thread (the object walk takes a large part of a second)
        if (api->stopping()) return 0;
        std::vector<Ref> v;
        for (int i = 0, n = api->num_objects(); i < n; i++) {
            uintptr_t o = api->object(i);
            if (o && !isCDO(o) && api->is_a(classOf(o), cVeh)) v.push_back({i, o});
        }
        { std::lock_guard<std::mutex> g(lock); vehicles.swap(v); }
        for (int i = 0; i < 50 && !api->stopping(); i++) Sleep(100);
    }
}

}  // namespace waterphysics

// Started from sea.cpp's PluginInit (the merged Boater Town plugin, 30 Nov 2026).
extern "C" int WaterPhysicsInit(const MtApi* a) {
    if (!attach(a)) return 1;
    if (iniDisabled(L"water_physics.ini")) return 0;
    CloseHandle(CreateThread(nullptr, 0, waterphysics::run, nullptr, 0, nullptr));
    return 0;
}
