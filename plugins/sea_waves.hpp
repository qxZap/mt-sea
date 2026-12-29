// The game's own sea waves, for plugins that float things (Boats, Swim).
//
// 2026-11-12, the user: "it's not really following the waves fully. That applies to the boats as well". The sea you see
// is the ocean WaterBody's Gerstner waves (Env/GerstnerWaves_Ocean); the game's height query without depth leaves them
// out (Daza answered a flat -22374), so the plugins used to add a swell of their own that matched nothing on screen.
// This reads the live wave list off the ocean (WaterBody.WaterWaves -> WaterWavesAssetReference.WaterWavesAsset ->
// WaterWavesAsset.WaterWaves -> GerstnerWaterWaves.GerstnerWaves) and sums them the way the water material does:
//   z = sum A cos(k . xy - w t + phase), with t the clock the water itself runs on.
// The game's own set (Env/GerstnerWaves_Ocean, read out of the asset): 6 waves, 30 m down to 3.3 m long, amplitudes
// 20 .. 4.4 cm -- the sea breathes about +-32 cm, a long swell and not a chop.
// 26 Nov 2026: the sum above was the "simple" height -- it left out the waves' sideways shift (Steepness 0.2..0.37,
// up to 3.3 m together), so it was off the drawn water by 9 cm on average and up to 39 cm where the waves line up: a
// speedboat over a "crest" that was a trough on screen, a swimmer under or over the line. The height is now the drawn
// mesh's own, solved (plugins\sea_gerstner.hpp; tools\sea_gerstner_check.cpp: 0.2 cm mean against the displaced mesh).
// shortcut: no depth attenuation (the shader fades waves over shallow LANDSCAPE: 1 - exp(-2 depth / TargetWaveMaskDepth));
// Arini's ground is meshes, so only the vanilla Jeju shallows draw smaller waves than this. Add a depth if swimmers there
// sit off the line.
//
// 2026-11-14, the user: "the height of the player doesn't seem necessarily to be affected exactly by the details of the
// waters themselves ... we have to pretty much find like a height map or something that is replicable for the code so
// that we understand exactly where players stand in terms of like the height in the water". So one height model, shared
// by the swimmer and the boats: sea::surface(). It is the game's flat surface plus the game's own waves -- the same
// numbers for both, so a swimmer and a boat stand at the same height and a small boat rides the same sea as a big one.
#pragma once
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>
#include "../include/mt_plugin.hpp"
#include "sea_gerstner.hpp"
#include "sea_spectrum.hpp"

namespace sea {
using namespace mt;

using Wave = gerstner::Wave;
inline std::vector<Wave> list;  // game thread
inline uintptr_t fTime, fWaterTime, gameplay, waterSub, cSub;
inline int waterSubIdx = -1;
inline double t = -1;           // the clock the waves run on, in seconds
inline const char* clock = "none";  // which clock it is: "water" (the water's own) or "world"

// The value a time function returns, whatever its type: read as a double first and as a float second, and take the one
// that looks like a time. 2026-11-14: the world clock was read as a double; a float return made the wave sum garbage,
// the range check threw it away, the clock stood still -- and the waves with it, so nothing ever rode them.
inline double readTime(uintptr_t fn, uintptr_t obj, uintptr_t ctx) {
    int at = off(fn, "ReturnValue");
    if (at < 0) return -1;
    unsigned char p[0x40] = {0};
    if (ctx) memcpy(p, &ctx, sizeof ctx);
    api->process_event(obj, fn, p);
    float f = 0;
    double d = 0;
    memcpy(&f, p + at, 4);
    memcpy(&d, p + at, 8);
    if (d > 1.0 && d < 1e8) return d;
    if (f > 1.0 && f < 1e8) return f;
    return -1;
}

// The water's own clock. The waves are drawn with it ("GetWaterTime: sync Time across various places in Water"), so
// that is the clock the height model has to use; the world's GetTimeSeconds is the fallback.
// 2026-11-15: this walked every object in the game -- and then every object again, because the class was not loaded
// yet -- on the GAME thread, every frame. That froze the world (the clock never moved past a second, so the waves
// stood still) and the game piled up memory while it was frozen. It is looked up once now, on the plugin's thread.
// 2026-11-15 crash (EXCEPTION_ACCESS_VIOLATION in readTime): the subsystem was cached once and never checked again, so
// when its world went (main menu -> island, a world reload) the next frame called into freed memory. Its slot is kept
// now: the game thread only checks it (cheap), and this rescan runs on the plugin's thread when it has gone.
inline bool waterSubAlive() { return waterSub && api->object(waterSubIdx) == waterSub; }
inline uintptr_t waterSubsystem() {
    if (waterSubAlive()) return waterSub;
    waterSub = 0; waterSubIdx = -1;
    if (!cSub) cSub = api->find_object("Class", "WaterSubsystem", "/Script/Water");
    if (!cSub) return 0;
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        uintptr_t o = api->object(i);
        if (o && !isCDO(o) && api->is_a(classOf(o), cSub)) { waterSubIdx = i; waterSub = o; return o; }
    }
    return 0;
}

