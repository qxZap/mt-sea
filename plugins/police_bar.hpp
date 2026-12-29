// What the Marshal Police's roof bar throws on the road (29 Dec 2026). The game lights the ground only for a car that carries MTVehicleEmergencyLight spots, and those make the whole bar blink together; the four
// flashers fitted from the factory since 29 Dec 12:58 lit the road 4 to 9 times weaker than vanilla's police spots and an owned car never gets factory parts. So every machine hangs four spots on the car itself:
// owned, rented, old or new. The siren switch is NetLC_ColdState.ToggleFunctions[Siren], which the game sends to everybody. boater_town.ini [PoliceBar] Disabled=1, Power=15 (vanilla 5, headlights 10). Numbers: python dc_work/cars_r29c/bar_lux.py
#pragma once
#include <cmath>
#include <map>
#include <vector>
#include "shop_light.hpp"

namespace policebar {
using namespace mt; using shoplight::Q; using shoplight::Xf; using shoplight::one;
static const int kSiren = 1;             // EMTVehicleToggleFunction
static const double kFlash = 0.3;        // s a colour is on; two pulses in it
struct Spot { double x, y, yaw; bool red; };   // vehicle frame, cm: over the bonnet and the boot lid, outside the glass, looking away from the cabin
static const Spot kSpots[4] = {{85, -40, -30, true}, {85, 40, 30, false}, {-165, -40, -150, true}, {-165, 40, 150, false}};
struct Car { uintptr_t v; int idx; uintptr_t c[4]; int ci[4]; bool on, lit[4]; };
static std::vector<Car> cars; static SRWLOCK lock = SRWLOCK_INIT; static volatile LONG queued = 0;
static uintptr_t cVeh, fVis, fRot; static int oMesh = -1, oSM = -1, oTog = -1; static float power = 15;

static bool colourOn(bool red, double t) { const double p = fmod(t, 2 * kFlash), q = red ? p : p - kFlash; return q >= 0 && q < kFlash && fmod(q, kFlash / 2) < kFlash / 3; }   // red-red-blue-blue
static double sweep(double t) { return 35 * sin(t * 6.283185307 / 1.7); }   // degrees each way
static bool siren(uintptr_t v) { const uintptr_t d = get<uintptr_t>(v + oTog); const int n = get<int>(v + oTog + 8); return d && n > kSiren && n < 64 && get<uint8_t>(d + kSiren) == 1; }
static bool live(uintptr_t o, int i) { return o && api->object(i) == o; }

static void hang(Car& k) {   // game thread
    for (int i = 0; i < 4; i++) {
        const Spot& s = kSpots[i]; const double h = s.yaw * 3.14159265358979 / 360; const Xf r{{0, 0, sin(h), cos(h), s.x, s.y, 160, 0, 1, 1, 1, 0}};
        const uintptr_t c = Q(shoplight::fAdd).set("Class", shoplight::cSpot).set("RelativeTransform", r).set("bDeferredFinish", (uint8_t)1).call(k.v); if (!c) continue;
        one(c, shoplight::fMob, (uint8_t)2); const float far_ = 25000, fade = 5000; if (shoplight::oDraw >= 0) wr(c + shoplight::oDraw, &far_, 4); if (shoplight::oFade >= 0) wr(c + shoplight::oFade, &fade, 4);
        one(c, shoplight::fShadow, (uint8_t)0); one(c, shoplight::fFog, 0.f); Q(shoplight::fEnd).set("Component", c).set("RelativeTransform", r).call(k.v);
        one(c, shoplight::fUnit, (uint8_t)0); one(c, shoplight::fInvSq, (uint8_t)0); one(c, shoplight::fExp, 3.f);   // the kind of light vanilla's NukePolice carries (5, 20 m)
        one(c, shoplight::fOuter, 75.f); one(c, shoplight::fInner, 30.f); one(c, shoplight::fReach, 3000.f); one(c, shoplight::fPower, s.red ? power : power * 1.5f);   // the eye sees blue weaker
        struct { float r, g, b, a; uint8_t srgb; } col{s.red ? 1.f : 0.f, s.red ? 0.f : .06f, s.red ? 0.f : 1.f, 1, 1}; one(c, shoplight::fColour, col);
        one(c, fVis, (uint8_t)0); k.c[i] = c; k.ci[i] = get<int>(c + L().obj_index); k.lit[i] = false;
    }
    static int said; if (said++ < 20) MT_LOG("police bar: %s has its red and blue lights (%d of 4), power %.0f", objName(classOf(k.v)).c_str(), (k.c[0] != 0) + (k.c[1] != 0) + (k.c[2] != 0) + (k.c[3] != 0), power);
}
static void apply(void*) {   // game thread
    const double t = GetTickCount64() % 1020000 / 1000.0;   // both periods fit in it
    AcquireSRWLockExclusive(&lock);
    for (Car& k : cars) {
        if (!live(k.v, k.idx)) continue;
        if (k.on && !k.c[0]) hang(k);
        for (int i = 0; i < 4; i++) {
            if (!live(k.c[i], k.ci[i])) continue;
            const bool on = k.on && colourOn(kSpots[i].red, t);
            if (on != k.lit[i]) { one(k.c[i], fVis, (uint8_t)on); k.lit[i] = on; }
            if (on) { const double turn[3] = {-10, kSpots[i].yaw + sweep(t), 0}; Q(fRot).set("NewRotation", turn).call(k.c[i]); }
        }
    }
    ReleaseSRWLockExclusive(&lock); InterlockedExchange(&queued, 0);
}
static void find() {
    std::vector<Car> now; std::map<uintptr_t, bool> isVeh;
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        const uintptr_t v = api->object(i); if (!v) continue;
        const uintptr_t k = classOf(v); auto w = isVeh.find(k); if (w == isVeh.end()) w = isVeh.emplace(k, api->is_a(k, cVeh) != 0).first;   // one class test per class
        if (!w->second || isCDO(v)) continue;
        const uintptr_t m = get<uintptr_t>(v + oMesh), s = m ? get<uintptr_t>(m + oSM) : 0; if (!s || objName(s) != "SM_SedanPolice_Body") continue;
        now.push_back(Car{v, i, {0}, {0}, false, {false}});
    }
    AcquireSRWLockExclusive(&lock);
    for (Car& a : now) for (const Car& b : cars) if (a.v == b.v && a.idx == b.idx) a = b;
    cars.swap(now); ReleaseSRWLockExclusive(&lock);
}
static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    for (;; Sleep(2000)) { if (api->stopping()) return 0; cVeh = api->find_object("Class", "MTVehicle", "/Script/MotorTown"); if (cVeh && api->game_thread_ready() && shoplight::init()) break; }
    const uintptr_t cs = api->find_object("ScriptStruct", "MTVehicleColdState", "/Script/MotorTown"), sm = api->find_object("Class", "StaticMeshComponent", "/Script/Engine");
    fVis = api->find_object("Function", "SetVisibility", "SceneComponent"); fRot = api->find_object("Function", "K2_SetRelativeRotation", "SceneComponent");
    const int a = off(cVeh, "NetLC_ColdState"), b = cs ? off(cs, "ToggleFunctions") : -1; oMesh = off(cVeh, "Mesh"); oSM = sm ? off(sm, "StaticMesh") : -1; oTog = a >= 0 && b >= 0 ? a + b : -1;
    if (!fVis || !fRot || oMesh < 0 || oSM < 0 || oTog < 0) { MT_LOG("police bar: the game has changed (a field is missing) -- off"); return 0; }
    MT_LOG("police bar: ready");
    for (int n = 0;; n++) {
        if (api->stopping()) return 0;
        if (n % 60 == 0) find();
        bool any = false; AcquireSRWLockExclusive(&lock);
        for (Car& k : cars) { const bool on = live(k.v, k.idx) && siren(k.v); any |= on || k.on; k.on = on; }   // one more pass after it goes off
        ReleaseSRWLockExclusive(&lock);
        if (any && !InterlockedExchange(&queued, 1)) api->run_on_game_thread(apply, nullptr);
        Sleep(33);
    }
}
static void start() {
    int seen = 0; for (double t = 0; t < 2 * kFlash; t += .001) { const bool r = colourOn(true, t), b = colourOn(false, t); if (r && b) seen |= 4; seen |= r | b << 1; }
    if (seen != 3) MT_LOG("SELF-CHECK FAILED: police bar pattern");
    if (iniNum(L"boater_town.ini", L"PoliceBar", L"Disabled", 0) != 0) return;
    power = (float)iniNum(L"boater_town.ini", L"PoliceBar", L"Power", 15);
    if (HANDLE t = CreateThread(nullptr, 0, run, nullptr, 0, nullptr)) CloseHandle(t);
}
}   // namespace policebar
