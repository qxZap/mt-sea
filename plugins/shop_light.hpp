// The four shops' light (29 Dec 2026, user: the electrician and the Explorer shop blinded, the boat and dive shops had lamps that lit nothing). All the same way as the restaurants, which he likes:
// weak ceiling spots under the real lamps, stopped by the walls, and an even fill whose reach ends at the walls. Numbers before / after: python dc_work/shops/light_check.py
#pragma once
#include "../include/mt_plugin.hpp"
namespace shoplight {
using namespace mt;
static const float kReach = 650;
struct Lamp { double x, y, z; float v, reach; };   // in the building's frame, cm; reach 0 = a spot straight down, v candela; else the fill, v lux, reaching no farther than the outer face of the nearest wall
static const Lamp kExplorer[] = {{190, 230, 296, 10, 0}, {650, 230, 296, 10, 0}, {190, -200, 296, 10, 0}, {650, -200, 296, 10, 0}, {420, 0, 200, .9f, 420}};
static const Lamp kElectric[] = {{240, -560, 455, 42, 0}, {240, 0, 455, 42, 0}, {240, 560, 455, 42, 0}, {960, -560, 455, 42, 0}, {960, 0, 455, 42, 0}, {960, 560, 455, 42, 0}, {600, -310, 240, .7f, 600}, {600, 310, 240, .7f, 600}};
static const Lamp kDive[] = {{160, -220, 345, 13, 0}, {600, -220, 345, 13, 0}, {160, 220, 345, 13, 0}, {600, 220, 345, 13, 0}, {380, 0, 180, .9f, 380}};
static const Lamp kBoat[] = {{130, 240, 302, 12, 0}, {300, -240, 302, 12, 0}, {560, 170, 302, 12, 0}, {640, -240, 302, 12, 0}, {420, 0, 200, .9f, 420}};

static uintptr_t gsCDO, cSMA, cPoint, cSpot, fBegin, fFinish, fAdd, fEnd, fMob, fShadow, fFog, fUnit, fOuter, fInner, fInvSq, fExp, fReach, fPower, fColour;
static int oMesh = -1, oDraw = -1, oFade = -1;
static bool init() {   // on the plugin's own thread
    auto fn = [](const char* n, const char* o) { return api->find_object("Function", n, o); }; auto cl = [](const char* n) { return api->find_object("Class", n, "/Script/Engine"); };
    gsCDO = api->find_object("GameplayStatics", "Default__GameplayStatics", "/Script/Engine"); cSMA = cl("StaticMeshActor"); cPoint = cl("PointLightComponent"); cSpot = cl("SpotLightComponent");
    fBegin = fn("BeginDeferredActorSpawnFromClass", "GameplayStatics"); fFinish = fn("FinishSpawningActor", "GameplayStatics"); fAdd = fn("AddComponentByClass", "Actor"); fEnd = fn("FinishAddComponent", "Actor");
    fMob = fn("SetMobility", "SceneComponent"); fShadow = fn("SetCastShadows", "LightComponentBase"); fFog = fn("SetVolumetricScatteringIntensity", "LightComponent"); fUnit = fn("SetIntensityUnits", "LocalLightComponent");
    fOuter = fn("SetOuterConeAngle", "SpotLightComponent"); fInner = fn("SetInnerConeAngle", "SpotLightComponent"); fInvSq = fn("SetUseInverseSquaredFalloff", "PointLightComponent"); fExp = fn("SetLightFalloffExponent", "PointLightComponent");
    fReach = fn("SetAttenuationRadius", "LocalLightComponent"); if (!fReach) fReach = fn("SetAttenuationRadius", "PointLightComponent"); fPower = fn("SetIntensity", "LightComponent"); fColour = fn("SetLightColor", "LightComponent");
    if (cSMA) oMesh = off(cSMA, "StaticMeshComponent"); if (const uintptr_t c = cl("LightComponent")) { oDraw = off(c, "MaxDrawDistance"); oFade = off(c, "MaxDistanceFadeRange"); }
    for (const uintptr_t p : {gsCDO, cSMA, cPoint, cSpot, fBegin, fFinish, fAdd, fEnd, fMob, fShadow, fFog, fUnit, fOuter, fInner, fInvSq, fExp, fReach, fPower, fColour}) if (!p) oMesh = -1;
    if (oMesh < 0) MT_LOG("shop light: an engine function was not found -- the shops stay dark");
    return oMesh >= 0;
}
struct Xf { double v[12]; };
struct Q { alignas(16) unsigned char b[1024] = {0}; uintptr_t f; Q(uintptr_t fn) : f(fn) {}
           template <class V> Q& set(const char* n, const V& v) { const int o = off(f, n); if (o >= 0 && o + (int)sizeof v <= (int)sizeof b) memcpy(b + o, &v, sizeof v); return *this; }
           uintptr_t call(uintptr_t o) { api->process_event(o, f, b); uintptr_t r = 0; const int at = off(f, "ReturnValue"); if (at >= 0) memcpy(&r, b + at, 8); return r; } };
template <class V> static void one(uintptr_t c, uintptr_t f, V v) { unsigned char q[32] = {0}; memcpy(q, &v, sizeof v); api->process_event(c, f, q); }
// the lights on an actor of their own, at the building's place (rotation quaternion, position); 0 = not made. Game thread.
template <int N> static uintptr_t make(uintptr_t ctx, const double at[7], const Lamp (&lamps)[N]) {
    if (oMesh < 0) return 0;
    Xf x{{at[0], at[1], at[2], at[3], at[4], at[5], at[6], 0, 1, 1, 1, 0}};
    const uintptr_t a = Q(fBegin).set("WorldContextObject", ctx).set("ActorClass", cSMA).set("SpawnTransform", x).set("CollisionHandlingOverride", (uint8_t)1).call(gsCDO); if (!a) return 0;
    if (const uintptr_t m = get<uintptr_t>(a + oMesh)) one(m, fMob, (uint8_t)2);
    Q(fFinish).set("Actor", a).set("SpawnTransform", x).call(gsCDO);
    for (const Lamp& l : lamps) {
        const bool spot = l.reach == 0; const double h = spot ? .70710678118654752 : 0; const Xf r{{0, h, 0, spot ? h : 1, l.x, l.y, l.z, 0, 1, 1, 1, 0}};   // a spot looks straight down
        const uintptr_t c = Q(fAdd).set("Class", spot ? cSpot : cPoint).set("RelativeTransform", r).set("bDeferredFinish", (uint8_t)1).call(a); if (!c) continue;
        one(c, fMob, (uint8_t)2); const float far_ = 8000, fade = 2000; if (oDraw >= 0) wr(c + oDraw, &far_, 4); if (oFade >= 0) wr(c + oFade, &fade, 4);   // not drawn from over 80 m
        one(c, fShadow, (uint8_t)spot); one(c, fFog, 0.f); Q(fEnd).set("Component", c).set("RelativeTransform", r).call(a);
        if (spot) { one(c, fUnit, (uint8_t)1); one(c, fOuter, 80.f); one(c, fInner, 65.f); } else { one(c, fInvSq, (uint8_t)0); one(c, fExp, 1.f); }
        one(c, fReach, spot ? kReach : l.reach); one(c, fPower, l.v);
        struct { float r, g, b, a; uint8_t srgb; } warm{1, .78f, .55f, 1, 1}; one(c, fColour, warm);
    }
    return a;
}
}   // namespace shoplight