// once a frame on the game thread, with any world object as context
// r6 (1 Dec 2026, Crisp Sky's multiplayer audit): when the water material takes SeaGerstnerTime (Crisp staged_mp), the
// ocean's own waves are drawn on the SERVER's world time on every machine, so the height model runs on it too: t is the
// server clock (zoneClock, boats.cpp), not this machine's water clock. Off (the material without it): as before.
inline bool gerstnerServer = false;
inline double zoneClock_();
inline void update(uintptr_t ctx) {
    if (gerstnerServer && zoneClock_() > 0) { t = zoneClock_(); clock = "server"; return; }
    if (!fTime && !fWaterTime) {
        fTime = api->find_object("Function", "GetTimeSeconds", "GameplayStatics");
        gameplay = api->find_object("GameplayStatics", "Default__GameplayStatics", "/Script/Engine");
        fWaterTime = api->find_object("Function", "GetWaterTimeSeconds", "WaterSubsystem");
        MT_LOG("sea: the clocks: world %s, water %s", fTime ? "found" : "missing", fWaterTime ? "found" : "missing");
    }
    double v = -1;
    const char* src = "none";
    if (fWaterTime) {
        if (waterSubAlive()) { v = readTime(fWaterTime, waterSub, ctx); src = "water"; }
    }
    if (v < 0 && fTime && gameplay) { v = readTime(fTime, gameplay, ctx); src = "world"; }
    if (v <= 0) return;
    t = v;
    clock = src;
    // the two clocks side by side, once: the waves are drawn on the water's own clock, so if the two differ, that is
    // the one the height model has to use (2026-11-14)
    static bool said;
    if (!said && fWaterTime && waterSub && fTime && gameplay) {
        double g = readTime(fTime, gameplay, ctx);
        if (g > 0) {
            said = true;
            MT_LOG("sea: the water's clock %.1f, the world's %.1f (%.1f apart) -- the waves run on the %s clock", v, g, v - g, src);
        }
    }
}

// The sea the mod wants (2026-11-14, the user: "change the game's waves to fit the logic of our mod" -- and only if
// that is what it takes). Written into the game's own wave object, so the sea on screen and the height the plugins
// float on are the same numbers by construction. sea.ini [Sea]:
//   Waves = "length cm:height cm, ..."   empty = the game's own set (6 waves, +-32 cm)
//   Steepness = 0                          empty = the game's own; 0 = no sideways push, so the height at a point is
//                                          exactly what the model computes
inline uintptr_t cWaterBody, cWaveRef, cWaveAsset, cWaveGer, sWave, fCompLoc, cBodyComp, fMaxWave;
inline bool classesTried;

// Look the water classes up once, on the plugin's own thread (2026-11-15: a lookup walks every object in the game --
// two seconds of it -- and doing that on the game thread froze the world: the waves stood still, the world clock
// never moved past a second, and the game's memory piled up. Nothing here may run on the game thread.)
inline void resolveClasses() {
    if (classesTried) return;
    cWaterBody = api->find_object("Class", "WaterBody", "/Script/Water");
    cWaveRef = api->find_object("Class", "WaterWavesAssetReference", "/Script/Water");
    cWaveAsset = api->find_object("Class", "WaterWavesAsset", "/Script/Water");
    cWaveGer = api->find_object("Class", "GerstnerWaterWaves", "/Script/Water");
    sWave = api->find_object("ScriptStruct", "GerstnerWave", "/Script/Water");
    fCompLoc = api->find_object("Function", "GetComponentLocation", "SceneComponent");
    cBodyComp = api->find_object("Class", "WaterBodyComponent", "/Script/Water");
    fMaxWave = api->find_object("Function", "GetMaxWaveHeight", "WaterBodyComponent");
    classesTried = cWaterBody && cWaveRef && cWaveAsset && cWaveGer && sWave;
}

inline uintptr_t waveObj;  // the game's GerstnerWaterWaves object
inline int oArr = -1, oVec = -1, oSpd = -1, oAmp = -1, oPh = -1, oLen = -1, oSteep = -1, oDir = -1, oWKA = -1, oQ = -1, stride = 0;

inline void declareSea() {
    static bool done;
    if (done) return;
    done = true;
    iniSet(L"sea.ini", L"Sea", L"Waves", L"", false);
    iniSet(L"sea.ini", L"Sea", L"Steepness", L"", false);
}

