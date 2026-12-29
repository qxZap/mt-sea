// How the sea life is spread and how it moves, with no engine in it: boats.cpp draws what this steers,
// tools\sea_life_v2_test.cpp checks it.
//
// 22 Nov 2026, the user: "they pretty much are the same plane ... clusters ... radical movements ... each one has like its
// own trajectory", and the same evening: "sections in which those actually are not even present ... bigger voids from time
// to time ... 1 or like 15 ... or 1,000 ... map, location and time" and "syncing up very well in multiplayer".
//
// So nothing here is accumulated: which shoals exist (spotAt) and where a shoal's centre is (centre) follow from the world
// cell and the server's time alone, and every machine that looks gets the same answer, whenever it arrived. Each fish
// chases its own moving place in the shape, so a late joiner's fish settle into the same places within seconds. Only the
// fright is integrated: fish flee divers and hulls and are pushed out of them, and never push back. A turn reaches the
// fish one after another, which is the wave seen running through a real school.
//
// v2, 26 Nov 2026 (the user: the shoals look too static; they should roam for kilometres, dive and rise). Research:
// dc_work/sealife/SCHOOLING_RESEARCH.md. What changed:
//   currents  each (layer, depth band) has two or three lattices of spots ("frames"). Frame 0 of the fish layers stays
//             put (bait balls, clouds, reef loners). The others drift along a deterministic current: legs of 2-6 km, then
//             a turn of 25-110 deg at a limited rate. A travelling shoal is a spot of a drifting lattice, so finding
//             what is near the eye costs the same as before (the eye is moved into the frame), and every machine agrees.
//   meander   a travelling shoal wanders up to ~40 m off its current, slowly, and dives and rises inside its band.
//   surfacing sharks, the whale, turtles and seals cruise at depth and come up now and then, fin out (surfaceTime).
//   members   boids-lite: separation from and alignment with four neighbours by index (fish sorted in space), the shape
//             stretched along the way it goes, tilted with the climb, breathing; a fright spreads it (flash expansion)
//             and the fish split round the threat (fountain) before they pull back in.
//   species   depthLo/depthHi (m) and cruise (cm/s) bias which species a spot gets; surfaceTime (0..1) as above.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace sealife {

const double PI = 3.14159265358979;

