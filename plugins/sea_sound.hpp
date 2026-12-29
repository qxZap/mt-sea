// Sea sounds (23 Dec 2026): the water's own sound, made only from the game's cooked sounds. Plan and asset list:
// dc_work/sound/SOUND_PLAN.md. Included inside namespace boats (boats.cpp, before wakeNote), so it uses its helpers.
//   ambience  /Game/Sounds/Env/Seashore_01 (vanilla's shore AmbientSound loop), one 2D voice at the listener: louder in a
//             rough sea (sea::zoneTrough), silent on land and within 5 m of it (plugins\sea_shore.bin distance, 0 on land),
//             fading out as the camera climbs 30..150 m over the sea. No shore map: no ambience (logged).
//   big waves /Game/Sounds/Effect/Water/SC_Splash pitched down to a thump, 15-50 m round the camera, only in a rough sea.
//   wakes     /Game/Sounds/Water/Spray/Spray_01 (looping spray), attached to the nearest MaxWakes moving boats.
//   slaps     SC_Splash at a hull that lands from the air or plunges onto a wave, per-boat cooldown.
//   underwater: the game's own CabinMasterSoundMix (its EQ cuts the highs) pushed while the camera is under the drawn sea,
//             wind noise silenced and rain dimmed on it, our voices low-passed.
// Swim strokes and water entry are the game's own (MotorTownFXAsset: SC_SwimStroke, SC_SwimEntrySmall/Large): not doubled.
// boats.ini [Sound]: Disabled (0), AmbientVolume (1), WaveVolume (1), WakeVolume (1), SlapVolume (1.5), MaxWakes (3),
// Underwater (1). Local only: every machine plays its own; nothing on a dedicated server.
namespace swallow { static bool inGut(); }
namespace seasound {

struct Snd { const wchar_t* path; Ref r{}; double triedAt = -1e9; };
// polish 23 Dec: the sub's hull under pressure -- the game's own metal door creak cue, pitched down to a groan, and its metal
// squeak for the short ticks (no hull-groan asset ships in the game; a real one would be an asset to make)
static Snd sCreak{L"/Game/Sounds/Vehicle/Door/MetalDoor/SC_Creaking.SC_Creaking"}, sSqueak{L"/Game/Sounds/Effect/MetalSqueak/SC_MetalSqueak.SC_MetalSqueak"};
static Snd sAmb{L"/Game/Sounds/Env/Seashore_01.Seashore_01"}, sSplash{L"/Game/Sounds/Effect/Water/SC_Splash.SC_Splash"},
           sSpray{L"/Game/Sounds/Water/Spray/Spray_01.Spray_01"}, sMix{L"/Game/Sounds/CabinMasterSoundMix.CabinMasterSoundMix"},
           sWind{L"/Game/Sounds/Class_WindNoise.Class_WindNoise"}, sRain{L"/Game/Sounds/Class_Rain.Class_Rain"};
// boatfx (24 Dec 2026, the user: "no water splash/hull slap sound from the boat moving fast, only the engine"): the game's
// own tyres-in-water cue -- a looping water rush with its high-speed wave crossfaded in from 10 m/s. Its parameters:
// MaxSpeed (m/s, 0..50: volume and pitch), DeltaSpeed (m/s, 0..30: a louder, harsher burst) and Water (0..1 = volume x0..2)
static Snd sRush{L"/Game/Sounds/Vehicle/Tire/SC_Tire_Water.SC_Tire_Water"};
// cached only when the loader roots it (the boats.cpp rule); otherwise looked up again at each use
static uintptr_t asset(Snd& s) {
    if (alive(s.r)) return s.r.o;
    if (!softload::ready(lifeWorldActor(), {s.path})) return 0;   // over the coming frames, never a stop
    uintptr_t o = loadAsset(s.path);
    if (!o) { if (now_s - s.triedAt > 60) { s.triedAt = now_s; MT_LOG("sound: %ls did not load", s.path); } return 0; }
    if (kept(o)) s.r = {get<int>(o + L().obj_index, -1), o};
    return o;
}

static bool on = false, ready = false;
static double kAmb = 1, kWave = 1, kWakeVol = 1, kSlap = 1.5, kCreak = 0.8, kRush = 1;
static int kMaxWakes = 3;
static bool kMuffle = true;
static uintptr_t fPlayAt, fSpawn2D, fAttach, fVol, fPitch, fLpOn, fLpHz, fFadeOut, fPush, fPop, fOverride, fClear, fFloatParam;

// one call through process_event with parameters set by name; a missing name is skipped (all are optional fields)
struct Call {
    alignas(16) unsigned char p[0x180] = {0};
    uintptr_t fn;
    explicit Call(uintptr_t f) : fn(f) {}
    template <class T> Call& set(const char* n, const T& v) { int o = fn ? off(fn, n) : -1; if (o >= 0 && o + sizeof(T) <= sizeof p) memcpy(p + o, &v, sizeof v); return *this; }
    uintptr_t run(uintptr_t self, const char* ret = nullptr) {
        if (!fn || !self) return 0;
        api->process_event(self, fn, p);
        int o = ret ? off(fn, ret) : -1;
        return o >= 0 ? get<uintptr_t>((uintptr_t)p + o) : 0;
    }
};
static void comp1(const Ref& c, uintptr_t fn, float v) { if (alive(c) && fn) Call(fn).set(fn == fVol ? "NewVolumeMultiplier" : "NewPitchMultiplier", v).run(c.o); }
static uintptr_t ctx() { return alive(ctxVeh) ? ctxVeh.o : alive(camMgr) ? camMgr.o : 0; }
static void lowPass(const Ref& c, bool under) {
    if (!alive(c) || !fLpOn) return;
    Call(fLpOn).set("InLowPassFilterEnabled", under).run(c.o);
    if (under && fLpHz) Call(fLpHz).set("InLowPassFilterFrequency", 700.f).run(c.o);
}
static void fadeOut(Ref& c, float t) { if (alive(c) && fFadeOut) Call(fFadeOut).set("FadeOutDuration", t).set("FadeVolumeLevel", 0.f).run(c.o); c = {}; }
static double sat(double x) { return x < 0 ? 0 : x > 1 ? 1 : x; }
static double rnd() { return rand() / (double)RAND_MAX; }

static void setup() {
    ready = true;
    on = iniInt(INI, L"Sound", L"Disabled", 0) == 0;
    kAmb = iniNum(INI, L"Sound", L"AmbientVolume", 1); kWave = iniNum(INI, L"Sound", L"WaveVolume", 1);
    kWakeVol = iniNum(INI, L"Sound", L"WakeVolume", 1); kSlap = iniNum(INI, L"Sound", L"SlapVolume", 1.5);
    kMaxWakes = (int)iniNum(INI, L"Sound", L"MaxWakes", 3); kMuffle = iniInt(INI, L"Sound", L"Underwater", 1) != 0;
    kCreak = iniNum(INI, L"Sound", L"CreakVolume", 0.8);
    kRush = iniNum(INI, L"Sound", L"RushVolume", 1);   // boatfx: the hull's water rush at speed (0 = off)
    if (!on) { MT_LOG("sound: off ([Sound] Disabled=1)"); return; }
    static uintptr_t fDedi = findFn("IsDedicatedServer", "KismetSystemLibrary");
    struct { uintptr_t ctx; bool ret; } d = {ctxVeh.o, false};
    if (fDedi && sysCDO) api->process_event(sysCDO, fDedi, &d);
    if (d.ret) { on = false; MT_LOG("sound: a dedicated server -- no sea sounds"); return; }
    fPlayAt = findFn("PlaySoundAtLocation", "GameplayStatics"); fSpawn2D = findFn("SpawnSound2D", "GameplayStatics");
    fAttach = findFn("SpawnSoundAttached", "GameplayStatics");
    fPush = findFn("PushSoundMixModifier", "GameplayStatics"); fPop = findFn("PopSoundMixModifier", "GameplayStatics");
    fOverride = findFn("SetSoundMixClassOverride", "GameplayStatics"); fClear = findFn("ClearSoundMixClassOverride", "GameplayStatics");
    fVol = findFn("SetVolumeMultiplier", "AudioComponent"); fPitch = findFn("SetPitchMultiplier", "AudioComponent");
    fLpOn = findFn("SetLowPassFilterEnabled", "AudioComponent"); fLpHz = findFn("SetLowPassFilterFrequency", "AudioComponent");
    fFadeOut = findFn("FadeOut", "AudioComponent");
    fFloatParam = findFn("SetFloatParameter", "AudioComponent");
    if (!fPlayAt || !fSpawn2D || !fAttach || !fVol) { on = false; MT_LOG("sound: GameplayStatics/AudioComponent functions not found -- off"); return; }
    {   // parameter names this file writes by name: a miss is logged once (that call then runs with defaults)
        struct { uintptr_t fn; const char* p; } need[] = {{fPlayAt, "Location"}, {fPlayAt, "VolumeMultiplier"}, {fSpawn2D, "bAutoDestroy"},
            {fAttach, "AttachToComponent"}, {fAttach, "bStopWhenAttachedToDestroyed"}, {fVol, "NewVolumeMultiplier"}, {fPitch, "NewPitchMultiplier"},
            {fLpOn, "InLowPassFilterEnabled"}, {fLpHz, "InLowPassFilterFrequency"}, {fFadeOut, "FadeOutDuration"}, {fPush, "InSoundMixModifier"},
            {fOverride, "InSoundClass"}, {fClear, "FadeOutTime"}};
        for (auto& n : need) if (n.fn && off(n.fn, n.p) < 0) MT_LOG("sound: %s has no parameter %s", objName(n.fn).c_str(), n.p);
    }
    MT_LOG("sound: on (ambience %.2f, waves %.2f, wakes %.2f x%d, slaps %.2f, underwater muffle %s; shore map %s)", kAmb, kWave, kWakeVol,
           kMaxWakes, kSlap, kMuffle ? "on" : "off", sea::shore.n ? "loaded" : "MISSING -- no ambience");
}

static void playAt(Snd& s, double x, double y, double z, double vol, double pitch) {
    uintptr_t snd = asset(s);
    if (!snd || !alive(ctxVeh) || vol <= 0.01) return;
    static double window = 0; static int inWindow = 0;   // at most 6 one-shots a second, whoever asks
    if (now_s - window > 1 || now_s < window) { window = now_s; inWindow = 0; }
    if (++inWindow > 6) return;
    const double at[3] = {x, y, z};
    Call(fPlayAt).set("WorldContextObject", ctxVeh.o).set("Sound", snd).set("Location", at)
        .set("VolumeMultiplier", (float)vol).set("PitchMultiplier", (float)pitch).run(gameplayCDO);
}

// ---- per boat (fed from wakeNote, the game thread, for every boat simulated here) ----
struct Boat { int idx = -1; double at = 0, speed = 0, len = 0, sub = 0, subAt = 0, slapAt = -1e9, airAt = 0, posAt = 0, posSpeed = 0, vz = 0, slam = 0, wet = 0;
              bool air = false, lp = false, rlp = false; Vec mid{}, pos{}; Ref hiss{}, rush{}; };
static std::unordered_map<uintptr_t, Boat> boatsHeard;
static Vec eye{}; static bool haveEye = false, under = false;
static double dist2(Vec a, double x, double y) { return (a.x - x) * (a.x - x) + (a.y - y) * (a.y - y); }

static void boat(uintptr_t v, Vec mid, Vec vel, double sub, double halfLen) {
    if (!on || !ready) return;
    Boat& b = boatsHeard[v];
    const int idx = get<int>(v + L().obj_index, -1);
    if (b.idx != idx) { b = Boat{}; b.idx = idx; b.sub = sub; b.subAt = now_s; }
    const double dts = now_s - b.subAt;
    // polish (the user: wakes near the player should be heard, other players' boats too): a boat simulated on another
    // machine is fed here from its replicated pose (wakeRemote), and its velocity can read 0 there -- so its speed is also
    // measured from how far it moved, and the larger of the two counts
    if (b.posAt > 0 && now_s - b.posAt > 0.05) {
        const double dtp = now_s - b.posAt, dx = mid.x - b.pos.x, dy = mid.y - b.pos.y, v2 = sqrt(dx * dx + dy * dy) / dtp;
        b.posSpeed = dtp < 1.5 && v2 < 20000 ? b.posSpeed + (v2 - b.posSpeed) * (1 - exp(-dtp / 0.5)) : 0;
        b.pos = mid; b.posAt = now_s;
    } else if (b.posAt <= 0) { b.pos = mid; b.posAt = now_s; }
    b.at = now_s; b.mid = mid; b.len = 2 * halfLen; b.speed = (std::max)(sqrt(vel.x * vel.x + vel.y * vel.y), b.posSpeed);
    b.vz = vel.z; b.slam *= exp(-(dts > 0 && dts < 1 ? dts : 0) / 0.3);   // boatfx: the rush's burst, decaying
    if (sub < 0.02) { if (!b.air) { b.air = true; b.airAt = now_s; } b.sub = sub; b.subAt = now_s; return; }
    double k = -1;
    const double rise = dts > 0 && dts < 0.5 ? (sub - b.sub) / dts : 0;   // how fast the water climbs the hull (hull heights a second)
    if (rise > 1.5 && b.speed > 600) b.slam = (std::max)(b.slam, (std::min)(30.0, 3 * rise * b.speed / 1500));
    if (b.air && now_s - b.airAt > 0.25 && -vel.z > 100) k = sat(-vel.z / 800);                          // back from the air
    else if (rise > 1.0 && vel.z < -80) k = 0.5 * sat(-vel.z / 600);   // a hop onto a wave
    // boatfx: a fast hull smacking INTO a wave face rises with it (vel.z > 0), which the hop above never heard
    else if (rise > 1.5 && b.speed > 600) k = 0.15 + 0.35 * sat((rise - 1.5) / 4) * sat(b.speed / 2000);
    b.air = false; b.sub = sub; b.subAt = now_s;
    if (k < 0 || now_s - b.slapAt < 0.7 || !haveEye || dist2(eye, mid.x, mid.y) > 15000.0 * 15000.0) return;
    b.slapAt = now_s;
    const double size = sat(b.len / 3000);   // 30 m and over: the deepest slap
    playAt(sSplash, mid.x, mid.y, sea::surface(mid.x, mid.y, sea::base), kSlap * (0.4 + 0.6 * k) * (0.7 + 0.6 * size),
           1.15 - 0.4 * size + 0.08 * (rnd() - 0.5));
}

// boatfx: the hull's water rush, attached to its root, on the nearest MaxWakes moving boats (the same set as the hiss),
// set 10 times a second: speed in m/s, the slam burst, and the hull's wetness (silent in the air, back on landing)
static void rush(uintptr_t v, Boat& b) {
    if (kRush <= 0 || !fFloatParam) return;
    static uint32_t nMax, nDelta, nWater;
    b.wet += ((b.air ? 0.0 : 1.0) - b.wet) * (b.air ? 0.5 : 0.35);   // per 0.1 s step: ~0.15 s out, ~0.25 s back
    if (!alive(b.rush)) {
        uintptr_t snd = asset(sRush), root = 0;
        api->process_event(v, fRoot, &root);
        if (!snd || !root) return;
        const double zero[3] = {0, 0, 0};
        uintptr_t c = Call(fAttach).set("Sound", snd).set("AttachToComponent", root).set("Location", zero)
            .set("bStopWhenAttachedToDestroyed", true).set("VolumeMultiplier", 0.01f).set("PitchMultiplier", 1.f)
            .set("bAutoDestroy", true).run(gameplayCDO, "ReturnValue");
        if (!c) return;
        b.rush = {get<int>(c + L().obj_index, -1), c};
        b.rlp = false;
    }
    if (!nMax || !nWater) { nMax = (uint32_t)api->name_index("MaxSpeed"); nDelta = (uint32_t)api->name_index("DeltaSpeed"); nWater = (uint32_t)api->name_index("Water"); }
    struct FN { uint32_t i, n; };
    auto param = [&](uint32_t name, double val) { if (name) Call(fFloatParam).set("InName", FN{name, 0}).set("InFloat", (float)val).run(b.rush.o); };
    param(nMax, (std::min)(50.0, b.speed / 100));
    param(nDelta, (std::min)(30.0, b.slam + fabs(b.vz) / 100));
    param(nWater, sat((b.speed - 200) / 800) * b.wet);
    comp1(b.rush, fVol, (float)(kRush * (0.7 + 0.5 * sat(b.len / 3000))));
    if (b.rlp != under) { lowPass(b.rush, under); b.rlp = under; }
}

// ---- every frame (tick, after eyeSeaFeed) ----
static Ref amb{}; static double ambVol = 0, ambZeroSince = -1, crashAt = 0;
static bool muffled = false;
static void muffle(bool want) {
    if (want == muffled || !fPush || !fPop) return;
    uintptr_t mix = asset(sMix);
    const uintptr_t w = ctx();
    if (!mix || !w) return;
    Call(want ? fPush : fPop).set("WorldContextObject", w).set("InSoundMixModifier", mix).run(gameplayCDO);
    // the cabin mix is the game's too: our class overrides live only while we hold it
    for (Snd* s : {&sWind, &sRain}) {
        uintptr_t cls = asset(*s);
        if (!cls) continue;
        if (want && fOverride) Call(fOverride).set("WorldContextObject", w).set("InSoundMixModifier", mix).set("InSoundClass", cls)
            .set("Volume", s == &sWind ? 0.f : 0.3f).set("Pitch", 1.f).set("FadeInTime", 0.2f).set("bApplyToChildren", true).run(gameplayCDO);
        else if (!want && fClear) Call(fClear).set("WorldContextObject", w).set("InSoundMixModifier", mix).set("InSoundClass", cls)
            .set("FadeOutTime", 0.2f).run(gameplayCDO);
    }
    muffled = want;
    MT_LOG("sound: underwater muffle %s", want ? "on" : "off");
}

static void frame(const Vec* camera) {
    if (!ready) { if (!alive(ctxVeh) || !sea::base) return; setup(); }
    if (!on) return;
    haveEye = camera && sea::base;
    if (!haveEye) { muffle(false); fadeOut(amb, 1); return; }
    eye = *camera;
    const double seaZ = sea::surface(eye.x, eye.y, sea::base);
    const bool dry = sea::dryColumn(eye.x, eye.y, eye.z, 3);
    under = !dry && (swallow::inGut() || eye.z < seaZ - (under ? -10 : 10));   // 20 cm of hysteresis
    muffle(kMuffle && under);

    // ambience: the sea where the camera is over (or in) it
    double s = 0, A, sig;
    if (sea::shore.n) sea::shoreAt(eye.x, eye.y, s, A, sig);
    const double rough = sat(sea::zoneTrough(eye.x, eye.y) / 300);
    // polish (23 Dec 2026, the user: "near the water on land/shore I hear no water"): the ambience was silent on land and
    // within 5 m of it. Now it is full from the waterline out (docks and piers stand over the sea: full), and on land it
    // fades over the first 60 m inland; how far the land runs to the water is found from the shore map round the camera
    // (it is 0 on land: the nearest ring with sea on it, 10 times a second)
    static double landAt = -1, landM = 1e9;
    if (s > 1) landM = 0;
    else if (sea::shore.n && (now_s - landAt > 0.1 || now_s < landAt)) {
        landAt = now_s; landM = 1e9;
        static const double R[5] = {1000, 2000, 3500, 5000, 7000};
        for (double r : R) {
            for (int k = 0; k < 12 && landM > 1e8; k++) {
                double s2 = 0, A2, g2;
                sea::shoreAt(eye.x + cos(k * 0.5235988) * r, eye.y + sin(k * 0.5235988) * r, s2, A2, g2);
                if (s2 > 1) landM = r;
            }
            if (landM < 1e8) break;
        }
    }
    const double shoreK = s > 1 ? 1.0 : 1 - sat((landM - 500) / 5500);   // land: full within 5 m of the water, gone by 60 m
    const double overSea = shoreK * (1 - sat((eye.z - seaZ - 3000) / 12000));
    const double want = kAmb * overSea * (0.6 + 0.8 * rough) * (under ? 0.5 : 1);
    static double lastT = now_s;
    const double dts = now_s - lastT > 0 && now_s - lastT < 0.1 ? now_s - lastT : 0;
    lastT = now_s;
    ambVol += (want - ambVol) * (1 - exp(-dts / 1.0));   // a ~1 s glide
    if (want > 0.01 && !alive(amb)) {
        if (uintptr_t snd = asset(sAmb)) {
            uintptr_t c = Call(fSpawn2D).set("WorldContextObject", ctxVeh.o).set("Sound", snd).set("VolumeMultiplier", 0.01f)
                .set("PitchMultiplier", 1.f).set("bAutoDestroy", true).run(gameplayCDO, "ReturnValue");
            if (c) { amb = {get<int>(c + L().obj_index, -1), c}; ambVol = 0.01; }
        }
    }
    if (alive(amb)) {
        static double setAt = 0;
        if (now_s - setAt > 0.1 || now_s < setAt) {   // 10 a second
            setAt = now_s;
            comp1(amb, fVol, (float)ambVol);
            comp1(amb, fPitch, (float)(1.0 - 0.15 * rough));
            static bool lpWas = false;
            if (under != lpWas) { lowPass(amb, under); lpWas = under; }
        }
        if (want <= 0.01) { if (ambZeroSince < 0) ambZeroSince = now_s; else if (now_s - ambZeroSince > 5) fadeOut(amb, 1); }
        else ambZeroSince = -1;
    }

    // big waves: a deep thump somewhere near on a rough open sea
    if (!under && rough > 0.35 && overSea > 0.5 && now_s > crashAt) {
        crashAt = now_s + (3 + 5 * rnd()) / rough;
        const double a = 6.2831853 * rnd(), r = 1500 + 3500 * rnd(), x = eye.x + cos(a) * r, y = eye.y + sin(a) * r;
        double s2 = 0;
        if (sea::shore.n) sea::shoreAt(x, y, s2, A, sig);
        if (s2 > 3000) playAt(sSplash, x, y, sea::surface(x, y, sea::base), kWave * 2.0 * rough, 0.55 + 0.15 * rnd());
    }

    // polish (23 Dec 2026, the user): in a submarine at depth, now and then the hull creaks and groans under the pressure,
    // more often the deeper it is: a groan on average every 60 / (1 + depth / 15 m) s (45 s at 5 m, 12 s at 60 m, 3 s at
    // 300 m), from 5 m down, only with the eye in the sub's cabin. [Sound] CreakVolume (0.8), 0 = off.
    {
        static double creakAt = 0;
        const double e3[3] = {eye.x, eye.y, eye.z};
        const double depthM = (sea::base - eye.z) / 100;
        if (kCreak > 0 && depthM > 5 && inCabinOf(e3)) {
            if (creakAt <= 0) creakAt = now_s + 5 + 20 * rnd();
            else if (now_s > creakAt) {
                const double mean = 60 / (1 + depthM / 15);
                creakAt = now_s + mean * (0.4 + 1.2 * rnd());
                const double deep = sat(depthM / 150);
                const bool groan = rnd() < 0.7;
                const double a = 6.2831853 * rnd(), r = 150 + 150 * rnd();   // somewhere in the hull round the eye
                playAt(groan ? sCreak : sSqueak, eye.x + cos(a) * r, eye.y + sin(a) * r, eye.z + 60 * (rnd() - 0.5),
                       kCreak * (0.5 + 0.5 * deep) * (groan ? 1.0 : 0.6), groan ? 0.42 - 0.12 * deep + 0.1 * rnd() : 0.6 + 0.2 * rnd());
            }
        } else creakAt = 0;
    }
    // wakes: the spray loop on the nearest moving boats
    static double wakeAt = 0;
    if (now_s - wakeAt < 0.1 && now_s >= wakeAt) return;
    wakeAt = now_s;
    std::vector<std::pair<double, uintptr_t>> nearest;
    for (auto it = boatsHeard.begin(); it != boatsHeard.end();) {
        Boat& b = it->second;
        if (now_s - b.at > 2 || api->object(b.idx) != it->first) { fadeOut(b.hiss, 0.5); fadeOut(b.rush, 0.5); it = boatsHeard.erase(it); continue; }
        const double d2 = dist2(eye, b.mid.x, b.mid.y);
        if (b.speed > 150 && !b.air && now_s - b.at < 0.5 && d2 < 12000.0 * 12000.0) nearest.push_back({d2, it->first});
        ++it;
    }
    std::sort(nearest.begin(), nearest.end());
    if ((int)nearest.size() > kMaxWakes) nearest.resize(kMaxWakes < 0 ? 0 : kMaxWakes);
    for (auto& [v, b] : boatsHeard) {
        const bool keep = std::any_of(nearest.begin(), nearest.end(), [&](auto& n) { return n.second == v; });
        if (!keep) { if (b.hiss.o) fadeOut(b.hiss, 0.5); if (b.rush.o) fadeOut(b.rush, 0.5); continue; }
        rush(v, b);
        const double k = sat((b.speed - 150) / 1350), vol = kWakeVol * k * (0.6 + 0.4 * sat(b.len / 3000));
        if (!alive(b.hiss)) {
            uintptr_t snd = asset(sSpray), root = 0;
            api->process_event(v, fRoot, &root);
            if (!snd || !root) continue;
            const double zero[3] = {0, 0, 0};
            uintptr_t c = Call(fAttach).set("Sound", snd).set("AttachToComponent", root).set("Location", zero)
                .set("bStopWhenAttachedToDestroyed", true).set("VolumeMultiplier", 0.01f).set("PitchMultiplier", 1.f)
                .set("bAutoDestroy", true).run(gameplayCDO, "ReturnValue");
            if (!c) continue;
            b.hiss = {get<int>(c + L().obj_index, -1), c};
            b.lp = false;
        }
        comp1(b.hiss, fVol, (float)vol);
        comp1(b.hiss, fPitch, (float)(0.85 + 0.35 * sat(b.speed / 2000)));
        if (b.lp != under) { lowPass(b.hiss, under); b.lp = under; }
    }
    if (boatsHeard.size() > 256) boatsHeard.clear();
}

}   // namespace seasound