// write our own wave set into the game's wave object
inline void applyProfile() {
    if (!waveObj || oArr < 0 || oLen < 0) return;
    std::wstring p = iniGet(L"sea.ini", L"Sea", L"Waves");
    if (p.empty()) return;
    std::vector<std::pair<double, double>> want;  // length cm, height cm
    for (size_t i = 0; i < p.size() && want.size() < 64;) {
        while (i < p.size() && (p[i] == L' ' || p[i] == L',')) i++;
        size_t st = i;
        while (i < p.size() && p[i] >= L'0' && p[i] <= L'9') i++;
        if (i == st) break;
        double len = _wtof(p.substr(st, i - st).c_str());
        double amp = 0;
        if (i < p.size() && p[i] == L':') {
            i++;
            st = i;
            while (i < p.size() && (p[i] == L'.' || (p[i] >= L'0' && p[i] <= L'9'))) i++;
            amp = _wtof(p.substr(st, i - st).c_str());
        }
        want.push_back({len, amp});
        while (i < p.size() && p[i] != L',') i++;
    }
    if (want.empty()) return;
    uintptr_t data = get<uintptr_t>(waveObj + oArr);
    int n = get<int>(waveObj + oArr + 8);
    if (!data || n <= 0) return;
    if ((int)want.size() > n) want.resize(n);
    std::wstring steepIn = iniGet(L"sea.ini", L"Sea", L"Steepness");
    for (size_t i = 0; i < want.size(); i++) {
        uintptr_t e = data + (uintptr_t)stride * i;
        double len = want[i].first, amp = want[i].second;
        if (len <= 0) continue;
        double dx = 1, dy = 0;
        if (oDir >= 0) { dx = get<double>(e + oDir); dy = get<double>(e + oDir + 8); }
        double k = 6.283185307 / len;
        double steep = oSteep >= 0 ? get<float>(e + oSteep) : 0.25;
        if (!steepIn.empty()) steep = _wtof(steepIn.c_str());
        float f = (float)len; wr(e + oLen, &f, 4);
        f = (float)amp; wr(e + oAmp, &f, 4);
        if (oSteep >= 0) { f = (float)steep; wr(e + oSteep, &f, 4); }
        if (oDir >= 0) { double d3[3] = {dx, dy, 0}; wr(e + oDir, d3, 24); }
        double kv[2] = {k * dx, k * dy};
        wr(e + oVec, kv, 16);
        f = (float)std::sqrt(980.0 * k); wr(e + oSpd, &f, 4);
        if (oWKA >= 0) { f = (float)(k * amp); wr(e + oWKA, &f, 4); }
        if (oQ >= 0) { f = (float)(steep / k); wr(e + oQ, &f, 4); }
        f = 0; wr(e + oPh, &f, 4);
    }
    MT_LOG("sea: the waves are now ours: %d of them, %s", (int)want.size(), steepIn.empty() ? "the game's steepness" : "our steepness");
}

// The sea's own level -- the water that is drawn.
//
// The water body's query answers a flat -22374, but that is the *collision* surface: UE puts the ocean mesh a little
// lower so the crests do not poke through it (the wave height offset). The player sees the mesh, so the swimmer stood
// on the collision surface and looked like it was floating on top of the water (2026-11-14). The mesh's own level is
// the one to float on.
inline double base = 0;          // the drawn sea's level; 0 = not known yet

inline bool compLocation(uintptr_t comp, double* v) {
    if (!fCompLoc || !comp) return false;
    api->process_event(comp, fCompLoc, v);
    return true;
}

// The ocean's mesh components, found on the plugin's own thread (the walk over every object is too slow for the
// game's). Handed over as object indices.
inline std::mutex meshLock;
inline std::vector<int> foundMeshes;  // object indices, handed over from the plugin's thread

// Find them: a component of the ocean (or of its zone) whose class is a water mesh.
inline void scanSeaMeshes() {  // plugin thread
    // The sea is scanned once, not once per plugin that wants it (2026-11-15: the Swim and Boats halves share this).
    static double last;
    double now = GetTickCount64() / 1000.0;
    if (now - last < 10) return;
    last = now;
    std::vector<int> m;
    resolveClasses();
    uintptr_t c1 = api->find_object("Class", "WaterBodyMeshComponent", "/Script/Water");
    uintptr_t c2 = api->find_object("Class", "WaterMeshComponent", "/Script/Water");
    if (!c1 && !c2) return;
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        uintptr_t o = api->object(i);
        if (!o) continue;
        uintptr_t c = classOf(o);
        if (!((c1 && api->is_a(c, c1)) || (c2 && api->is_a(c, c2)))) continue;
        m.push_back(i);
    }
    std::lock_guard<std::mutex> g(meshLock);
    foundMeshes.swap(m);
}