struct V { double x = 0, y = 0, z = 0; };
inline V operator+(V a, V b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V operator-(V a, V b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V operator*(V a, double k) { return {a.x * k, a.y * k, a.z * k}; }
inline double dot(V a, V b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline double len(V a) { return sqrt(dot(a, a)); }
inline double clamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }
inline double wrap(double a) { return a - 2 * PI * floor((a + PI) / (2 * PI)); }
inline double smooth(double x) { x = clamp(x, 0, 1); return x * x * (3 - 2 * x); }

inline uint64_t mix(uint64_t h, int64_t v) {
    h ^= (uint64_t)v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
    return h ^ (h >> 31);
}
struct Rng {
    unsigned s = 1;
    Rng() = default;
    explicit Rng(uint64_t h) : s((unsigned)(h ^ (h >> 32))) { if (!s) s = 1; u(); u(); }
    double u() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (s >> 8) / 16777216.0; }
    double in(double lo, double hi) { return lo + (hi - lo) * u(); }
};

// ini knobs ([SeaLife] Roam, RoamSpeed): set by boats.cpp before the first scan
inline bool roamOn = true;
inline double roamSpeed = 1.0;

// along / across / up: the shape in shoal radii. spacing: gap between fish in body lengths. tall: body height factor.
struct Kind { int nLo, nHi; double lenLo, lenHi, speed, travel, along, across, up, spacing, tall; bool mill; };
enum { BAIT, STREAM, CLOUD, PACK, GROUP, SOLO, TORNADO, RIVER, SHARK, BIG };
static const Kind KINDS[] = {
    {280,  600, 14, 22, 120, 0.35, 1.0, 1.0, 1.3,  2.6, 0.8,  true},    // a bait ball, milling
    {120,  340, 20, 30, 170, 1.00, 2.3, 0.7, 0.5,  2.6, 0.8,  false},   // a stream
    { 40,  120, 30, 45,  80, 0.70, 1.2, 1.2, 0.7,  3.0, 1.35, false},   // a loose cloud of deep-bodied fish
    {  8,   28, 60, 95, 140, 0.80, 1.2, 1.0, 0.7,  2.5, 1.0,  false},   // a pack of big ones
    {  2,   15, 25, 70,  70, 0.80, 1.0, 1.0, 0.6,  3.2, 1.15, false},   // a few together
    {  1,    1, 30, 100, 80, 1.00, 0,   0,   0,    0,   1.15, false},   // one on its own
    {850, 1100, 18, 26, 130, 0.30, 1.3, 1.3, 1.6,  3.6, 0.8,  true},    // the rare huge one: a tornado
    {850, 1100, 18, 26, 170, 0.70, 2.6, 0.9, 0.55, 3.3, 0.8,  false},   // the rare huge one: a river of fish
    {  1,    1, 350, 350, 130, 1.0, 0,  0,   0,    0,   1.0,  false},   // a shark
    {  1,    1, 1100, 1500, 60, 0.9, 0,   0,   0,    0,   1.0,  false},   // a whale: one, with a body of its own
};
// ---- the species ----
// What a fish is: the model, the sizes it is drawn at, and how it is drawn. The list comes from the JSON the plugin
// reads (dc_work/sealife/species.json: every model in the packs, with its own measured length).
//   kind  0 school (a shoal of many, instanced)  1 small (one or a few)  2 shark (the game's swimming fish)
//         3 big (a creature with a body of its own: the boat bounces off it)
//   upright  the mesh stands the right way up (the pack's fish). The game's own SM_Fish_01 lies on its flank.
//   surface  it comes up to swim just under the surface, so its fin breaks the water and can be seen from the boat.
//   axis  which way the length lies: 0 = X, 1 = Y. flip: the head points the other way.
//   depthLo/depthHi  the depth it prefers, m (0/0: anywhere). cruise: how fast it travels, cm/s (0: any).
//   surfaceTime  the share of the time a `surface` one spends up there (-1: by kind; 1: always, as before v2)
struct Species {
    std::string name, mesh, anim;
    double len = 74.4;        // the model's own length, cm
    double height = 0;        // the model's own height, cm; 0: unknown, taken as 0.22 x its length
    double lo = 14, hi = 100; // the sizes it is drawn at, cm
    int kind = 0;
    bool upright = false, surface = false, flip = false;
    double weight = 1;
    int axis = 0;
    double depthLo = 0, depthHi = 0, cruise = 0, surfaceTime = -1;
    double trim = 0;          // deg nose-up the model needs to swim level (the seal's hind end curls up)
};
inline std::vector<Species>& species() { static std::vector<Species> s; return s; }
// The kind of species a shoal of this kind is made of
inline int speciesKind(int kind) {
    switch (kind) {
        case SOLO: case GROUP: return 1;
        case SHARK: return 2;
        case BIG: return 3;
        default: return 0;
    }
}
// How well a species fits a spot: its depth band and its current's speed (cm/s, 0: still water)
inline double fits(const Species& s, double under0, double under1, double speed) {
    double w = s.weight;
    if (s.depthHi > s.depthLo && (under1 < s.depthLo * 100 || under0 > s.depthHi * 100)) w *= 0.03;
    if (s.cruise > 0 && speed > 0) { const double q = log(speed / s.cruise); w *= exp(-2 * q * q); }
    return w;
}
// The species of a kind: the cell's own numbers decide, so every machine picks the same one
inline int pickSpecies(int kind, uint64_t id, double under0 = 0, double under1 = 1e9, double speed = 0) {
    const std::vector<Species>& S = species();
    double total = 0;
    for (const auto& s : S) if (s.kind == kind) total += fits(s, under0, under1, speed);
    if (total <= 0) return -1;
    Rng r(mix(id, 7));
    double x = r.u() * total;
    int last = -1;
    for (size_t i = 0; i < S.size(); i++) {
        if (S[i].kind != kind) continue;
        last = (int)i;
        x -= fits(S[i], under0, under1, speed);
        if (x <= 0) return (int)i;
    }
    return last;
}
// how far a fish this long can be seen at all (about 2 pixels, and the water's murk)
inline double sightFor(int kind, double size, double view) {
    return kind == SHARK || kind == BIG ? view * 0.9 : (std::min)(view * 0.9, 6000 + size * 80);
}
const double MESH_LEN = 74.4;   // SM_Fish_01, and SK_Fish_01 as BP_Fish_01 scales it: the two overlay exactly

// ---- the currents ----
// A frame's drift from server time 0: legs of 2-6 km at the frame's speed, joined by turns at TURN rad/s. Closed form
// per leg, the legs cached per frame (a day of uptime is ~40 legs). Every ERA seconds the chain starts again from 0,
// a jump of the whole frame once in 46 days of uptime.
const double TURN = 0.02, ERA = 4e6;
struct Leg { double t0, T, tau, h0, h1; V at; };
inline V legAt(const Leg& g, double speed, double u, V* vel) {
    const double sg = g.h1 >= g.h0 ? 1 : -1;
    if (u < g.tau) {
        const double h = g.h0 + sg * TURN * u;
        if (vel) *vel = {speed * cos(h), speed * sin(h), 0};
        return g.at + V{(sin(h) - sin(g.h0)), (cos(g.h0) - cos(h)), 0} * (speed / (sg * TURN));
    }
    const V arc = g.tau > 0 ? V{(sin(g.h1) - sin(g.h0)), (cos(g.h0) - cos(g.h1)), 0} * (speed / (sg * TURN)) : V{};
    if (vel) *vel = {speed * cos(g.h1), speed * sin(g.h1), 0};
    return g.at + arc + V{cos(g.h1), sin(g.h1), 0} * (speed * (u - g.tau));
}
inline V drift(uint64_t key, double speed, double t, V* vel = nullptr) {
    if (vel) *vel = V{};
    if (speed <= 0) return V{};
    if (!(t > 0)) t = 0;
    const double era = floor(t / ERA);
    static std::unordered_map<uint64_t, std::vector<Leg>> cache;
    std::vector<Leg>& legs = cache[mix(mix(key, (int64_t)era), (int64_t)(speed * 1000))];   // a leg's length is in seconds at this speed
    if (legs.empty()) {
        Rng r(mix(key, -1));
        const double h = r.in(-PI, PI);
        legs.push_back({era * ERA, r.in(2e5, 6e5) / speed, 0, h, h, V{}});
    }
    while (legs.back().t0 + legs.back().T <= t) {
        const Leg& p = legs.back();
        Rng r(mix(key, (int64_t)legs.size()));
        const double turn = r.in(0.44, 1.92) * (r.u() < 0.5 ? -1 : 1), tau = fabs(turn) / TURN;
        const V at = legAt(p, speed, p.T, nullptr);
        legs.push_back({p.t0 + p.T, (std::max)(r.in(2e5, 6e5) / speed, tau + 60), tau, p.h1, p.h1 + turn, at});
    }
    // the leg t is in: they are in time order
    size_t lo = 0, hi = legs.size() - 1;
    while (lo < hi) { const size_t mid = (lo + hi + 1) / 2; if (legs[mid].t0 <= t) lo = mid; else hi = mid - 1; }
    return legAt(legs[lo], speed, t - legs[lo].t0, vel);
}

// ---- where and when ----
enum { L_SCHOOL, L_SMALL, L_HUGE, L_SHARK, L_BIG, LAYERS };
// a cell's width, the height of its depth bands, how many of them, how many frames, the currents' speeds (cm/s)
struct Layer { double cell, band; int bands, frames; double vLo, vHi; };
static const Layer LAYER[LAYERS] = {{6000, 4000, 15, 3, 45, 120}, {6000, 4000, 15, 3, 30, 80}, {32000, 12000, 1, 2, 50, 100},
                                    {16000, 8000, 5, 2, 70, 120}, {16000, 12000, 4, 2, 90, 160}};
const double LIFE = 1500;                         // seconds a cell keeps what it has, then it draws again
inline double (*densityAt)(double x, double y) = nullptr;   // r8: a multiplier on the school/small spot odds there (boats.cpp: Mangalia's coast)
const double EMPTY = 0.40, RICH = 0.64;           // richness under which there is (almost) nothing, over which there is plenty
inline bool loners(int layer) { return layer >= L_SHARK; }   // they surface from any band
inline bool still(int layer, int f) { return !roamOn || (f == 0 && layer <= L_HUGE); }
inline uint64_t frameKey(int layer, int band, int f) { return mix(mix(mix(0xC0A57, layer), band), f); }
inline double frameSpeed(int layer, int band, int f) {
    if (still(layer, f)) return 0;
    Rng r(frameKey(layer, band, f));
    return r.in(LAYER[layer].vLo, LAYER[layer].vHi) * clamp(roamSpeed, 0.1, 4);
}
// the share of the layer's spots a frame gets
inline double share(int layer, int f) { return LAYER[layer].frames == 3 ? (f == 0 ? 0.4 : 0.3) : 0.5; }

// 0..1, over ~500 m and drifting over ~40 minutes: the empty stretches and the rich ones
inline double richness(double x, double y, double t) {
    const double gx = x / 50000, gy = y / 50000, gt = t / 2400;
    const int64_t ix = (int64_t)floor(gx), iy = (int64_t)floor(gy), it = (int64_t)floor(gt);
    const double fx = smooth(gx - ix), fy = smooth(gy - iy), ft = smooth(gt - it);
    double sum = 0;
    for (int k = 0; k < 8; k++) {
        Rng r(mix(mix(mix(0x5EA11FE, ix + (k & 1)), iy + (k >> 1 & 1)), it + (k >> 2)));
        sum += r.u() * (k & 1 ? fx : 1 - fx) * (k & 2 ? fy : 1 - fy) * (k & 4 ? ft : 1 - ft);
    }
    return sum;
}

struct Spot {
    uint64_t id = 0;
    int kind = 0, n = 0, sp = -1;      // sp: which species of the list
    double x = 0, y = 0, frac = 0;     // x, y: where it is now (at the time it was asked for)
    double under0 = 0, under1 = 0;    // the depth band, cm under the still water
    double bx = 0, by = 0, speed = 0;  // its place in its frame, and the frame's current (0: still)
    uint64_t cur = 0;                  // the frame's current
};
// What a cell of a frame holds at a server time, if anything
inline bool spotAt(int layer, int f, int64_t ix, int64_t iy, int band, double t, Spot& out) {
    const Layer& L = LAYER[layer];
    const uint64_t cell = mix(mix(mix(mix(mix(0xF15A, layer), ix), iy), band), f);
    const double phase = (double)(cell % (uint64_t)LIFE);     // staggered, so the sea never changes all at once
    const int64_t epoch = (int64_t)floor((t + phase) / LIFE);
    const uint64_t id = mix(cell, epoch);
    Rng r(id);
    const double fx = (ix + r.in(0.15, 0.85)) * L.cell, fy = (iy + r.in(0.15, 0.85)) * L.cell, roll = r.u();
    const double top = band == 0 ? 1.4 : 1.0, sh = share(layer, f);   // more of it in the lit water
    const double boost = layer <= L_SMALL && densityAt ? densityAt(fx, fy) : 1;   // r8: 1 everywhere but a boosted area
    static const double MOST[LAYERS] = {0.27, 0.15, 0.6, 0.34, 0.22};
    if (roll >= MOST[layer] * sh * (layer <= L_SMALL ? top : 1) * boost) return false;   // most cells: no richness asked
    const uint64_t key = frameKey(layer, band, f);
    const double speed = frameSpeed(layer, band, f), born = epoch * LIFE - phase;
    const V d0 = drift(key, speed, born), d = drift(key, speed, t);
    // what it is comes from where it was born; whether it is here at all from where it is now, so a shoal never swims
    // into an empty stretch (boats.cpp lets one in view finish being seen first)
    const double born0 = richness(fx + d0.x, fy + d0.y, born), rich = speed > 0 ? richness(fx + d.x, fy + d.y, born) : born0;
    const bool none = rich < EMPTY && boost <= 1, plenty = rich >= RICH, fat = born0 >= RICH;
    const bool stays = still(layer, f);
    int kind;
    if (layer == L_SCHOOL) {
        if (none || roll >= (plenty ? 0.27 : 0.17) * top * sh * boost) return false;
        const double k = r.u();
        if (stays) kind = fat ? (k < 0.75 ? BAIT : CLOUD) : (k < 0.45 ? BAIT : CLOUD);
        else kind = fat ? (k < 0.55 ? STREAM : k < 0.85 ? PACK : CLOUD) : (k < 0.4 ? STREAM : k < 0.8 ? PACK : CLOUD);
    } else if (layer == L_SMALL) {
        if (roll >= (none ? 0.015 : plenty ? 0.15 : 0.11) * top * sh * boost) return false;
        kind = r.u() < 0.45 ? SOLO : GROUP;
    } else if (layer == L_HUGE) {
        if (roll >= (rich < 0.55 ? 0 : plenty ? 0.6 : 0.22) * sh) return false;   // one kind per frame: each half as likely, as before
        kind = stays ? TORNADO : RIVER;
        if (!roamOn) kind = r.u() < 0.5 ? TORNADO : RIVER;
    } else if (layer == L_SHARK) {
        if (roll >= (none ? 0.06 : plenty ? 0.34 : 0.24) * sh) return false;
        kind = SHARK;
    } else {
        if (roll >= (none ? 0.02 : plenty ? 0.22 : 0.10) * sh) return false;   // a whale, a big shark
        kind = BIG;
    }
    const Kind& K = KINDS[kind];
    out.under0 = band * L.band; out.under1 = (band + 1) * L.band;
    out.sp = pickSpecies(speciesKind(kind), id, out.under0, out.under1, speed);
    if (out.sp < 0) return false;                    // no model of that kind: nothing lives here
    out.n = (int)(r.in(K.nLo, K.nHi + 1) * (fat && kind <= STREAM ? 1.3 : 1));   // bigger in the rich places
    out.id = id ? id : 1; out.kind = kind; out.x = fx + d.x; out.y = fy + d.y; out.frac = r.u();
    out.bx = fx; out.by = fy; out.speed = speed; out.cur = key;
    return true;
}
// Every spot whose depth band comes within `view` of the eye
template <class F> void eachSpot(const V& eye, double seaLevel, double t, double view, F&& found) {
    const double under = seaLevel - eye.z;
    for (int layer = 0; layer < LAYERS; layer++) {
        const Layer& L = LAYER[layer];
        int b0 = (int)floor(clamp((under - view) / L.band, 0, L.bands - 1)), b1 = (int)floor(clamp((under + view) / L.band, 0, L.bands - 1));
        if (loners(layer)) b0 = 0;                    // a deep one may be up at the surface
        for (int b = b0; b <= b1; b++)
            for (int f = 0; f < L.frames; f++) {
                const V d = drift(frameKey(layer, b, f), frameSpeed(layer, b, f), t);
                const double ex = eye.x - d.x, ey = eye.y - d.y;   // the eye in the frame
                const int64_t x0 = (int64_t)floor((ex - view) / L.cell), x1 = (int64_t)floor((ex + view) / L.cell);
                const int64_t y0 = (int64_t)floor((ey - view) / L.cell), y1 = (int64_t)floor((ey + view) / L.cell);
                for (int64_t ix = x0; ix <= x1; ix++)
                    for (int64_t iy = y0; iy <= y1; iy++) {
                        Spot s;
                        if (!spotAt(layer, f, ix, iy, b, t, s)) continue;
                        const double top = loners(layer) ? 0 : s.under0;
                        const double dx = s.x - eye.x, dy = s.y - eye.y, dz = under < top ? top - under : under > s.under1 ? under - s.under1 : 0;
                        if (dx * dx + dy * dy + dz * dz <= view * view) found(s);
                    }
            }
    }
}

// ---- how it moves ----
struct Threat { V c, e; bool diver = false; };   // ellipsoid half axes; a diver is fled from further off
struct Fish {
    V base, p, v;
    double phase = 0, rate = 1, k = 2, scale = 1, len = 0;   // len: this fish's own length, cm
    double hy = 0, hp = 0;                        // where it points: follows the velocity, never flips
    int actor = -1;                               // the animated fish standing in for it
};

// 1 on the ellipsoid, under 1 inside it
inline double inside(const Threat& t, const V& p) {
    V d = p - t.c;
    return sqrt(d.x * d.x / (t.e.x * t.e.x) + d.y * d.y / (t.e.y * t.e.y) + d.z * d.z / (t.e.z * t.e.z));
}
// a soft ceiling: z itself up to m under hi, then easing in toward hi; dz: how z' scales
inline double softUnder(double z, double hi, double m, double& dz) {
    if (z <= hi - m) return z;
    const double e = exp(-(z - (hi - m)) / m);
    dz *= e;
    return hi - m * e;
}
inline uint32_t morton(const V& b) {   // b in -1..1: fish sorted by it lie near their neighbours by index
    auto q = [](double v) { return (uint32_t)clamp((v + 1) * 127.5, 0, 255); };
    const uint32_t x = q(b.x), y = q(b.y), z = q(b.z);
    uint32_t m = 0;
    for (int i = 0; i < 8; i++) m |= ((x >> i & 1) << (3 * i)) | ((y >> i & 1) << (3 * i + 1)) | ((z >> i & 1) << (3 * i + 2));
    return m;
}

struct Shoal {
    Spot spot;
    int sp = -1;                    // which species of the list this shoal is made of
    V home, c, v;                 // c, v: the centre now, fright included
    double R = 0, up = 0, size = 0, speed = 0, travel = 0;
    double leg = 8, legPhase = 0, amp = 0, rise = 0, axis = 0, spin = 1, heading = 0;
    double top = 0, floorZ = 0, bedWant = 0;
    // v2: the meander off the current (x, y: amplitude cm, rate rad/s, phase), the depth wave, the surfacing cycle
    double mA[2] = {0, 0}, mW[2] = {0, 0}, mP[2] = {0, 0};
    double zA = 0, zW = 0, zP = 0, breathe = 0;
    double surfP = 0, surfW = 0, surfPh = 0, surfRamp = 0, zSurf = 0;
    V shift, shiftV, push;
    double frightAt = -1e9, calmAt = 0;
    std::vector<Fish> fish;

    const Kind& type() const { return KINDS[spot.kind]; }
    bool shark() const { return spot.kind == SHARK; }
    bool big() const { return spot.kind == BIG; }
    bool loner() const { return shark() || big(); }        // one on its own: a shark, a whale
    bool travels() const { return spot.speed > 0; }        // it rides a current
    bool surfaces() const { return surfP > 0; }
    const Species* spc() const {
        const std::vector<Species>& S = species();
        return sp >= 0 && sp < (int)S.size() ? &S[sp] : nullptr;
    }
    double height() const { return R * up; }
    double reach() const { return loner() ? (std::max)(size, 200.0) : (std::max)(size, R * (std::max)(1.0, type().along) * 1.2); }
    double wander() const { return amp + reach(); }       // never further than this from where it is, fright aside

    // Everything that does not depend on the sea floor
    void shape(const Spot& s, double roam) {
        spot = s;
        const Kind& K = type();
        Rng r(mix(s.id, 1));
        sp = s.sp;
        const Species* S = spc();
        size = S ? r.in(S->lo, S->hi) : r.in(K.lenLo, K.lenHi);
        speed = K.speed * r.in(0.85, 1.2); travel = K.travel;
        if (travels()) speed = (std::max)(0.8 * speed, s.speed * 1.1);   // as fast as its current, at least
        R = s.n > 1 ? (std::max)(90.0, K.spacing * size * cbrt(0.239 * s.n)) : 0;
        leg = loner() ? r.in(14, 22) : r.in(6, 12);
        legPhase = r.in(0, leg);
        amp = clamp(speed * travel * leg * 0.75, 120, roam * 1.6);
        axis = r.in(-PI, PI); spin = r.u() < 0.5 ? -1 : 1;
        if (travels()) {                                      // the meander: slow, never faster than a third of its speed
            for (int i = 0; i < 2; i++) {
                mW[i] = 2 * PI / r.in(150, 400);
                mA[i] = (std::min)(r.in(1200, 4000) * (loner() ? 1.5 : 1), 0.3 * speed / mW[i] / 1.414);
                mP[i] = r.in(0, 2 * PI);
            }
            amp = (std::max)(mA[0], mA[1]);
        }
        zW = 2 * PI / r.in(90, 300); zP = r.in(0, 2 * PI); breathe = r.in(0, 2 * PI);
        surfP = 0;
        if (S && S->surface) {
            const double share = S->surfaceTime >= 0 ? S->surfaceTime : big() ? 0.3 : shark() ? 0.2 : 0.35;
            if (share < 1) {
                surfP = big() ? r.in(480, 780) : r.in(500, 1000);
                surfW = surfP * clamp(share, 0.05, 0.6);
                surfPh = r.in(0, surfP);
            }
        }
    }
    double fishHeight() const {
        const Species* S = spc();
        return S && S->upright ? (S->height > 1 ? S->height : 0.22 * S->len) * (size / S->len) : size * type().tall;
    }
    // The water it has at its spot; false: too little
    bool settle(double seaLevel, double ceiling, double bed, double least) {
        const Species* S = spc();
        zA = 0;
        if (S && S->surface) {
            // just under the surface: the fin breaks the water and can be seen from the boat
            const double h = fishHeight();
            // 24 Dec 2026 (the user: every turtle and surfacing shark at the exact same height): up was 0, so a group was a
            // flat sheet (place() z = base.z x height() = 0), every shoal sat on one zSurf, and every deep phase at the band's
            // middle. Now a group has a vertical spread, each shoal its own depth under the trough and its own deep depth.
            Rng r(mix(spot.id, 9));
            up = R > 0 ? (std::min)(type().up, 120.0 / R) : 0;   // spread: at most +-1.2 m round the centre
            rise = 0;
            const double jit = r.in(0, 250);                      // each shoal its own depth under the trough, cm
            zSurf = seaLevel - (0.6 * h + 30) - 1.2 * height();   // r7 (the user): the whole body under the trough, nothing out
            zSurf = (std::max)(zSurf - jit, (std::min)(zSurf, bed + h + 80));   // the jitter never into the bed
            home = {spot.x, spot.y, zSurf};
            top = seaLevel; floorZ = bedWant = bed + 30;
            if (surfaces()) {                                     // and down in its band the rest of the time
                const double want = seaLevel - clamp(spot.under0 + (spot.under1 - spot.under0) * r.in(0.15, 0.85), 800, 6000);
                const double deep = (std::min)(zSurf, (std::max)(want, bed + 300 + h));
                home.z = deep;
                zA = (std::min)((std::min)(0.25 * (zSurf - deep), 800.0), 0.15 * speed / zW);
                const double vz = big() ? 50 : 60;                // rises and dives at this, at most
                surfRamp = clamp(1.5 * (zSurf - deep) / vz, 20, surfW * 0.45);
                if (zSurf - deep < 100) surfP = 0;                // no room under it: it stays up
            }
            return true;
        }
        const double b0 = seaLevel - spot.under0, b1 = seaLevel - spot.under1, clearBed = bed + (loner() ? 500 : 80);
        if (bed > b0 - 200 || ceiling - bed < least || clearBed > ceiling - 100) return false;   // the band is inside the ground, or too shallow
        const double want = type().up;
        double zLo = (std::max)(clearBed, b1), zHi = (std::min)(ceiling, b0);
        zHi = (std::min)(ceiling, (std::max)(zHi, zLo + 2.4 * want * R + 300));
        zLo = (std::max)(clearBed, (std::min)(zLo, zHi - 2.4 * want * R - 300));   // a tall one may reach down out of its band
        up = R > 0 ? (std::min)(want, (zHi - zLo) * 0.4 / (1.2 * R)) : 0;
        const double half = 1.2 * height(), room = (std::max)(0.0, (zHi - zLo) / 2 - half);
        rise = (std::min)((std::min)(room, 350.0), (loner() ? 0.06 : 0.2) * speed * leg);
        home = {spot.x, spot.y, zLo + half + rise + (2 * (room - rise)) * spot.frac};
        // the dive and rise: what room is left round home, slow (a fifth of its speed at most)
        const double free_ = (std::min)(home.z - (zLo + half + rise), (zHi - half - rise) - home.z);
        zA = (std::max)(0.0, (std::min)((std::min)(free_, 1500.0), 0.2 * speed / zW));
        top = ceiling; floorZ = bedWant = bed + 30;
        return true;
    }
    // a new floor under a shoal that travels; false: it does not travel (its floor is the one it settled on)
    bool rebed(double bed) {
        if (!travels()) return false;
        bedWant = bed + 30;
        return true;
    }
    // the surfacing cycle: 0 down, 1 up; db: its rate
    double surfacing(double t, double& db) const {
        db = 0;
        if (!surfaces()) return 0;
        const double u = fmod(t + surfPh, surfP), r = surfRamp;
        if (u < r) { const double x = u / r; db = 6 * x * (1 - x) / r; return smooth(x); }
        if (u < surfW) return 1;
        if (u < surfW + r) { const double x = (u - surfW) / r; db = -6 * x * (1 - x) / r; return 1 - smooth(x); }
        return 0;
    }

    V waypoint(int64_t k) const {
        Rng r(mix(mix(spot.id, 2), k));
        // a long shoal runs back and forth along itself (it need not swing round), the others go round in sharp angles
        const double a = type().along > 1.5 ? axis + (k & 1 ? PI : 0) + r.in(-0.4, 0.4) : axis + spin * 2.4 * (double)(k % 4096) + r.in(-0.7, 0.7);
        const double d = amp * r.in(0.4, 1);
        return home + V{cos(a) * d, sin(a) * d, rise * r.in(-1, 1)};
    }
    double corner(int64_t k) const {                          // half the seconds a turn takes: most of them sudden
        Rng r(mix(mix(spot.id, 3), k));
        if (loner()) return r.in(2.5, 3.5);
        return r.u() < 0.6 ? r.in(0.35, 0.7) : r.in(1.4, 2.5);
    }
    // The centre at a server time, with no fright in it. dir: the way it goes
    void centre(double t, V& p, V& vel, double* dir = nullptr) const {
        if (travels()) {
            V dv;
            const V d = drift(spot.cur, spot.speed, t, &dv);
            const double s0 = mW[0] * t + mP[0], s1 = mW[1] * t + mP[1];
            p = {spot.bx + d.x + mA[0] * sin(s0), spot.by + d.y + mA[1] * sin(s1), home.z};
            vel = {dv.x + mA[0] * mW[0] * cos(s0), dv.y + mA[1] * mW[1] * cos(s1), 0};
            if (dir) *dir = atan2(vel.y, vel.x);
        } else {
            const double tt = t + legPhase;
            const int64_t k = (int64_t)floor(tt / leg);
            const double u = tt - k * leg;
            const V a = waypoint(k), b = waypoint(k + 1), along = (b - a) * (1 / leg);
            const double h0 = corner(k), h1 = corner(k + 1);
            if (dir) *dir = atan2(along.y, along.x);
            if (u < h0) {
                const V before = (a - waypoint(k - 1)) * (1 / leg), turn = along - before;
                p = a + before * u + turn * ((u + h0) * (u + h0) / (4 * h0));
                vel = before + turn * ((u + h0) / (2 * h0));
            } else if (u > leg - h1) {
                const double q = u - leg;
                const V turn = (waypoint(k + 2) - b) * (1 / leg) - along;
                p = b + along * q + turn * ((q + h1) * (q + h1) / (4 * h1));
                vel = along + turn * ((q + h1) / (2 * h1));
            } else {
                p = a + along * u;
                vel = along;
            }
        }
        // dives and rises, and now and then up to the surface
        const double sz = zW * t + zP;
        p.z += zA * (0.7 * sin(sz) + 0.3 * sin(1.7 * sz + 1));
        vel.z += zA * zW * (0.7 * cos(sz) + 0.51 * cos(1.7 * sz + 1));
        double db;
        const double b = surfacing(t, db);
        if (b > 0 || db != 0) { vel.z = vel.z * (1 - b) + (zSurf - p.z) * db; p.z += (zSurf - p.z) * b; }
        // never into the floor it has now, nor through the top: eased, so it never bobs
        if (travels()) {
            double k = 1;
            const double h = 1.2 * height() + (surfaces() ? 0 : 60), lo = floorZ + (loner() ? 470 : 50) + h;
            p.z = -softUnder(-p.z, -lo, 200, k);
            p.z = softUnder(p.z, top - h, 200, k);
            vel.z *= k;
        }
    }

    // a fish's own place in the shape, and how fast that place moves
    V place(const Fish& f, double t, V& moving) const {
        const Kind& K = type();
        moving = V{};
        if (R <= 0) return V{};
        const double age = t - frightAt, spread = age >= 0 && age < 8 ? 1 + 0.5 * exp(-age / 1.5) : 1;   // the flash expansion
        const double Rs = R * spread;
        const double w = K.mill ? spin * 0.8 * speed / R : 0, a = fmod(w * t, 2 * PI), ca = cos(a), sa = sin(a);
        const double bx = f.base.x * ca - f.base.y * sa, by = f.base.x * sa + f.base.y * ca;
        const double wr = f.rate * 0.6, A = (std::min)(0.2 * R, 0.3 * speed / (wr * 1.31)), B = (std::min)(0.2 * height(), 0.15 * speed / wr);
        const double s1 = wr * t + f.phase, s2 = wr * 1.31 * t + f.phase * 2, s3 = wr * 0.77 * t + f.phase * 3;
        // breathing: longer and thinner, then shorter and wider, with a wave of density running along it
        const double br = sin(fmod(0.09 * t, 2 * PI) + breathe), sx = 1 + 0.1 * br, sy = 1 - 0.08 * br;
        double x = bx * Rs * K.along * sx + A * sin(s1) + 0.06 * R * K.along * sin(3 * f.base.x - fmod(0.7 * t, 2 * PI)), y = by * Rs * K.across * sy + A * sin(s2);
        double z = f.base.z * height() * spread + B * sin(s3);
        const double mx = -by * w * R * K.along + A * wr * cos(s1), my = bx * w * R * K.across + A * wr * 1.31 * cos(s2);
        // a travelling school lies along its way and tilts with its climb; a milling one keeps its own axis
        const double frame = travels() && !K.mill ? heading : axis + 0.2 * sin(fmod(0.05 * t, 2 * PI)), cf = cos(frame), sf = sin(frame);
        if (travels()) z += x * clamp(v.z / (std::max)(50.0, sqrt(v.x * v.x + v.y * v.y)), -0.35, 0.35);
        moving = {mx * cf - my * sf, mx * sf + my * cf, B * wr * 0.77 * cos(s3)};
        return {x * cf - y * sf, x * sf + y * cf, z};
    }

    void populate(double t) {
        const Kind& K = type();
        Rng r(mix(spot.id, 4));
        centre(t, c, v, &heading);
        fish.resize(spot.n);
        for (auto& f : fish) {
            f = Fish{};
            if (R > 0) {
                const double z = r.in(-1, 1), a = r.in(-PI, PI), h = sqrt(1 - z * z);
                double d = cbrt(r.u());
                if (K.mill) d = 0.4 + 0.6 * d;                // hollow in the middle
                f.base = {cos(a) * h * d, sin(a) * h * d, z * d};
            }
            f.phase = r.in(0, 2 * PI); f.rate = r.in(0.6, 1.4); f.k = loner() ? 2 : r.in(1.6, 4.5);
            // every fish its own size, so a small one swims next to a big one of the same kind
            const Species* S = spc();
            f.len = S ? r.in(S->lo, S->hi) : size;
            const double model = S ? S->len : MESH_LEN;
            f.scale = (S ? f.len / model : size / MESH_LEN) * (spot.n > 1 ? r.in(0.78, 1.22) : 1);
        }
        // neighbours by index are neighbours in the shape (the separation and alignment below)
        if (fish.size() > 2) std::sort(fish.begin(), fish.end(), [](const Fish& a, const Fish& b) { return morton(a.base) < morton(b.base); });
        for (auto& f : fish) putInPlace(f, t);
    }
    void putInPlace(Fish& f, double t) const {
        V moving;
        f.p = c + place(f, t, moving);
        f.p.z = (std::min)(f.p.z, top);
        f.v = v + moving;
        f.hy = atan2(f.v.y, f.v.x);
        f.hp = pitchOf(f.v);
    }
    double pitchOf(const V& vel) const {
        const double most = big() ? 0.2 : loner() ? 0.25 : 0.45;
        return clamp(atan2(vel.z, (std::max)(0.5 * speed, sqrt(vel.x * vel.x + vel.y * vel.y))), -most, most);
    }

    // true: something is too close, and `away` is the way out. The caller checks that way, then scare()s or shrug()s.
    bool steer(double dt, double t, const std::vector<Threat>& threats, V& away) {
        if (travels()) floorZ += (bedWant - floorZ) * (1 - exp(-0.3 * clamp(dt, 0, 10)));   // a new floor eased in
        V p, vel;
        centre(t, p, vel, &heading);
        const double age = t - frightAt;
        const V to = age >= 0 && age < 3 ? push * exp(-age / 1.4) : shift * -0.1;   // out, then slowly back to its own way
        shiftV = shiftV + (to - shiftV) * (1 - exp(-(loner() ? 0.8 : 4.0) * dt));
        shift = shift + shiftV * dt;
        const double out = len(shift);
        if (out > 2200) shift = shift * (2200 / out);
        c = p + shift; v = vel + shiftV;
        if (t < calmAt && calmAt - t < 10) return false;
        for (auto& h : threats) {
            const double room = R + (loner() ? 500 : h.diver ? 150 : 250);
            Threat wide{h.c, h.e + V{room, room, room}, h.diver};
            if (inside(wide, c) >= 1) continue;
            const double dx = c.x - h.c.x, dy = c.y - h.c.y, d = sqrt(dx * dx + dy * dy);
            away = d > 1 ? V{dx / d, dy / d, 0} : V{cos(heading), sin(heading), 0};
            return true;
        }
        return false;
    }
    void scare(double t, const V& away) {
        push = away * (big() ? 0.3 * speed : loner() ? 0.7 * speed : speed * (travel * 2.8 + 0.1));   // the burst; a whale only leans away
        frightAt = t; calmAt = t + 3;
    }
    void shrug(double t) { calmAt = t + 1; }                  // nowhere to bolt to: each fish looks after itself

    // dt: since these fish were last moved (the caller moves what is out of sight less often)
    void swim(double dt, double t, const std::vector<Threat>& threats) {
        if (dt > 2) {                                         // long unseen: straight to their places
            bool clear = true;                                // but a whale never lands on a hull
            if (big())
                for (auto& h : threats) {
                    const double room = reach() + 3000;
                    Threat wide{h.c, h.e + V{room, room, room}, h.diver};
                    if (!h.diver && (inside(wide, c) < 1 || inside(wide, fish[0].p) < 1)) clear = false;
                }
            if (travels()) floorZ = bedWant;
            if (clear) { for (auto& f : fish) putInPlace(f, t); return; }
        }
        dt = clamp(dt, 0, 0.25);
        Threat near_[8];
        int nNear = 0;
        for (auto& h : threats) {
            const double room = reach() * 1.6 + 400;
            Threat wide{h.c, h.e + V{room, room, room}, h.diver};
            if (nNear < 8 && inside(wide, c) < 1.6) near_[nNear++] = h;
        }
        const bool isShark = loner(), whale = big();
        V was[4];                                             // the centre's velocity a little earlier: the wave of a turn
        was[0] = v - shiftV;
        if (R > 0)
            for (int i = 1; i < 4; i++) { V p; centre(t - i * 0.7 / 3, p, was[i]); }
        const V fwd{cos(heading), sin(heading), 0};
        const double waveLen = reach() + 1, maxV = speed * (isShark ? 1.8 : 3.5), maxTurn = (whale ? 0.15 : isShark ? 0.9 : 7.0) * dt;
        const double ease = 1 - exp(-(whale ? 0.6 : isShark ? 1.2 : 5.0) * dt);
        const double gap = (std::max)(20.0, 0.9 * size * type().spacing * 0.5);   // closer than this to a neighbour: apart
        const int n = (int)fish.size();
        for (int i = 0; i < n; i++) {
            Fish& f = fish[i];
            V moving, o = place(f, t, moving), to = c + o - f.p;
            const double wait = R > 0 ? clamp(0.35 - 0.35 * dot(o, fwd) / waveLen, 0, 0.7) : 0;   // the front turns first
            V pull = to * 0.9;
            const double pl = len(pull), plMax = speed * 1.6;
            if (pl > plMax) pull = pull * (plMax / pl);
            const bool told = t >= frightAt + wait || t < frightAt;   // and the fright runs through them the same way
            V want = was[(int)(wait / 0.7 * 3 + 0.5)] + (told ? shiftV : V{}) + moving + pull;
            // boids-lite: four neighbours by index (sorted in space), apart when too close, and the same way as them
            if (n > 2)
                for (int j : {i - 2, i - 1, i + 1, i + 2}) {
                    if (j < 0 || j >= n) continue;
                    const V d = f.p - fish[j].p;
                    const double dl = len(d);
                    if (dl < gap && dl > 1e-6) want = want + d * (2.0 * (gap - dl) / dl);
                    want = want + (fish[j].v - f.v) * 0.08;
                }
            double k = f.k;
            for (int q_ = 0; q_ < nNear; q_++) {
                const Threat& h = near_[q_];
                const double q = inside(h, f.p), edge = h.diver ? 2.6 : 1.35;
                if (q >= edge) continue;
                V d = f.p - h.c, away{d.x / (h.e.x * h.e.x), d.y / (h.e.y * h.e.y), d.z / (h.e.z * h.e.z)};
                if (isShark) away.z = 0;                      // a shark goes round, not over or under
                else if (away.z > 0 && h.c.z + h.e.z > top) away.z = -away.z;   // a hull through the surface: out underneath it
                double al = len(away);
                if (al < 1e-9) { away = isShark ? fwd : V{0, 0, -1}; al = 1; }
                away = away * (1 / al);
                // the fountain: out to the side and round toward the back of the school, where they join up again
                V side{-away.y, away.x, 0};
                if (dot(side, fwd) > 0) side = side * -1;
                if (!isShark) away = away + side * 0.5;
                want = want + away * (maxV * (edge - q) / (edge - 0.9));
                if (whale) want.z = (std::min)(want.z, -20.0);  // never up into a hull
                k = isShark ? 2.5 : 8;
                if (q < 1) {                                      // pushed aside: never held, never pushing
                    const double out = (1 - q) * (std::min)(h.e.x, (std::min)(h.e.y, h.e.z));
                    f.p = f.p + away * (std::min)(out + 1, (whale ? 200 : 1500) * dt);
                }
            }
            if (whale) k = (std::min)(k, 0.8);                   // a whale changes speed slowly
            // eased off the surface and the bed (a hard switch here is what made the sharks bob)
            want.z = (std::min)(want.z, (top - f.p.z) * 2);
            want.z = (std::max)(want.z, (floorZ - f.p.z) * 2);
            f.v = f.v + (want - f.v) * (1 - exp(-k * dt));
            const double sv = len(f.v);
            if (sv > maxV) f.v = f.v * (maxV / sv);
            f.p = f.p + f.v * dt;
            if (f.p.z > top) f.p.z = top;
            if (f.v.x * f.v.x + f.v.y * f.v.y > 64) f.hy = wrap(f.hy + clamp(wrap(atan2(f.v.y, f.v.x) - f.hy), -maxTurn, maxTurn));
            // a whale never stands on its head or tail: slow in a rise or a dive its velocity points nearly straight up or
            // down, which tipped the whole rigid body (26 Nov 2026, the user: the head moves unnaturally)
            f.hp += ((whale ? clamp(pitchOf(f.v), -0.21, 0.21) : pitchOf(f.v)) - f.hp) * ease;
        }
    }

    // where a fish points. beat: 0..1 of the tail beat a rigid fish gets instead of the swim animation
    void pointing(const Fish& f, double t, double beat, double& yaw, double& pitch) const {
        yaw = f.hy; pitch = f.hp;
        if (beat > 0) yaw += 0.13 * beat * sin(fmod(f.rate * 14 * t, 2 * PI) + f.phase);
    }
};

// a yaw + pitch quaternion (UE axes: pitch up = the nose up); side: the static fish lies on its flank, dorsal +Y -> +Z
inline void quat(double yaw, double pitch, bool side, double q[4]) {
    const double cy = cos(yaw / 2), sy = sin(yaw / 2), cp = cos(pitch / 2), sp = -sin(pitch / 2);
    double x = -sy * sp, y = cy * sp, z = sy * cp, w = cy * cp;
    if (side) {
        const double h = 0.70710678118654757, X = h * (w + x), Y = h * (y + z), Z = h * (z - y), W = h * (w - x);
        x = X; y = Y; z = Z; w = W;
    }
    q[0] = x; q[1] = y; q[2] = z; q[3] = w;
}

}  // namespace sealife
