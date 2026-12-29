// Sub Dash -- the Explorer Submersible's cockpit instruments (23 Nov 2026), part of the Sea plugin (boats.cpp includes
// this file and calls subdash::frame once a frame).
//
// The user, 23 Nov 2026: a real dashboard in the cockpit, in the game's look, not an overlay panel -- a depth gauge (metres
// below the surface) and a small radar screen with gold dots for the valuables around (the treasure / wreck-loot cargo
// actors, BP_TR_*), sweep look, sub at the centre heading-up.
//
// The instruments are a mesh on the sub (QX_SubDash, dc_work/factory/sub/sub_dash_mesh.py): two pods on the console
// whose faces (slots DepthFace / RadarFace) wear the game's own dial material, M_WidgetRender -- the one every vanilla
// dashboard draws its dials with (a texture parameter "Texture", "EmissiveMultiplier"). While the local player sits in a
// vehicle that carries a QX_SubDash* component, this draws both faces with a Canvas into two render targets of its own
// and hands them to dynamic instances of that material. Nothing else is touched; with the plugin off the faces stay the
// material's own black.
//
// The valuables come from a walk of the object list (classes named BP_TR_*), a slice of it each frame, as the shelved
// Sonar plugin found them. Depth = the sea's still-water level (sea::base, else -22374 cm) minus the sub's waterline
// (its origin + ZeroAt).
// Settings: plugins\boats.ini [SubDash] Disabled (0), Range (600 m), MaxDepth (300 m, the dial's end), Glow (1, the faces'
// EmissiveMultiplier), SweepSeconds (4), TextScale (1, on the dial numbers), ZeroAt (250: cm over the vehicle's origin
// that reads 0 m -- the sub's waterline, vehicles_boats.json "waterline").
//
// 23 Nov 2026 eve: any boat, not only the sub. A component named QX_SubDash* or QX_BoatRadar* drives its RadarFace slot
// (required) and its DepthFace slot when the mesh has one (optional: the tug, coasters and fishing boat carry a radar-only
// screen, SM_BT_Radar_* from dc_work/factory/radar/boat_radar_mesh.py). Same settings for every boat.
//
// 24 Dec 2026 (the user: dashboards and radars are for anyone who can actually SEE them, so crew can help each other):
// which dash is drawn is decided by the local camera, not the seat -- see "who sees a dash" below.
//
// 26 Dec 2026 (the user: "the radar as an attachment ... just the circle and the inside"): the Radar item (BP_BT_Radar, any
// vehicle, any number of them) wears the same screen. All radars of one vehicle, built-in or fitted, share its one render
// target, so another unit costs nothing per frame -- see "the fitted radars" below.
//
// shortcut: one flat sea level; a lake would read its depth against the sea.
// shortcut: render targets are made per vehicle (outer = the vehicle), so they go with it; re-entering the same sub reuses them.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>
#include "../include/mt_plugin.hpp"
#include "../include/bt_weather.h"