// read the wave list off an ocean body; true when it has one
inline bool load(uintptr_t ocean) {
    list.clear();
    // The classes are found on the plugin's thread (resolveClasses). This runs on the game thread, where a lookup
    // would walk every object in the game and freeze it.
    uintptr_t cBody = cWaterBody, cRef = cWaveRef, cAsset = cWaveAsset, cGer = cWaveGer;
    if (!ocean || !cBody || !cRef || !cAsset || !cGer || !sWave) return false;
    uintptr_t w = get<uintptr_t>(ocean + off(cBody, "WaterWaves"));
    if (w && api->is_a(classOf(w), cRef)) w = get<uintptr_t>(w + off(cRef, "WaterWavesAsset"));
    if (w && api->is_a(classOf(w), cAsset)) w = get<uintptr_t>(w + off(cAsset, "WaterWaves"));
    if (!w || !api->is_a(classOf(w), cGer)) return false;
    oArr = off(cGer, "GerstnerWaves"); oVec = off(sWave, "WaveVector"); oSpd = off(sWave, "WaveSpeed");
    oAmp = off(sWave, "Amplitude"); oPh = off(sWave, "PhaseOffset");
    if (oArr < 0 || oVec < 0 || oSpd < 0 || oAmp < 0 || oPh < 0) return false;
    stride = (oPh + 4 + 7) & ~7;  // PhaseOffset is FGerstnerWave's last field; the struct aligns to 8 (doubles)
    // the fields the mod's own wave set needs (the lengths and the directions are there too)
    oLen = off(sWave, "WaveLength"); oSteep = off(sWave, "Steepness"); oDir = off(sWave, "Direction");
    oWKA = off(sWave, "WKA"); oQ = off(sWave, "Q");
    waveObj = w;
    uintptr_t data = get<uintptr_t>(w + oArr);
    int n = get<int>(w + oArr + 8);
    // What the shader reads per wave (GetWaveDataNew): length, amplitude, steepness, direction -- it recomputes k, speed
    // and the sideways reach from them, so the list is built from those four, exactly as drawn.
    auto read = [&] {
        list.clear();
        for (int i = 0; data && i < n && i < 64; i++) {
            uintptr_t e = data + (uintptr_t)stride * i;
            double kx = get<double>(e + oVec), ky = get<double>(e + oVec + 8), k = std::sqrt(kx * kx + ky * ky);
            double len = oLen >= 0 ? get<float>(e + oLen) : (k > 0 ? 6.283185307179586 / k : 0);
            double dx = oDir >= 0 ? get<double>(e + oDir) : kx, dy = oDir >= 0 ? get<double>(e + oDir + 8) : ky;
            if (len > 0) list.push_back(gerstner::make(len, get<float>(e + oAmp), oSteep >= 0 ? get<float>(e + oSteep) : 0, dx, dy));
        }
    };
    read();
    applyProfile();  // the mod's own sea, if the user asked for one
    if (!list.empty() && iniGet(L"sea.ini", L"Sea", L"Waves").size()) read();
    // the engine's own numbers beside ours, once per load: its max wave height must be our amplitudes' sum (+ its offset)
    const int oComp = off(cBody, "WaterBodyComponent");
    uintptr_t comp = cBodyComp && oComp >= 0 ? get<uintptr_t>(ocean + oComp) : 0;
    if (comp && api->is_a(classOf(comp), cBodyComp)) {
        double sum = 0;
        for (auto& v : list) sum += v.a;
        float mx = -1;
        if (fMaxWave) {
            const int r = off(fMaxWave, "ReturnValue");
            unsigned char q[0x10] = {0};
            api->process_event(comp, fMaxWave, q);
            memcpy(&mx, q + (r > 0 && r < 12 ? r : 0), 4);
        }
        int oT = off(cBodyComp, "TargetWaveMaskDepth"), oM = off(cBodyComp, "MaxWaveHeightOffset");
        MT_LOG("sea: the engine's max wave height %.1f cm, ours %.1f (offset %.1f); waves fade over the landscape's shallows, depth scale %.0f cm",
               mx, sum, oM >= 0 ? get<float>(comp + oM) : 0.0f, oT >= 0 ? get<float>(comp + oT) : -1.0f);
    }
    return !list.empty();
}

// the wave list in words: what the code thinks the sea is
inline void logList() {
    double sum = 0, steep = 0;
    for (size_t i = 0; i < list.size(); i++) {
        const Wave& v = list[i];
        MT_LOG("sea: wave %d: %.1f m long, %.1f cm high, steepness %.2f (%.0f cm sideways), %.3f rad/s, from %.0f deg", (int)i + 1,
               6.283185307 / v.k / 100, v.a, v.q * v.k, v.q, v.w, std::atan2(v.dy, v.dx) * 57.29577951);
        sum += v.a; steep += v.q * v.k;
    }
    MT_LOG("sea: %d waves, the sea breathes about +-%.0f cm, steepness %.2f in all", (int)list.size(), sum, steep);
}

// the wave height at a point, cm over the sea's flat level: the drawn mesh's (sea_gerstner.hpp)
// Wave zones (30 Nov 2026, the user: "massive waves in specific zones only ... a challenge even for the big ships").
// On top of the ocean's own set, inside each zone, two long swells: z += g * sum A cos(k (d . (p - c)) - sqrt(980 k) T),
// g 1 inside the radius and a smoothstep to 0 over the falloff, p - c measured from the zone's centre (shader float
// precision), T the server's world time (zoneClock: the same on every machine, so a boat one client drives sits on the
// waves every other client draws). The water material draws the same sum from the parameters boats.cpp writes
// (WaveZone<A..D>Area / Wave1 / Wave2, WaveZoneTime); zonesPhysics is on only when that material is there, so a boat
// never heaves on waves nobody can see.
struct ZoneWave { double dx = 1, dy = 0, k = 0, w = 0, a = 0, p = 0; };   // p: phase, rad, taken off w T here and in what the material is fed: keeps a MOVING zone's waves in place
struct Zone { double x, y, r, f; ZoneWave wv[2]; };
inline std::vector<Zone> zones;      // set once at start, read on the game thread
inline double zoneClock = 0;         // server world time, s (boats.cpp, every tick)
inline double zoneClock_() { return zoneClock; }
inline bool zonesPhysics = false;    // the material draws them (or [WaveZones] Physics=1)
inline double zoneGain(const Zone& z, double x, double y) {
    double dx = x - z.x, dy = y - z.y, d2 = dx * dx + dy * dy, out = z.r + z.f;
    if (d2 >= out * out) return 0;
    double d = std::sqrt(d2);
    if (d <= z.r) return 1;
    double s = (d - z.r) / (z.f > 1 ? z.f : 1);
    return 1 - s * s * (3 - 2 * s);
}
inline double zoneHeight(double x, double y, double when) {
    if (!zonesPhysics) return 0;
    double h = 0;
    for (const Zone& z : zones) {
        double g = zoneGain(z, x, y);
        if (g <= 0) continue;
        double px = x - z.x, py = y - z.y;
        for (const ZoneWave& v : z.wv) if (v.a > 0) h += g * v.a * std::cos(v.k * (v.dx * px + v.dy * py) - v.w * when + v.p);
    }
    return h;
}
// Sea-wide wave levels (1 Dec 2026, the user approved the map of 30 Nov). A baked map over the whole sea,
// plugins\sea_levels.bin (mt_loader/tools/sea_levels_bake.py; the same bytes as Crisp Sky's texture): per texel the
// extra swells' half height h (R: 0..255 = 0..10 m: level x depth) and the length mix m (G: 0..255 = 0..1). Two shared
// swells everywhere, LONG (180 m) and SHORT (75 m), on the server clock (zoneClock), with p measured from the map's
// centre (shader float precision):
//   z += h m cos(kL (dL . p) - sqrt(980 kL) T) + h (1 - m) cos(kS (dS . p) - sqrt(980 kS) T)
// Sampled bilinearly at texel centres, clamped at the edges -- what the GPU does with the texture. levelsPhysics: on
// only when the water material names the parameters (boats.cpp), so nothing rides waves nobody can see.
struct Levels { int n = 0; double minX = 0, minY = 0, size = 1, cx = 0, cy = 0; std::vector<unsigned char> rg; };
inline Levels levels;
inline bool levelsPhysics = false;
inline ZoneWave swellLong, swellShort;     // direction, k, w (a unused: the amplitude is the map's)
inline bool loadLevels(const wchar_t* path) {
    FILE* fp = nullptr;
    if (_wfopen_s(&fp, path, L"rb") || !fp) return false;
    char magic[4] = {0};
    int n = 0, n2 = 0; double mx = 0, my = 0, sz = 0;
    bool ok = fread(magic, 1, 4, fp) == 4 && !memcmp(magic, "SLV1", 4) && fread(&n, 4, 1, fp) == 1 && fread(&n2, 4, 1, fp) == 1 &&
              n == n2 && n > 1 && n <= 8192 && fread(&mx, 8, 1, fp) == 1 && fread(&my, 8, 1, fp) == 1 && fread(&sz, 8, 1, fp) == 1 && sz > 0;
    Levels L;
    if (ok) {
        L.rg.resize((size_t)n * n * 2);
        ok = fread(L.rg.data(), 1, L.rg.size(), fp) == L.rg.size();
    }
    fclose(fp);
    if (!ok) return false;
    L.n = n; L.minX = mx; L.minY = my; L.size = sz; L.cx = mx + sz / 2; L.cy = my + sz / 2;
    levels = std::move(L);
    return true;
}
inline void levelAt(double x, double y, double& h, double& m) {
    h = m = 0;
    const Levels& L = levels;
    if (!L.n) return;
    double fx = (x - L.minX) / L.size * L.n - 0.5, fy = (y - L.minY) / L.size * L.n - 0.5;
    fx = fx < 0 ? 0 : fx > L.n - 1 ? L.n - 1 : fx;
    fy = fy < 0 ? 0 : fy > L.n - 1 ? L.n - 1 : fy;
    int i = (int)fx, j = (int)fy;
    if (i > L.n - 2) i = L.n - 2;
    if (j > L.n - 2) j = L.n - 2;
    const double tx = fx - i, ty = fy - j;
    auto at = [&](int a, int b, int c) { return L.rg[((size_t)b * L.n + a) * 2 + c] / 255.0; };
    for (int c = 0; c < 2; c++) {
        double v = (at(i, j, c) * (1 - tx) + at(i + 1, j, c) * tx) * (1 - ty) + (at(i, j + 1, c) * (1 - tx) + at(i + 1, j + 1, c) * tx) * ty;
        if (c == 0) h = v * 1000; else m = v;
    }
}
// 15 Dec 2026 (dc_work/waves/WAVES_PLAN.md): the two swells read as "lines of water". With the spectrum on (the water
// material names SeaSpectrum, i.e. the WavesLab pak is mounted), the same h and m drive two GROUPS of components from
// sea_spectrum.hpp instead, all integer harmonics of one P-second loop: phase n * 2 pi (T mod P) / P, exactly what the
// material computes from the SeaSpectrum.x the plugin feeds it.
inline bool levelsSpectrum = false;
inline double spectrumPhase(double when) {
    double r = std::fmod(when, spectrum::P);
    if (r < 0) r += spectrum::P;
    return 6.283185307179586 * r / spectrum::P;
}
inline double levelHeight(double x, double y, double when) {
    if (!levelsPhysics) return 0;
    double h, m;
    levelAt(x, y, h, m);
    if (h <= 0) return 0;
    const double px = x - levels.cx, py = y - levels.cy;
    if (levelsSpectrum) {
        const double ph = spectrumPhase(when);
        double zl = 0, zs = 0;
        for (const auto& c : spectrum::longs) zl += c.a * std::cos(c.kx * px + c.ky * py - c.n * ph);
        for (const auto& c : spectrum::shorts) zs += c.a * std::cos(c.kx * px + c.ky * py - c.n * ph);
        return h * (m * zl + (1 - m) * zs);
    }
    const ZoneWave& a = swellLong; const ZoneWave& b = swellShort;
    return h * m * std::cos(a.k * (a.dx * px + a.dy * py) - a.w * when) + h * (1 - m) * std::cos(b.k * (b.dx * px + b.dy * py) - b.w * when);
}
// Beach waves (15 Dec 2026, WavesLab round 2): plugins\sea_shore.bin (mt_loader/tools/sea_shore_bake.py; the same bytes as
// Crisp Sky's T_SeaShore): per texel the distance to shore s (16 bit, cm), the amplitude A (0..200 cm) and the crest
// sharpening sig (0..0.5). Decoded per texel, THEN bilinear (the shader does the same with point loads):
//   z = A g sum w_i (cos t_i + sig cos 2 t_i),  t_i = k_i s + n_i ph,  g = 0.6 + 0.4 cos(gx px + gy py - gn ph)
// shorePhysics: on only while the material names SeaShoreBounds (the lab pak), like the levels.
struct Shore { int n = 0; double minX = 0, minY = 0, size = 1, cx = 0, cy = 0; std::vector<unsigned char> rgba; };
inline Shore shore;
inline bool shorePhysics = false;
inline bool loadShore(const wchar_t* path) {
    FILE* fp = nullptr;
    if (_wfopen_s(&fp, path, L"rb") || !fp) return false;
    char magic[4] = {0};
    int n = 0, n2 = 0; double mx = 0, my = 0, sz = 0;
    bool ok = fread(magic, 1, 4, fp) == 4 && !memcmp(magic, "SSH1", 4) && fread(&n, 4, 1, fp) == 1 && fread(&n2, 4, 1, fp) == 1 &&
              n == n2 && n > 1 && n <= 8192 && fread(&mx, 8, 1, fp) == 1 && fread(&my, 8, 1, fp) == 1 && fread(&sz, 8, 1, fp) == 1 && sz > 0;
    Shore S;
    if (ok) { S.rgba.resize((size_t)n * n * 4); ok = fread(S.rgba.data(), 1, S.rgba.size(), fp) == S.rgba.size(); }
    fclose(fp);
    if (!ok) return false;
    S.n = n; S.minX = mx; S.minY = my; S.size = sz; S.cx = mx + sz / 2; S.cy = my + sz / 2;
    shore = std::move(S);
    return true;
}
inline void shoreAt(double x, double y, double& s, double& A, double& sig) {
    s = A = sig = 0;
    const Shore& S = shore;
    if (!S.n) return;
    double fx = (x - S.minX) / S.size * S.n - 0.5, fy = (y - S.minY) / S.size * S.n - 0.5;
    fx = fx < 0 ? 0 : fx > S.n - 1 ? S.n - 1 : fx;
    fy = fy < 0 ? 0 : fy > S.n - 1 ? S.n - 1 : fy;
    int i = (int)fx, j = (int)fy;
    if (i > S.n - 2) i = S.n - 2;
    if (j > S.n - 2) j = S.n - 2;
    const double tx = fx - i, ty = fy - j;
    double v[4][3];
    for (int c = 0; c < 4; c++) {
        const unsigned char* t = &S.rgba[((size_t)(j + (c >> 1)) * S.n + i + (c & 1)) * 4];
        v[c][0] = t[0] * 256.0 + t[1]; v[c][1] = t[2] / 255.0 * 200.0; v[c][2] = t[3] / 255.0 * 0.5;
    }
    double* out[3] = {&s, &A, &sig};
    for (int k = 0; k < 3; k++) *out[k] = (v[0][k] * (1 - tx) + v[1][k] * tx) * (1 - ty) + (v[2][k] * (1 - tx) + v[3][k] * tx) * ty;
}
inline double shoreHeight(double x, double y, double when) {
    if (!shorePhysics) return 0;
    double s, A, sig;
    shoreAt(x, y, s, A, sig);
    if (A <= 0) return 0;
    const double ph = spectrumPhase(when), px = x - shore.cx, py = y - shore.cy;
    const double g = 0.6 + 0.4 * std::cos(spectrum::groupKx * px + spectrum::groupKy * py - spectrum::groupN * ph);
    double z = 0;
    for (const auto& c : spectrum::shore) { const double t = c.k * s + c.n * ph; z += c.w * (std::cos(t) + sig * std::cos(2 * t)); }
    return A * g * z;
}
// Displaced boat wakes (15 Dec 2026, WavesLab round 2): boats.cpp sets this from its wake ring once the material names
// WakeLift, so the swimmer and the boats ride the same wake the water draws (Crisp Sky wave_zones.WAKE_LIFT).
inline double (*wakeFn)(double x, double y, double when) = nullptr;
// the zones and the levels together: the swells on the server clock (+ the beach waves and the wakes)
inline double zoneTrough(double x, double y);
// 22 Dec 2026 (the user: "a higher plane" -- the speedboat's snorkel kept dipping under the game's flat sea in the
// troughs): the drawn sea is lifted by its own deepest trough at each point, so it never dips below the game's flat
// level. The lift is zoneTrough (levels h x the groups' peaks, the beach waves' A (1 + sig), the zones' amplitudes): ~0
// near the shore where the levels map is calm, metres offshore where the swell is big. Crisp Sky's water adds the same
// (wave_zones.py CRISP_LIFT: levels()/height() emit <v>Lift); liftPhysics is on only while the material names SeaLiftOn,
// so a boat is never lifted over water drawn flat. The game's own Gerstner set (+-64 cm) is not lifted.
// 24 Dec 2026 (the user: near Arini the sea stood over quays, roads and the north bridge): "~0 near the shore" was not
// true for Arini, whose floor drops deep right at its quays. The rule now lives in the MAPS, read alike by this code and
// the material: sea_levels_bake.py zeroes h within 150 m of every coast AND every dry top from the export (Arini's ground,
// quays, roads, bridges, circuits; full sea by 900 m), sea_shore_bake.py zeroes A within 80 m of quays/roads/bridges.
// No extra fade here: one in the plugin alone would float boats and swimmers off the drawn water.
// Check: dc_work/waves/lift_check.py <levels.bin> <shore.bin> --assert 100.
inline bool liftPhysics = false;
inline double swellHeight(double x, double y, double when) {
    return zoneHeight(x, y, when) + levelHeight(x, y, when) + shoreHeight(x, y, when) + (wakeFn ? wakeFn(x, y, when) : 0.0) +
           (liftPhysics ? zoneTrough(x, y) : 0.0);
}
// how far a zone's swells can dip at a point (cm): the deepest trough there. Sea life keeps under it (round 2: fish
// swam in the air in the troughs, their ceiling was the zone-free sea).
inline double zoneTrough(double x, double y) {
    double d = 0;
    if (levelsPhysics) {   // the levels' swells dip by h (the spectrum: by h x its groups' summed amplitudes, all in step)
        double h, m; levelAt(x, y, h, m);
        d += levelsSpectrum ? h * (m * spectrum::peakL + (1 - m) * spectrum::peakS) : h;
    }
    if (shorePhysics) { double s, A, sig; shoreAt(x, y, s, A, sig); d += A * (1 + sig); }
    if (!zonesPhysics) return d;
    for (const Zone& z : zones) {
        double g = zoneGain(z, x, y);
        if (g > 0) for (const ZoneWave& v : z.wv) d += g * v.a;
    }
    return d;
}
// the strongest zone gain at a point (0 outside every zone)
inline double zoneGainAt(double x, double y) {
    double g = 0;
    if (levelsPhysics) { double h, m; levelAt(x, y, h, m); g = h / 300 < 1 ? h / 300 : 1; }   // a 3 m swell counts as a zone
    if (!zonesPhysics) return g;
    for (const Zone& z : zones) { double k = zoneGain(z, x, y); if (k > g) g = k; }
    return g;
}
// 23 Dec 2026 (drift, the user: "the waves should also push horizontally, in the wave direction"): the water's own
// horizontal motion at a point d cm under the surface, from the same components the surface sums (the levels' spectrum or
// two swells, by h and m, and the zones' swells), each eta = A cos(th), th = k.p - w T:
//   orbital  A w cos(th) along k, x e^-kd        (oscillates: a floating body circles with the wave)
//   drift    A^2 w |k| along k, x e^-2kd         (the Stokes drift: the mean push in the wave direction, grows as A^2)
// cm/s, T = the server clock as for the heights. shortcut: no beach waves, Gerstner set or wakes (short, no net drift).
inline void current(double x, double y, double d, double when, double& ox, double& oy, double& sx, double& sy) {
    ox = oy = sx = sy = 0;
    if (d < 0) d = 0;
    auto add = [&](double kx, double ky, double A, double w, double th) {
        const double k = std::sqrt(kx * kx + ky * ky);
        if (k <= 0 || A <= 0) return;
        const double e = std::exp(-k * d), o = A * w * std::cos(th) * e / k, s = A * A * w * e * e;   // / k, x k: unit k
        ox += o * kx; oy += o * ky; sx += s * kx; sy += s * ky;
    };
    if (levelsPhysics) {
        double h, m; levelAt(x, y, h, m);
        if (h > 0) {
            const double px = x - levels.cx, py = y - levels.cy;
            if (levelsSpectrum) {
                const double ph = spectrumPhase(when), w1 = 6.283185307179586 / spectrum::P;
                for (const auto& c : spectrum::longs) add(c.kx, c.ky, h * m * c.a, c.n * w1, c.kx * px + c.ky * py - c.n * ph);
                for (const auto& c : spectrum::shorts) add(c.kx, c.ky, h * (1 - m) * c.a, c.n * w1, c.kx * px + c.ky * py - c.n * ph);
            } else {
                const ZoneWave& a = swellLong; const ZoneWave& b = swellShort;
                add(a.k * a.dx, a.k * a.dy, h * m, a.w, a.k * (a.dx * px + a.dy * py) - a.w * when);
                add(b.k * b.dx, b.k * b.dy, h * (1 - m), b.w, b.k * (b.dx * px + b.dy * py) - b.w * when);
            }
        }
    }
    if (zonesPhysics)
        for (const Zone& z : zones) {
            const double g = zoneGain(z, x, y);
            if (g <= 0) continue;
            const double px = x - z.x, py = y - z.y;
            for (const ZoneWave& v : z.wv) add(v.k * v.dx, v.k * v.dy, g * v.a, v.w, v.k * (v.dx * px + v.dy * py) - v.w * when + v.p);
        }
}
// the ocean's own waves on the water clock (t), the zones' on the server clock, both shifted by the same (when - t)
inline double heightAt(double x, double y, double when) { return gerstner::height(list, x, y, when) + swellHeight(x, y, zoneClock + (when - t)); }
inline double height(double x, double y) { return heightAt(x, y, t); }
inline double rate(double x, double y) {  // d height / dt at a fixed point, cm/s
    return (heightAt(x, y, t + 0.05) - heightAt(x, y, t - 0.05)) / 0.1;
}