namespace subdash {
using namespace mt;

static const wchar_t* SD_INI = L"boats.ini";
static double jam = 0;   // 0..1, the Storm Weather plugin's: echoes drop out and the face fills with noise
struct R { int idx; uintptr_t o; };
static bool live(const R& r) { return r.o && api->object(r.idx) == r.o; }
static R refOf(uintptr_t o) { return o ? R{get<int>(o + L().obj_index, -1), o} : R{-1, 0}; }

struct Buf {
    alignas(16) unsigned char b[512];
    Buf() { memset(b, 0, sizeof b); }
    template <class T> void set(int o, const T& v) { if (o >= 0 && o + (int)sizeof(T) <= (int)sizeof b) memcpy(b + o, &v, sizeof v); }
    template <class T> T at(int o) const { T v{}; if (o >= 0) memcpy(&v, b + o, sizeof v); return v; }
};
struct V2 { double x, y; };
struct Col { float r, g, b, a; };
struct FStr { const wchar_t* data; int num, max; };
struct FN { uint32_t idx, num; };

static bool inited, ok, disabled;
static double kRange = 600, kMaxDepth = 300, kGlow = 1, kSweep = 4, kText = 1, kZero = 250, kSee = 20;
static uintptr_t gameplayCDO, renderCDO, fPawn, fParent, fComps, cSMC, cVeh, fMid, fMatIdx, fTex, fScalar,
                 fCreateRT, fClear, fBegin, fEnd, fLine, fPoly, fText, font;
static int oRoot = -1, oRelLoc = -1, oRelRot = -1;
// parameter offsets
static int pM_Elem, pM_Src, pM_Ret, pI_Name, pI_Ret, pT_Name, pT_Val, pS_Name, pS_Val,
           pC_Ctx, pC_W, pC_H, pC_Fmt, pC_Clear, pC_Ret, pK_Ctx, pK_RT, pK_Col, pB_Ctx, pB_RT, pB_Canvas, pB_Ctxt, pE_Ctx, pE_Ctxt,
           pL_A, pL_B, pL_T, pL_C, pP_Tex, pP_Pos, pP_Rad, pP_N, pP_C,
           pX_Font, pX_Text, pX_Pos, pX_Scale, pX_Col, pX_Kern, pX_Sh, pX_ShOff, pX_CX, pX_CY, pX_Out, pX_OutC;
static int ctxSize = 16;
static uintptr_t kslCDO, fCompLoc, fBounds, fTrace;
static int pCL_Ret = -1, pGB_Comp = -1, pGB_Org = -1, pGB_Rad = -1, pLT_Ctx = -1, pLT_A = -1, pLT_B = -1, pLT_Ch = -1, pLT_Cx = -1,
           pLT_Ign = -1, pLT_Dbg = -1, pLT_Self = -1, pLT_Ret = -1;
static bool visOk;

static void init() {
    inited = true;
    disabled = iniInt(SD_INI, L"SubDash", L"Disabled", 0) != 0;
    kRange = iniNum(SD_INI, L"SubDash", L"Range", 600);
    kMaxDepth = iniNum(SD_INI, L"SubDash", L"MaxDepth", 300);
    kGlow = iniNum(SD_INI, L"SubDash", L"Glow", 1);
    kSweep = iniNum(SD_INI, L"SubDash", L"SweepSeconds", 4);
    kText = iniNum(SD_INI, L"SubDash", L"TextScale", 1);
    kZero = iniNum(SD_INI, L"SubDash", L"ZeroAt", 250);
    kSee = iniNum(SD_INI, L"SubDash", L"SeeDistance", 20);
    if (kRange < 50) kRange = 50;
    if (kMaxDepth < 50) kMaxDepth = 50;
    if (kSweep < 0.5) kSweep = 0.5;
    if (disabled) { MT_LOG("sub dash: off ([SubDash] Disabled=1)"); return; }
    gameplayCDO = api->find_object("GameplayStatics", "Default__GameplayStatics", "/Script/Engine");
    renderCDO = api->find_object("KismetRenderingLibrary", "Default__KismetRenderingLibrary", "/Script/Engine");
    fPawn = api->find_object("Function", "GetPlayerPawn", "GameplayStatics");
    fParent = api->find_object("Function", "GetAttachParentActor", "Actor");
    fComps = api->find_object("Function", "K2_GetComponentsByClass", "Actor");
    cSMC = api->find_object("Class", "StaticMeshComponent", "/Script/Engine");
    cVeh = api->find_object("Class", "MTVehicle", "/Script/MotorTown");
    fMid = api->find_object("Function", "CreateDynamicMaterialInstance", "PrimitiveComponent");
    fMatIdx = api->find_object("Function", "GetMaterialIndex", "PrimitiveComponent");
    fTex = api->find_object("Function", "SetTextureParameterValue", "MaterialInstanceDynamic");
    fScalar = api->find_object("Function", "SetScalarParameterValue", "MaterialInstanceDynamic");
    fCreateRT = api->find_object("Function", "CreateRenderTarget2D", "KismetRenderingLibrary");
    fClear = api->find_object("Function", "ClearRenderTarget2D", "KismetRenderingLibrary");
    fBegin = api->find_object("Function", "BeginDrawCanvasToRenderTarget", "KismetRenderingLibrary");
    fEnd = api->find_object("Function", "EndDrawCanvasToRenderTarget", "KismetRenderingLibrary");
    fLine = api->find_object("Function", "K2_DrawLine", "Canvas");
    fPoly = api->find_object("Function", "K2_DrawPolygon", "Canvas");
    fText = api->find_object("Function", "K2_DrawText", "Canvas");
    uintptr_t cActor = api->find_object("Class", "Actor", "/Script/Engine"), cScene = api->find_object("Class", "SceneComponent", "/Script/Engine");
    if (cActor) oRoot = off(cActor, "RootComponent");
    if (cScene) { oRelLoc = off(cScene, "RelativeLocation"); oRelRot = off(cScene, "RelativeRotation"); }
    uintptr_t need[] = {gameplayCDO, renderCDO, fPawn, fParent, fComps, cSMC, cVeh, fMid, fMatIdx, fTex, fScalar, fCreateRT, fClear, fBegin, fEnd, fLine, fPoly, fText};
    for (uintptr_t f : need) if (!f) { MT_LOG("sub dash: FAILED, engine functions not found -- the instruments stay dark"); return; }
    if (oRoot < 0 || oRelLoc < 0 || oRelRot < 0) { MT_LOG("sub dash: FAILED, actor layout not found"); return; }
    pM_Elem = off(fMid, "ElementIndex"); pM_Src = off(fMid, "SourceMaterial"); pM_Ret = off(fMid, "ReturnValue");
    pI_Name = off(fMatIdx, "MaterialSlotName"); pI_Ret = off(fMatIdx, "ReturnValue");
    pT_Name = off(fTex, "ParameterName"); pT_Val = off(fTex, "Value");
    pS_Name = off(fScalar, "ParameterName"); pS_Val = off(fScalar, "Value");
    pC_Ctx = off(fCreateRT, "WorldContextObject"); pC_W = off(fCreateRT, "Width"); pC_H = off(fCreateRT, "Height");
    pC_Fmt = off(fCreateRT, "Format"); pC_Clear = off(fCreateRT, "ClearColor"); pC_Ret = off(fCreateRT, "ReturnValue");
    pK_Ctx = off(fClear, "WorldContextObject"); pK_RT = off(fClear, "TextureRenderTarget"); pK_Col = off(fClear, "ClearColor");
    pB_Ctx = off(fBegin, "WorldContextObject"); pB_RT = off(fBegin, "TextureRenderTarget"); pB_Canvas = off(fBegin, "Canvas");
    pB_Ctxt = off(fBegin, "Context"); pE_Ctx = off(fEnd, "WorldContextObject"); pE_Ctxt = off(fEnd, "Context");
    pL_A = off(fLine, "ScreenPositionA"); pL_B = off(fLine, "ScreenPositionB"); pL_T = off(fLine, "Thickness"); pL_C = off(fLine, "RenderColor");
    pP_Tex = off(fPoly, "RenderTexture"); pP_Pos = off(fPoly, "ScreenPosition"); pP_Rad = off(fPoly, "Radius");
    pP_N = off(fPoly, "NumberOfSides"); pP_C = off(fPoly, "RenderColor");
    pX_Font = off(fText, "RenderFont"); pX_Text = off(fText, "RenderText"); pX_Pos = off(fText, "ScreenPosition");
    pX_Scale = off(fText, "Scale"); pX_Col = off(fText, "RenderColor"); pX_Kern = off(fText, "Kerning");
    pX_Sh = off(fText, "ShadowColor"); pX_ShOff = off(fText, "ShadowOffset"); pX_CX = off(fText, "bCentreX");
    pX_CY = off(fText, "bCentreY"); pX_Out = off(fText, "bOutlined"); pX_OutC = off(fText, "OutlineColor");
    int ints[] = {pM_Elem, pM_Ret, pI_Name, pI_Ret, pT_Name, pT_Val, pS_Name, pS_Val, pC_Ctx, pC_W, pC_H, pC_Fmt, pC_Ret, pK_Ctx, pK_RT,
                  pB_Ctx, pB_RT, pB_Canvas, pB_Ctxt, pE_Ctx, pE_Ctxt, pL_A, pL_B, pL_T, pL_C, pP_Pos, pP_Rad, pP_N, pP_C, pX_Text, pX_Pos, pX_Col};
    for (int o : ints) if (o < 0) { MT_LOG("sub dash: FAILED, a parameter was not found -- the instruments stay dark"); return; }
    // the engine's own Roboto (GEngine's small font) for the numbers; without one the dials are drawn without text
    font = api->find_object("Font", "Roboto", "/Engine/EngineFonts/Roboto");
    if (!font) font = api->find_object("Font", "RobotoDistanceField", "/Engine/EngineFonts/RobotoDistanceField");
    if (!font)
        for (int i = 0, n = api->num_objects(); i < n && !font; i++) {
            uintptr_t o = api->object(i);
            if (o && !isCDO(o) && objName(classOf(o)) == "Font") font = o;
        }
    kslCDO = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    fCompLoc = api->find_object("Function", "K2_GetComponentLocation", "SceneComponent");
    fBounds = api->find_object("Function", "GetComponentBounds", "KismetSystemLibrary");
    fTrace = api->find_object("Function", "LineTraceSingle", "KismetSystemLibrary");
    if (kslCDO && fCompLoc && fBounds && fTrace) {
        pCL_Ret = off(fCompLoc, "ReturnValue");
        pGB_Comp = off(fBounds, "Component"); pGB_Org = off(fBounds, "Origin"); pGB_Rad = off(fBounds, "SphereRadius");
        pLT_Ctx = off(fTrace, "WorldContextObject"); pLT_A = off(fTrace, "Start"); pLT_B = off(fTrace, "End");
        pLT_Ch = off(fTrace, "TraceChannel"); pLT_Cx = off(fTrace, "bTraceComplex"); pLT_Ign = off(fTrace, "ActorsToIgnore");
        pLT_Dbg = off(fTrace, "DrawDebugType"); pLT_Self = off(fTrace, "bIgnoreSelf"); pLT_Ret = off(fTrace, "ReturnValue");
        int v[] = {pCL_Ret, pGB_Comp, pGB_Org, pGB_Rad, pLT_Ctx, pLT_A, pLT_B, pLT_Ch, pLT_Cx, pLT_Ign, pLT_Dbg, pLT_Self, pLT_Ret};
        visOk = true;
        for (int o : v) if (o < 0 || o > 500) visOk = false;
    }
    MT_LOG("sub dash: ready (radar %.0f m, dial 0-%.0f m, font %s, %s)", kRange, kMaxDepth, font ? objName(font).c_str() : "none: no numbers",
           visOk ? "drawn for whoever sees it" : "seat only: the sight check's engine functions were not found");
    ok = true;
}

// ---- drawing ----
static uintptr_t canvas;
// 30 Nov 2026: each name_index walks the whole FName pool (~11 ms); face() asked four on every dash setup and every
// headlight toggle. The names used on the game thread are looked up on the scan thread (prewarmNames, every 5 s until
// found) and read from here; a name not in the table, or not found yet, is asked as before.
static const char* kNames[] = {"Texture", "EmissiveMultiplier", "Additional Opacity", "RadarFace", "DepthFace", "NetDrop"};
static volatile LONG kNameIds[sizeof kNames / sizeof kNames[0]];
static void prewarmNames() {   // the scan thread
    for (size_t i = 0; i < sizeof kNames / sizeof kNames[0]; i++)
        if (!kNameIds[i]) InterlockedExchange(&kNameIds[i], (LONG)api->name_index(kNames[i]));
}
static uint32_t cachedName(const char* s) {
    for (size_t i = 0; i < sizeof kNames / sizeof kNames[0]; i++)
        if (!strcmp(s, kNames[i])) {
            if (LONG id = InterlockedCompareExchange(&kNameIds[i], 0, 0)) return (uint32_t)id;
            uint32_t id = (uint32_t)api->name_index(s);
            if (id) InterlockedExchange(&kNameIds[i], (LONG)id);
            return id;
        }
    return (uint32_t)api->name_index(s);
}
static FN nameOf(const char* s) { return FN{cachedName(s), 0}; }
static void line(double ax, double ay, double bx, double by, double t, Col c) {
    Buf p; p.set(pL_A, V2{ax, ay}); p.set(pL_B, V2{bx, by}); p.set(pL_T, (float)t); p.set(pL_C, c);
    api->process_event(canvas, fLine, p.b);
}
static void disc(double x, double y, double r, Col c, int sides = 48) {
    Buf p; p.set(pP_Tex, (uintptr_t)0); p.set(pP_Pos, V2{x, y}); p.set(pP_Rad, V2{r, r}); p.set(pP_N, sides); p.set(pP_C, c);
    api->process_event(canvas, fPoly, p.b);
}
static void text(const wchar_t* s, double x, double y, double scale, Col c) {
    if (!font) return;
    int n = (int)wcslen(s) + 1;
    Buf p; p.set(pX_Font, font); p.set(pX_Text, FStr{s, n, n}); p.set(pX_Pos, V2{x, y}); p.set(pX_Scale, V2{scale * kText, scale * kText});
    p.set(pX_Col, c); p.set(pX_Kern, 0.0f); p.set(pX_Sh, Col{0, 0, 0, 0}); p.set(pX_ShOff, V2{0, 0});
    p.set(pX_CX, true); p.set(pX_CY, true); p.set(pX_Out, false); p.set(pX_OutC, Col{0, 0, 0, 1});
    api->process_event(canvas, fText, p.b);
}
static Col mix(Col a, Col b, double t) { return Col{(float)(a.r + (b.r - a.r) * t), (float)(a.g + (b.g - a.g) * t), (float)(a.b + (b.b - a.b) * t), 1}; }

// Clear the target, then Begin -> draw -> End; draw gets the canvas in `canvas`.
template <class F> static bool paint(uintptr_t world, uintptr_t rt, Col bg, F draw) {
    { Buf p; p.set(pK_Ctx, world); p.set(pK_RT, rt); p.set(pK_Col, bg); api->process_event(renderCDO, fClear, p.b); }
    Buf b; b.set(pB_Ctx, world); b.set(pB_RT, rt);
    api->process_event(renderCDO, fBegin, b.b);
    canvas = b.at<uintptr_t>(pB_Canvas);
    if (canvas) draw();
    Buf e; e.set(pE_Ctx, world);
    memcpy(e.b + pE_Ctxt, b.b + pB_Ctxt, ctxSize);      // the context struct, as Begin filled it
    api->process_event(renderCDO, fEnd, e.b);           // always End what Begin opened
    canvas = 0;
    return true;
}

static const double SZ = 512, C = 256;
static const Col DEPTH_BG{0.015f, 0.018f, 0.022f, 1}, RADAR_BG{0.006f, 0.03f, 0.016f, 1};

// The instrument light (25 Nov 2026, the user: "the radar screen and the depth gauge must light up when the vehicle's
// headlights are on and go dark again when they go off"). The Sea plugin knows the headlight state and sets lightsOn;
// the faces are drawn lit or dark, and the material's own emissive follows.
static bool (*lightsOn)(uintptr_t veh) = nullptr;
// 23 Dec 2026: the sub's own oxygen tank (boats.cpp subair), 0..1, or < 0 for a boat that has none
static double (*oxygenOf)(uintptr_t veh) = nullptr;
// polish (23 Dec 2026, the user: the radar "keeps working with the engine off"): every gauge in the game stops with the
// engine, so the instruments run only while it runs (boats.cpp hands engineRunning over); off, both faces are black
static bool (*powered)(uintptr_t veh) = nullptr;
static bool lit, poweredWas = true;

static void drawDepth(double depthM, double o2 = -1) {
    const Col ring{lit ? 0.95f : 0.30f, lit ? 0.62f : 0.32f, lit ? 0.22f : 0.34f, 1}, ink{0.92f, 0.93f, 0.90f, 1}, amber{1.0f, 0.62f, 0.12f, 1};
    disc(C, C, 255, ring); disc(C, C, 246, DEPTH_BG);
    auto ang = [](double v) { return (-135 + 270 * (v / kMaxDepth)) * 3.14159265358979 / 180; };   // 0 = up, clockwise
    const double step = kMaxDepth <= 150 ? 5 : 10, major = kMaxDepth <= 150 ? 25 : 50;
    for (double v = 0; v <= kMaxDepth + 0.01; v += step) {
        bool big = fmod(v + 0.01, major) < 0.1;
        double a = ang(v), s = sin(a), c = -cos(a), r0 = big ? 200 : 218;
        line(C + s * r0, C + c * r0, C + s * 238, C + c * 238, big ? 6 : 2.5, big ? ink : Col{lit ? 0.85f : 0.6f, lit ? 0.7f : 0.62f, lit ? 0.5f : 0.62f, 1});
        if (big) { wchar_t t[16]; swprintf(t, 16, L"%.0f", v); text(t, C + s * 165, C + c * 165, 1.6, ink); }
    }
    text(L"DEPTH", C, C - 82, 1.4, lit ? Col{0.95f, 0.7f, 0.35f, 1} : Col{0.55f, 0.6f, 0.62f, 1});
    text(L"m", C, C - 52, 1.3, lit ? Col{0.95f, 0.7f, 0.35f, 1} : Col{0.55f, 0.6f, 0.62f, 1});
    // the digital readout under the hub
    line(C - 78, C + 118, C + 78, C + 118, 52, Col{0.03f, 0.03f, 0.03f, 1});
    { wchar_t t[24]; swprintf(t, 24, L"%.1f", depthM < 0 ? 0.0 : depthM); text(t, C, C + 118, 2.0, amber); }
    double v = depthM < 0 ? 0 : depthM > kMaxDepth * 1.02 ? kMaxDepth * 1.02 : depthM, a = ang(v), s = sin(a), c = -cos(a);
    line(C - s * 40, C - c * 40, C + s * 215, C + c * 215, 8, Col{1.0f, 0.42f, 0.08f, 1});
    disc(C, C, 20, Col{0.12f, 0.12f, 0.13f, 1}); disc(C, C, 9, Col{0.5f, 0.5f, 0.52f, 1});
    if (o2 >= 0) {   // 23 Dec 2026: the oxygen tank, in the dial's empty bottom sector; amber under 25 %, red under 10 %
        // polish (the user: "hard to see on the depth dial"): bigger figures, a thick bar on a dark track with a light frame
        // and quarter marks, and under 25 % the label blinks
        const double f = o2 > 1 ? 1 : o2;
        const Col oc = f < 0.10 ? Col{1.0f, 0.18f, 0.12f, 1} : f < 0.25 ? amber : Col{0.45f, 0.95f, 0.55f, 1};
        const bool blinkOff = f < 0.25 && (GetTickCount64() / 400) % 2 == 0;
        wchar_t t[24]; swprintf(t, 24, L"O2  %.0f%%", 100 * f);
        // tug2 r6 (25 Dec 2026, the user: the bar overlapped the ring and went outside it): a thick line's square caps reach
        // half its thickness past each end, and at y + 210 the frame's corners stood outside the face (inner radius 246:
        // half width 99 at y + 225). Now the bar's outer corners (+-82, y + 202) sit >= 50 inside the face and under the
        // last ticks (+-141..168 at y +141..168); the figures above it, under the depth readout (to y + 144).
        if (!blinkOff) text(t, C, C + 160, 1.7, oc);
        const double x0 = C - 70, x1 = C + 70, y = C + 192;
        line(x0 - 2, y, x1 + 2, y, 20, Col{0.75f, 0.77f, 0.78f, 1});   // the frame (caps: +-10 more)
        line(x0, y, x1, y, 14, Col{0.02f, 0.02f, 0.02f, 1});           // the track
        if (f > 0.005) line(x0, y, x0 + (x1 - x0) * f, y, 14, oc);
        for (int q = 1; q < 4; q++) { const double xq = x0 + (x1 - x0) * q / 4; line(xq, y - 7, xq, y + 7, 2, Col{0.02f, 0.02f, 0.02f, 1}); }
    }
}

struct Blip { double fwd, right; };
// 18 Dec 2026 sub2 (the user: "being able to see the shape of the ship would make sense, instead of just one dot, so you have
// a reference"): every vessel round the player as its hull outline, the player's own at the centre. boats.cpp feeds the
// hull boxes it already measures (centre of the box in the world, heading, half length and half beam, cm), 10 a second.
struct Hull { uintptr_t v; double x, y, yaw, hl, hw; };
static std::vector<Hull> hulls;
struct Ship { double fwd, right, yaw, hl, hw; bool own; };   // m, relative to the player's heading (yaw in rad)
// an outline with a pointed bow, at least minHalf px long so a dinghy still reads as a boat (the beam keeps its share)
static void outline(const Ship& s, double scale, double minHalf, double t, Col c) {
    double k = s.hl * scale < minHalf ? minHalf / (s.hl * scale > 0.01 ? s.hl * scale : 0.01) : 1;
    double L = s.hl * scale * k, W = s.hw * scale * k;
    double cx = C + s.right * scale, cy = C - s.fwd * scale;
    double fx = sin(s.yaw), fy = -cos(s.yaw), rx = cos(s.yaw), ry = sin(s.yaw);   // screen: up = ahead, x right
    auto P = [&](double a, double b, double& x, double& y) { x = cx + fx * a + rx * b; y = cy + fy * a + ry * b; };
    const double sh = L - (W < L * 0.4 ? W : L * 0.4);       // where the bow starts to narrow
    double pts[5][2];
    P(-L, -W, pts[0][0], pts[0][1]); P(sh, -W, pts[1][0], pts[1][1]); P(L, 0, pts[2][0], pts[2][1]);
    P(sh, W, pts[3][0], pts[3][1]); P(-L, W, pts[4][0], pts[4][1]);
    for (int i = 0; i < 5; i++) line(pts[i][0], pts[i][1], pts[(i + 1) % 5][0], pts[(i + 1) % 5][1], t, c);
}
// tug2 (24 Dec 2026, the user's rule): a ping is bright as the sweep passes and GONE by the time the sweep is three quarters
// of the way round (seen through quarters 1-2, not at 3). Time since the pass = behind / 360 x SweepSeconds, gone at
// 0.75 x SweepSeconds: 1 at the pass, 0.54 a quarter on, 0.19 at half a turn, 0 at three quarters (an exponential that is
// 0 there reads as nothing by half a turn already). The caller drops anything under 0.03.
static double ping(double behindDeg) {
    const double t = behindDeg / 360 * kSweep, gone = 0.75 * kSweep, a = 1 - t / gone;
    return a > 0 ? a * sqrt(a) : 0;
}
static void drawRadar(const std::vector<Blip>& blips, double sweepDeg, const std::vector<Ship>& ships = {}) {
    const Col grid{lit ? 0.12f : 0.06f, lit ? 0.52f : 0.30f, lit ? 0.24f : 0.14f, 1}, green{0.25f, 1.0f, 0.45f, 1}, gold{1.0f, 0.78f, 0.18f, 1};
    const double RR = 236;                                  // screen radius of the radar's range
    disc(C, C, 255, lit ? Col{0.35f, 0.42f, 0.32f, 1} : Col{0.18f, 0.19f, 0.2f, 1}); disc(C, C, 246, RADAR_BG);
    for (int k = 1; k <= 3; k++) {                          // range rings at a third each: a ring is 2 discs
        double r = RR * k / 3;
        disc(C, C, r + 1.5, grid, 64); disc(C, C, r - 1.5, RADAR_BG, 64);
    }
    line(C - RR, C, C + RR, C, 2, grid); line(C, C - RR, C, C + RR, 2, grid);
    // the sweep and its fading trail (opaque, mixed into the background: the face reads its alpha)
    for (int i = 24; i >= 0; i--) {
        double a = (sweepDeg - i * 2.5) * 3.14159265358979 / 180;
        Col c = mix(RADAR_BG, green, i == 0 ? 1.0 : 0.55 * (1 - i / 25.0));
        line(C, C, C + sin(a) * RR, C - cos(a) * RR, i == 0 ? 4 : 6, c);
    }
    for (const Blip& b : blips) {
        double x = C + b.right / kRange * RR, y = C - b.fwd / kRange * RR;
        double brg = atan2(b.right, b.fwd) * 180 / 3.14159265358979;
        double behind = fmod(sweepDeg - brg + 720, 360);       // degrees since the sweep passed it
        double glow = ping(behind);
        if (glow < 0.03 || rand() < jam * RAND_MAX) continue;
        disc(x, y, 11, mix(RADAR_BG, gold, glow * 0.45), 16);
        disc(x, y, 6.5, mix(RADAR_BG, gold, glow), 16);
    }
    const Col me{0.85f, 0.95f, 0.9f, 1}, cyan{0.35f, 0.85f, 1.0f, 1};
    bool ownDrawn = false;
    for (const Ship& s : ships) {
        if (s.own) { outline(s, RR / kRange, 14, 3.5, me); ownDrawn = true; continue; }
        double brg = atan2(s.right, s.fwd) * 180 / 3.14159265358979;
        double glow = ping(fmod(sweepDeg - brg + 720, 360));   // the yellow dots' rule
        if (glow < 0.03 || rand() < jam * RAND_MAX) continue;
        outline(s, RR / kRange, 6, 2.5, mix(RADAR_BG, cyan, glow));
    }
    for (int i = (int)(jam * 60); i > 0; i--) {   // clutter
        const double a = rand() * 6.2832 / RAND_MAX, q = RR * sqrt(rand() / (double)RAND_MAX);
        disc(C + cos(a) * q, C + sin(a) * q, 2.0 + 3.0 * rand() / RAND_MAX, mix(RADAR_BG, green, 0.25 + 0.6 * rand() / RAND_MAX), 6);
    }
    // the boat: a chevron at the centre, nose up (no hull known for it)
    if (!ownDrawn) { line(C, C - 14, C - 10, C + 12, 3.5, me); line(C, C - 14, C + 10, C + 12, 3.5, me); line(C - 10, C + 12, C + 10, C + 12, 3.5, me); }
    wchar_t t[32];
    swprintf(t, 32, L"%.0f m", kRange); text(t, C + 168, C - 212, 1.2, grid);
    swprintf(t, 32, L"%d", (int)blips.size()); if (!blips.empty()) text(t, C - 190, C + 212, 1.5, gold);
}

// ---- the valuables: a slice of the object list each frame ----
static std::unordered_map<uintptr_t, bool> trClass;
static std::vector<R> found, building;
static int cursor;
static void scanSlice() {
    int n = api->num_objects(), end = cursor + 6000;   // ~1 s for a whole walk at 60 fps; a slice costs well under a millisecond
    if (end > n) end = n;
    for (int i = cursor; i < end; i++) {
        uintptr_t o = api->object(i);
        if (!o) continue;
        uintptr_t c = classOf(o);
        auto k = trClass.find(c);
        if (k == trClass.end()) k = trClass.emplace(c, objName(c).rfind("BP_TR_", 0) == 0).first;
        if (k->second && !isCDO(o)) building.push_back({i, o});
    }
    cursor = end;
    if (cursor >= n) { found.swap(building); building.clear(); cursor = 0; }
}

// ---- per vehicle ----
struct Dash { R veh, comp, rtDepth, rtRadar; bool lit = false; std::vector<R> faced; };   // comp: the built-in dash (0: fitted radars only); rtDepth.o == 0: a radar-only screen; faced: every component wearing the targets
static Dash cur;
static bool active;
static bool rtsLive(const Dash& d) { return live(d.rtRadar) && (!d.rtDepth.o || live(d.rtDepth)); }
static bool isDash(const std::string& n) { return n.rfind("QX_SubDash", 0) == 0 || n.rfind("QX_BoatRadar", 0) == 0; }

static uintptr_t makeRT(uintptr_t world, Col bg) {
    Buf p; p.set(pC_Ctx, world); p.set(pC_W, 512); p.set(pC_H, 512);
    p.set(pC_Fmt, (uint8_t)6);                              // RTF_RGBA16f: the canvas's linear colours as they are
    p.set(pC_Clear, bg);
    api->process_event(renderCDO, fCreateRT, p.b);
    return p.at<uintptr_t>(pC_Ret);
}
static int slotIndex(uintptr_t comp, const char* slot) {
    FN sn = nameOf(slot);
    if (!sn.idx) return -1;
    Buf q; q.set(pI_Name, sn); api->process_event(comp, fMatIdx, q.b);
    return q.at<int>(pI_Ret);
}
static bool face(uintptr_t comp, const char* slot, uintptr_t rt) {
    int idx = slotIndex(comp, slot);
    if (idx < 0) return false;
    Buf m; m.set(pM_Elem, idx); m.set(pM_Src, (uintptr_t)0); api->process_event(comp, fMid, m.b);
    uintptr_t mid = m.at<uintptr_t>(pM_Ret);
    if (!mid) return false;
    FN tn = nameOf("Texture"), en = nameOf("EmissiveMultiplier"), on = nameOf("Additional Opacity");
    if (tn.idx) { Buf t; t.set(pT_Name, tn); t.set(pT_Val, rt); api->process_event(mid, fTex, t.b); }
    if (en.idx) { Buf s; s.set(pS_Name, en); s.set(pS_Val, (float)(kGlow * (lit ? 2.2 : 1.0))); api->process_event(mid, fScalar, s.b); }
    if (on.idx) { Buf s; s.set(pS_Name, on); s.set(pS_Val, 1.0f); api->process_event(mid, fScalar, s.b); }
    return tn.idx != 0;
}
template <class F> static uintptr_t findComp(uintptr_t v, F want) {   // the actor's first static mesh component that want() takes
    Buf q; struct Arr { uintptr_t data; int num, max; };
    int oCls = off(fComps, "ComponentClass"), oRet = off(fComps, "ReturnValue");
    if (oCls < 0 || oRet < 0) return 0;
    q.set(oCls, cSMC);
    api->process_event(v, fComps, q.b);
    Arr a = q.at<Arr>(oRet);
    for (int i = 0; a.data && i < a.num && i < 512; i++) {
        uintptr_t c = get<uintptr_t>(a.data + 8ull * i);
        if (c && want(c)) return c;
    }
    return 0;
}

// ---- who sees a dash (24 Dec 2026) ----
// The user: dashboards and radar screens are live for anyone who can actually see them -- same bridge, or a deck above
// with a clear view -- and not for a lower deck, another deck or outside the ship. So the local camera decides: a dash is
// seen when the point just in front of its screen is within SeeDistance, the screen faces the camera, and a Visibility
// trace from the camera reaches that point. A player seated in that vehicle skips the trace (their own vehicle's walls
// may hold the camera), so the old seat behaviour is a subset. 4 checks a second; the nearest seen dash is drawn.
// Candidates: the vehicle the local player is in, every vessel boats.cpp lists (hulls), and extraVehicles -- a plane or
// helicopter part only has to push its vehicles there. Any of them with a QX_SubDash* / QX_BoatRadar* component counts.
// The screen's facing comes from the mesh itself: its bounds sit in front of its component origin (the panel point).
// shortcut: one dash drawn at a time (the nearest seen); two consoles side by side in view, only the nearer runs.
static double camEye[3]; static bool camOk;   // boats.cpp sets these every frame
static std::vector<uintptr_t> extraVehicles;
struct V3 { double x, y, z; };
struct Unit { R actor, comp; };
struct Known { R veh, comp; double nextLook = 0; Dash dash; std::vector<Unit> units; double unitsAt = -1; };
static std::unordered_map<uintptr_t, Known> known;
static uintptr_t compOf(uintptr_t v, double now) {
    Known& k = known[v];
    if (k.veh.o != v || !live(k.veh)) k = Known{refOf(v), R{-1, 0}, 0, Dash{}};
    if (k.comp.o && live(k.comp)) return k.comp.o;
    if (now < k.nextLook && now >= k.nextLook - 5) return 0;   // a vehicle without a dash is asked again every 5 s
    k.nextLook = now + 5;
    k.comp = refOf(findComp(v, [](uintptr_t c) { return isDash(objName(c)); }));
    return k.comp.o;
}
// ---- the fitted radars (26 Dec 2026): attachments whose child actor's class is BP_BT_Radar*. The list is re-read once a
// second (plain memory reads; the engine is asked only for an actor not met before). The screen's component is the one with
// a RadarFace slot. ----
static const std::vector<Unit>& unitsOf(uintptr_t v, double now) {
    static const int oParts = off(cVeh, "AttachmentPartsComponents"),
                     oChild = off(api->find_object("Class", "ChildActorComponent", "/Script/Engine"), "ChildActor");
    static std::unordered_map<uintptr_t, bool> radarClass;
    Known& k = known[v];
    if (oParts < 0 || oChild < 0 || (now - k.unitsAt < 1 && now >= k.unitsAt)) return k.units;
    k.unitsAt = now;
    struct Arr { uintptr_t data; int num, max; };
    const Arr a = get<Arr>(v + oParts);
    std::vector<Unit> next;
    for (int i = 0; a.data && i < a.num && i < 128; i++) {
        const uintptr_t part = get<uintptr_t>(a.data + 8ull * i), act = part ? get<uintptr_t>(part + oChild) : 0;
        if (!act) continue;
        const uintptr_t c = classOf(act);
        auto rc = radarClass.find(c);
        if (rc == radarClass.end()) rc = radarClass.emplace(c, !_strnicmp(objName(c).c_str(), "BP_BT_Radar", 11)).first;
        if (!rc->second) continue;
        auto old = std::find_if(k.units.begin(), k.units.end(), [&](const Unit& u) { return u.actor.o == act && live(u.actor) && live(u.comp); });
        if (old != k.units.end()) { next.push_back(*old); continue; }
        if (const uintptr_t comp = findComp(act, [](uintptr_t s) { return slotIndex(s, "RadarFace") >= 0; })) {
            neverCull(comp);   // the map's cull volume drops small parts at ~10 m; dress() then rebuilds its render state
            next.push_back({refOf(act), refOf(comp)});
        }
    }
    k.units.swap(next);
    return k.units;
}
// the vehicle's targets onto every radar of it that does not wear them yet (a unit just fitted, a component the game rebuilt)
static void dress(Dash& d, uintptr_t comp) {
    if (!comp || std::any_of(d.faced.begin(), d.faced.end(), [&](const R& r) { return r.o == comp && live(r); })) return;
    d.faced.erase(std::remove_if(d.faced.begin(), d.faced.end(), [](const R& r) { return !live(r); }), d.faced.end());
    if (!face(comp, "RadarFace", d.rtRadar.o)) return;
    if (d.rtDepth.o) face(comp, "DepthFace", d.rtDepth.o);
    d.faced.push_back(refOf(comp));
}
// distance in cm from the camera to the screen, or -1 when it is not seen
static double seenFrom(uintptr_t comp, bool seated, uintptr_t ignore) {
    Buf q; api->process_event(comp, fCompLoc, q.b);
    const V3 at = q.at<V3>(pCL_Ret);
    Buf b; b.set(pGB_Comp, comp); api->process_event(kslCDO, fBounds, b.b);
    const V3 o = b.at<V3>(pGB_Org); const double rad = b.at<float>(pGB_Rad);
    V3 n{o.x - at.x, o.y - at.y, o.z - at.z};
    const double nl = sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
    if (nl > 0.5) { n.x /= nl; n.y /= nl; n.z /= nl; } else n = V3{0, 0, 0};   // no offset: no facing test
    const V3 p{o.x + n.x * (rad + 5), o.y + n.y * (rad + 5), o.z + n.z * (rad + 5)};
    const V3 d{camEye[0] - p.x, camEye[1] - p.y, camEye[2] - p.z};
    const double dist = sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    if (dist > kSee * 100) return -1;
    // tug2 r3 (25 Dec 2026, the user: the sub's gauges are dark and refresh only once in a while): the facing test took the
    // direction from the component to its bounds' centre as the face's normal. True for the boats' radar pods (built off
    // the panel toward the eye), wrong for the sub's SM_Sub_Instruments, whose bulk lies FORWARD of its origin (x -4..12):
    // seen from the pilot's seat it read as "back to the camera", so the seated sub's dash was dropped and only painted on
    // the odd frame some other test passed. The vehicle you sit in skips the facing test.
    if (seated) return dist;
    if (nl > 0.5 && dist > 1 && (d.x * n.x + d.y * n.y + d.z * n.z) / dist < 0.1) return -1;   // its back or edge to the camera
    struct Arr { uintptr_t* data; int num, max; } ign{&ignore, ignore ? 1 : 0, 1};
    Buf t; t.set(pLT_Ctx, comp); t.set(pLT_A, V3{camEye[0], camEye[1], camEye[2]}); t.set(pLT_B, p);
    t.set(pLT_Ch, (uint8_t)0);   // TraceTypeQuery1 = Visibility
    t.set(pLT_Cx, false); t.set(pLT_Ign, ign); t.set(pLT_Dbg, (uint8_t)0); t.set(pLT_Self, false);
    api->process_event(kslCDO, fTrace, t.b);
    return t.at<bool>(pLT_Ret) ? -1 : dist;
}
static void forgetDead() {
    if (known.size() < 64) return;
    for (auto i = known.begin(); i != known.end();) i = live(i->second.veh) ? std::next(i) : known.erase(i);
}

// Called once a frame on the game thread. ctx: any live actor (a world context); seaBaseCm: the still-water level (0 = unknown).
static void frame(uintptr_t ctx, double seaBaseCm, double now) {
    if (!inited) init();
    if (!ok || !ctx) return;
    static double pawnAt = -1, depthAt = -1, radarAt = -1;
    if (now - pawnAt >= 0.25 || now < pawnAt) {             // who we are and what we sit in, 4 a second
        pawnAt = now;
        int oC = off(fPawn, "WorldContextObject"), oI = off(fPawn, "PlayerIndex"), oR = off(fPawn, "ReturnValue");
        Buf q; q.set(oC, ctx); q.set(oI, 0);
        api->process_event(gameplayCDO, fPawn, q.b);
        uintptr_t pawn = q.at<uintptr_t>(oR), v = 0;
        if (pawn && api->is_a(classOf(pawn), cVeh)) v = pawn;
        else if (pawn) {                                     // a passenger: the character sits on the vehicle
            Buf a; api->process_event(pawn, fParent, a.b);
            uintptr_t pa = a.at<uintptr_t>(off(fParent, "ReturnValue"));
            if (pa && api->is_a(classOf(pa), cVeh)) v = pa;
        }
        static R lastIn;                                     // the vehicle just left stays a candidate: a car is in no hull list, and its screen would freeze in view
        if (v) lastIn = refOf(v);
        // which dash: the nearest one the camera sees (above), or without the sight check the seat's, as before
        uintptr_t best = 0, bestComp = 0;
        if (visOk && camOk) {
            const uintptr_t ignore = pawn && pawn != v ? pawn : 0;   // a walker's own body, never the vehicle driven
            std::vector<uintptr_t> cand;
            auto add = [&](uintptr_t c) { if (c && std::find(cand.begin(), cand.end(), c) == cand.end()) cand.push_back(c); };
            add(v);
            if (live(lastIn)) add(lastIn.o);
            for (const Hull& h : hulls) add(h.v);
            for (uintptr_t e : extraVehicles) add(e);
            double bestD = 1e30;
            for (uintptr_t c : cand) {
                const uintptr_t comp = compOf(c, now);
                auto look = [&](uintptr_t s) { const double d = seenFrom(s, c == v, ignore); if (d >= 0 && d < bestD) { bestD = d; best = c; bestComp = comp; } };
                if (comp) look(comp);
                for (const Unit& u : unitsOf(c, now)) if (live(u.comp)) look(u.comp.o);
            }
            bestComp = best ? compOf(best, now) : 0;         // from here on: the built-in dash, if it has one
            forgetDead();
        } else if (v) { bestComp = compOf(v, now); if (bestComp || !unitsOf(v, now).empty()) best = v; }
        if (best != cur.veh.o || (best && !live(cur.veh))) {
            // no clearing on the way out any more: whoever stops seeing a screen does not see it go stale
            if (active && live(cur.veh)) { cur.lit = lit; known[cur.veh.o].dash = cur; }
            active = false;
            if (best) {
                Known& k = known[best];
                if (k.dash.comp.o == bestComp && (!bestComp || live(k.dash.comp)) && rtsLive(k.dash)) { cur = k.dash; active = true; }   // set up before
                else {   // (a failed setup is retried on the next switch)
                    Dash d{refOf(best), refOf(bestComp), R{-1, 0}, refOf(makeRT(best, RADAR_BG))};
                    if (d.rtRadar.o && bestComp && slotIndex(bestComp, "DepthFace") >= 0) d.rtDepth = refOf(makeRT(best, DEPTH_BG));   // the depth gauge only where the mesh has its face
                    d.lit = lit;
                    if (d.rtRadar.o && bestComp) dress(d, bestComp);
                    if (d.rtRadar.o && (!bestComp || !d.faced.empty())) {
                        cur = d; active = true;
                        MT_LOG("sub dash: instruments live on %s (%s, %s, %d fitted)", objName(classOf(best)).c_str(), bestComp ? objName(bestComp).c_str() : "no built-in dash",
                               d.rtDepth.o ? "radar + depth" : "radar only", (int)known[best].units.size());
                    } else MT_LOG("sub dash: %s has %s but its faces could not be set up", objName(classOf(best)).c_str(), bestComp ? objName(bestComp).c_str() : "a fitted radar");
                }
                if (active) { lit = cur.lit; poweredWas = true; }
            }
            cur.veh = refOf(best);
        }
        if (active && best && rtsLive(cur)) {
            dress(cur, bestComp);
            for (const Unit& u : known[best].units) if (live(u.comp)) dress(cur, u.comp.o);
        }
    }
    if (!active || !live(cur.veh) || !rtsLive(cur)) return;
    {
        const bool pw = !powered || powered(cur.veh.o);
        if (!pw) {
            if (poweredWas) {   // the faces go black once, as when leaving
                if (cur.rtDepth.o) { Buf k1; k1.set(pK_Ctx, cur.veh.o); k1.set(pK_RT, cur.rtDepth.o); k1.set(pK_Col, Col{0, 0, 0, 1}); api->process_event(renderCDO, fClear, k1.b); }
                Buf k2; k2.set(pK_Ctx, cur.veh.o); k2.set(pK_RT, cur.rtRadar.o); k2.set(pK_Col, Col{0, 0, 0, 1}); api->process_event(renderCDO, fClear, k2.b);
            }
            poweredWas = false;
            return;
        }
        poweredWas = true;
    }
    // the instrument light (25 Nov 2026): the faces light up with the vehicle's headlights and go dark again when they
    // go off. The Sea plugin reads the headlight state (boats.cpp) and hands it over here.
    {
        const bool nowLit = lightsOn && live(cur.veh) ? lightsOn(cur.veh.o) : false;
        if (nowLit != lit) {
            lit = nowLit; cur.lit = lit;
            for (const R& c : cur.faced) if (live(c)) {   // the game may rebuild the boat's components
                face(c.o, "RadarFace", cur.rtRadar.o);
                if (cur.rtDepth.o) face(c.o, "DepthFace", cur.rtDepth.o);
            }
        }
    }
    scanSlice();
    uintptr_t root = get<uintptr_t>(cur.veh.o + oRoot);
    double pos[3] = {0, 0, 0}, rot[3] = {0, 0, 0};
    if (!root || !rd(root + oRelLoc, pos, sizeof pos) || !rd(root + oRelRot, rot, sizeof rot)) return;
    if (cur.rtDepth.o && (now - depthAt >= 0.1 || now < depthAt)) {
        depthAt = now;
        double sea = seaBaseCm != 0 ? seaBaseCm : -22374;
        double d = (sea - pos[2] - kZero) / 100;            // 0 with the sub floating at its waterline
        const double o2 = oxygenOf ? oxygenOf(cur.veh.o) : -1;
        paint(cur.veh.o, cur.rtDepth.o, DEPTH_BG, [&] { drawDepth(d, o2); });
    }
    if (now - radarAt >= 0.05 || now < radarAt) {
        radarAt = now;
        BtWeather bw; jam = btWeather(pos[0], pos[1], pos[2], bw) ? bw.jam : 0;
        double yaw = rot[1] * 3.14159265358979 / 180, cy = cos(yaw), sy = sin(yaw);
        std::vector<Blip> blips;
        for (const R& t : found) {
            if (!live(t)) continue;                          // picked up or streamed out since the walk
            uintptr_t r = get<uintptr_t>(t.o + oRoot);
            double q[3];
            if (!r || !rd(r + oRelLoc, q, sizeof q)) continue;
            double dx = (q[0] - pos[0]) / 100, dy = (q[1] - pos[1]) / 100;
            if (dx * dx + dy * dy > kRange * kRange) continue;
            blips.push_back({dx * cy + dy * sy, -dx * sy + dy * cy});   // UE: X forward, Y right
        }
        std::vector<Ship> ships;
        // polish (23 Dec 2026, the user: "the radar is not refreshing the ships"): the other hulls come from their actors'
        // locations (boats.cpp, 10 a second) but they were placed against the root component's RELATIVE location, a second
        // source that is not the actor's location on every vehicle. Both ends now come from the same feed: the own hull's
        // place when it is in the list (the root only as a fallback).
        double ox = pos[0], oy = pos[1];
        for (const Hull& h : hulls) if (h.v == cur.veh.o) { ox = h.x; oy = h.y; }
        for (const Hull& h : hulls) {
            const bool own = h.v == cur.veh.o;
            double dx = own ? 0 : (h.x - ox) / 100, dy = own ? 0 : (h.y - oy) / 100;
            if (!own && dx * dx + dy * dy > kRange * kRange) continue;
            ships.push_back({dx * cy + dy * sy, -dx * sy + dy * cy, h.yaw - yaw, h.hl / 100, h.hw / 100, own});
        }
        double sweep = fmod(now / kSweep * 360, 360);
        paint(cur.veh.o, cur.rtRadar.o, RADAR_BG, [&] { drawRadar(blips, sweep, ships); });
    }
}
}  // namespace subdash