// The water's height at a point: the game's own surface for that body (baseZ, flat) plus the game's own waves.
// The one height model: the swimmer floats on it and the boats float on it, so they agree.
inline double surface(double x, double y, double baseZ) { return baseZ + height(x, y); }

// How the water leans at a point: the slope of the height (d height / d x, d height / d y, cm per cm). A hull leans
// with it, and so does a swimmer (2026-11-14: "it floats ok, but is not synced with the waves" -- the body went up
// and down but never leaned, so it did not read as part of the water). Over 80 cm: the 3.3 m wave's slope, not noise.
inline void slope(double x, double y, double& dx, double& dy) {
    dx = (height(x + 40, y) - height(x - 40, y)) / 80;
    dy = (height(x, y + 40) - height(x, y - 40)) / 80;
}
// Dry interiors, shared by the boats and the swim (23 Nov 2026, user: "real, however I can swim in there"). The boats
// half publishes, every camera update, the same boxes it hands Crisp Sky's water (each boat's hull "dry" boxes, world
// centre / forward / up / half extents) plus the submarine's cabin; the swim does not start in them and the depth dimmer
// leaves the camera alone there. Stale after 1 s (the boats stopped feeding): then nothing is dry.
struct DryBox { double c[3], f[3], u[3], e[3]; bool cabin; };   // cabin: the sub's own shape (Crisp Sky dry_cabin.py)
inline std::mutex dryLock;
inline std::vector<DryBox> dry;
inline unsigned long long dryAt;   // GetTickCount64 of the last publish
// The submarine's cabin, as Crisp Sky's CabinShape.holds: rel from the actor, axis 192.5 over it
inline bool cabinHolds(const double rel[3], const double f[3], const double u[3], double pad) {
    double r[3] = {u[1] * f[2] - u[2] * f[1], u[2] * f[0] - u[0] * f[2], u[0] * f[1] - u[1] * f[0]};
    double a = rel[0] * f[0] + rel[1] * f[1] + rel[2] * f[2];
    double h = rel[0] * u[0] + rel[1] * u[1] + rel[2] * u[2] - 192.5;
    double side = rel[0] * r[0] + rel[1] * r[1] + rel[2] * r[2];
    double R = 119.0 + pad, q = 0;
    if (a < -280.0) q = (a + 280.0) / (100.0 + pad);
    if (a > 240.0) { R = 126.0 + pad; q = (a - 240.0) / (144.0 + pad); }
    return (side * side + h * h) / (R * R) + q * q <= 1.0;
}
inline bool dryHere(double x, double y, double z, double pad) {
    std::lock_guard<std::mutex> g(dryLock);
    if (dry.empty() || GetTickCount64() - dryAt > 1000) return false;
    for (auto& b : dry) {
        double rel[3] = {x - b.c[0], y - b.c[1], z - b.c[2]};
        if (b.cabin) { if (cabinHolds(rel, b.f, b.u, pad)) return true; continue; }
        double r[3] = {b.u[1] * b.f[2] - b.u[2] * b.f[1], b.u[2] * b.f[0] - b.u[0] * b.f[2], b.u[0] * b.f[1] - b.u[1] * b.f[0]};
        double a = rel[0] * b.f[0] + rel[1] * b.f[1] + rel[2] * b.f[2];
        double s = rel[0] * r[0] + rel[1] * r[1] + rel[2] * r[2];
        double h = rel[0] * b.u[0] + rel[1] * b.u[1] + rel[2] * b.u[2];
        if (fabs(a) <= b.e[0] + pad && fabs(s) <= b.e[1] + pad && fabs(h) <= b.e[2] + pad) return true;
    }
    return false;
}
// r4 (20 Dec 2026): over a boat's dry box -- inside it horizontally and above its floor, any height (an open cockpit:
// the eye sits over the box tops, in the air the hull keeps dry). The sub's cabin counts as dryHere.
inline bool dryColumn(double x, double y, double z, double pad, bool withCabin = true) {
    std::lock_guard<std::mutex> g(dryLock);
    if (dry.empty() || GetTickCount64() - dryAt > 1000) return false;
    for (auto& b : dry) {
        double rel[3] = {x - b.c[0], y - b.c[1], z - b.c[2]};
        if (b.cabin) { if (withCabin && cabinHolds(rel, b.f, b.u, pad)) return true; continue; }
        double r[3] = {b.u[1] * b.f[2] - b.u[2] * b.f[1], b.u[2] * b.f[0] - b.u[0] * b.f[2], b.u[0] * b.f[1] - b.u[1] * b.f[0]};
        double a = rel[0] * b.f[0] + rel[1] * b.f[1] + rel[2] * b.f[2];
        double s = rel[0] * r[0] + rel[1] * r[1] + rel[2] * r[2];
        double h = rel[0] * b.u[0] + rel[1] * b.u[1] + rel[2] * b.u[2];
        if (fabs(a) <= b.e[0] + pad && fabs(s) <= b.e[1] + pad && h >= -b.e[2] - pad) return true;
    }
    return false;
}

}  // namespace sea
