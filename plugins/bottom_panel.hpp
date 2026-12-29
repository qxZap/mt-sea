// The instrument panel at the bottom of the screen, shared by the aircraft (heli.hpp) and the boats (29 Dec 2026).
// Drawing on the HUD canvas (AHUD.ReceiveDrawHUD), and hiding the game's own car gauges while a panel of ours is drawn.
// The interface is described in dc_work/round_1229c/panel_api.md. Include after mt_plugin.hpp. Game thread only.
#pragma once
#include <algorithm>
#include <cmath>
#include <vector>
#include "../include/mt_plugin.hpp"

namespace gpanel {
using namespace mt;
struct V2 { double x, y; };
struct Col { float r, g, b, a; };
struct Buf { alignas(16) unsigned char b[512]; Buf() { memset(b, 0, sizeof b); } template <class T> void set(int o, const T& v) { if (o >= 0 && o + (int)sizeof(T) <= (int)sizeof b) memcpy(b + o, &v, sizeof v); } };
inline uintptr_t canvas, fLine, fPoly, fText, font;
inline int pL_A, pL_B, pL_T, pL_C, pP_Tex, pP_Pos, pP_Rad, pP_N, pP_C, pX_Font, pX_Text, pX_Pos, pX_Scale, pX_Col, pX_CX, pX_CY, pX_Out, pX_OutC;
inline bool ok, tried;
inline double K = 1, TEXT = 1;             // K: pixels per 1080p pixel (set by begin). TEXT: the player's own text scale
inline ULONGLONG drawnAt = 0;              // when a panel was last drawn: the game's gauges are hidden only while there is one
inline const Col WHITE{0.95f, 0.96f, 0.98f, 1}, DIM{0.7f, 0.73f, 0.78f, 1}, BG{0.04f, 0.05f, 0.06f, 0.55f}, AMBER{1, 0.66f, 0.2f, 1},
                 GREEN{0.35f, 0.95f, 0.45f, 1}, RED{1, 0.25f, 0.2f, 1}, CYAN{0.4f, 0.9f, 1, 1}, YELLOW{1, 0.85f, 0.2f, 1}, FACE{0.05f, 0.055f, 0.065f, 0.85f};
inline double lim(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

inline void init() {
    tried = true;
    fLine = api->find_object("Function", "K2_DrawLine", "Canvas");
    fPoly = api->find_object("Function", "K2_DrawPolygon", "Canvas");
    fText = api->find_object("Function", "K2_DrawText", "Canvas");
    if (!fLine || !fPoly || !fText) { MT_LOG("instruments: FAILED, canvas functions not found"); return; }
    pL_A = off(fLine, "ScreenPositionA"); pL_B = off(fLine, "ScreenPositionB"); pL_T = off(fLine, "Thickness"); pL_C = off(fLine, "RenderColor");
    pP_Tex = off(fPoly, "RenderTexture"); pP_Pos = off(fPoly, "ScreenPosition"); pP_Rad = off(fPoly, "Radius"); pP_N = off(fPoly, "NumberOfSides"); pP_C = off(fPoly, "RenderColor");
    pX_Font = off(fText, "RenderFont"); pX_Text = off(fText, "RenderText"); pX_Pos = off(fText, "ScreenPosition"); pX_Scale = off(fText, "Scale");
    pX_Col = off(fText, "RenderColor"); pX_CX = off(fText, "bCentreX"); pX_CY = off(fText, "bCentreY"); pX_Out = off(fText, "bOutlined"); pX_OutC = off(fText, "OutlineColor");
    font = api->find_object("Font", "Roboto", "/Engine/EngineFonts/Roboto");
    if (!font) font = api->find_object("Font", "RobotoDistanceField", "/Engine/EngineFonts/RobotoDistanceField");
    ok = pL_A >= 0 && pL_B >= 0 && pL_T >= 0 && pL_C >= 0 && pP_Pos >= 0 && pP_Rad >= 0 && pP_N >= 0 && pP_C >= 0 && pX_Text >= 0 && pX_Pos >= 0;
    MT_LOG("instruments: %s (font %s)", ok ? "ready" : "FAILED (parameters)", font ? "Roboto" : "none");
}
// first thing in the ReceiveDrawHUD watch, only when there is something to draw: finds the canvas and its size, sets K
inline bool begin(uintptr_t hudObj, uintptr_t func, void* parms, int* W, int* H) {
    if (!tried) init();
    if (!ok) return false;
    static const int oCanvas = off(classOf(hudObj), "Canvas"), oW = off(func, "SizeX"), oH = off(func, "SizeY");
    canvas = oCanvas >= 0 ? get<uintptr_t>(hudObj + oCanvas) : 0;
    if (!canvas) return false;
    *W = oW >= 0 ? *(int*)((unsigned char*)parms + oW) : 1920; *H = oH >= 0 ? *(int*)((unsigned char*)parms + oH) : 1080;
    K = *H / 1080.0;
    return true;
}

// ---- drawing: pixels, y down ----
#ifdef PANEL_SELFTEST
inline FILE* rec = nullptr; inline double ext[4] = {1e9, 1e9, -1e9, -1e9};   // the offline test: every primitive and their box
inline void seen(double x0, double y0, double x1, double y1) { ext[0] = (std::min)(ext[0], x0); ext[1] = (std::min)(ext[1], y0); ext[2] = (std::max)(ext[2], x1); ext[3] = (std::max)(ext[3], y1); }
inline void line(double ax, double ay, double bx, double by, double t, Col c) {
    seen((std::min)(ax, bx) - t / 2, (std::min)(ay, by) - t / 2, (std::max)(ax, bx) + t / 2, (std::max)(ay, by) + t / 2);
    if (rec) fprintf(rec, "L %f %f %f %f %f %f %f %f %f\n", ax, ay, bx, by, t, c.r, c.g, c.b, c.a);
}
inline void disc(double x, double y, double r, Col c, int = 40) { seen(x - r, y - r, x + r, y + r); if (rec) fprintf(rec, "D %f %f %f %f %f %f %f\n", x, y, r, c.r, c.g, c.b, c.a); }
#else
inline void line(double ax, double ay, double bx, double by, double t, Col c) {
    Buf p; p.set(pL_A, V2{ax, ay}); p.set(pL_B, V2{bx, by}); p.set(pL_T, (float)t); p.set(pL_C, c);
    api->process_event(canvas, fLine, p.b);
}
inline void disc(double x, double y, double r, Col c, int n = 40) {
    Buf p; p.set(pP_Tex, (uintptr_t)0); p.set(pP_Pos, V2{x, y}); p.set(pP_Rad, V2{r, r}); p.set(pP_N, n); p.set(pP_C, c);
    api->process_event(canvas, fPoly, p.b);
}
#endif
inline void box(double x0, double y0, double x1, double y1, Col c) {   // a filled box as one thick line (square caps: shortened)
    double w = x1 - x0, h = y1 - y0;
    if (w <= 0 || h <= 0) return;
    if (w >= h) line(x0 + h / 2, (y0 + y1) / 2, (std::max)(x1 - h / 2, x0 + h / 2 + 0.01), (y0 + y1) / 2, h, c);
    else line((x0 + x1) / 2, y0 + w / 2, (x0 + x1) / 2, (std::max)(y1 - w / 2, y0 + w / 2 + 0.01), w, c);
}
inline void roundBox(double x0, double y0, double x1, double y1, double r, Col c) {   // rows that never overlap: one even tint
    x0 = floor(x0); y0 = floor(y0); x1 = floor(x1); y1 = floor(y1); r = floor(r);
    for (int i = 0; i < (int)r; i++) {
        const double in = r - sqrt((std::max)(0.0, r * r - (r - i - 0.5) * (r - i - 0.5)));
        line(x0 + in, y0 + i + 0.5, x1 - in, y0 + i + 0.5, 1, c); line(x0 + in, y1 - i - 0.5, x1 - in, y1 - i - 0.5, 1, c);
    }
    box(x0, y0 + r, x1, y1 - r, c);
}
inline void frame(double x0, double y0, double x1, double y1, double t, Col c) {
    line(x0, y0, x1, y0, t, c); line(x1, y0, x1, y1, t, c); line(x1, y1, x0, y1, t, c); line(x0, y1, x0, y0, t, c);
}
inline void text(const char* s, double x, double y, double sc, Col c, bool centre = true) {   // y = the middle of the line; scale 1 = 13 px high at 1080p
#ifdef PANEL_SELFTEST
    const double tz = sc * K * TEXT, w0 = strlen(s) * 7.2 * tz;   // engine Roboto at scale 1: about 13 px high, 7 px a letter
    seen(x - (centre ? w0 / 2 : 0), y - 7 * tz, x + (centre ? w0 / 2 : w0), y + 7 * tz);
    if (rec) fprintf(rec, "T %f %f %f %d %f %f %f %s\n", x, y, tz, centre, c.r, c.g, c.b, s);
#endif
    if (!font || !*s) return;
    wchar_t w[160]; int n = 0;
    for (; s[n] && n < 159; n++) w[n] = (unsigned char)s[n];
    w[n] = 0;
    struct { const wchar_t* d; int n, m; } fs{w, n + 1, n + 1};
    const double z = sc * K * TEXT;
    Buf p; p.set(pX_Font, font); p.set(pX_Text, fs); p.set(pX_Pos, V2{x, y}); p.set(pX_Scale, V2{z, z}); p.set(pX_Col, c);
    p.set(pX_CX, centre); p.set(pX_CY, true); p.set(pX_Out, true); p.set(pX_OutC, Col{0, 0, 0, 0.8f});
    api->process_event(canvas, fText, p.b);
}

// ---- the instruments ----
inline void tape(double x, double y, double w, double h, const char* label, const char* val, const char* sub, Col c) {   // a box with a number
    roundBox(x, y, x + w, y + h, 10 * K, BG);
    text(label, x + w / 2, y + 11 * K, 0.8, DIM);
    text(val, x + w / 2, y + h * (sub && *sub ? 0.5 : 0.6), 1.6, c);
    if (sub && *sub) text(sub, x + w / 2, y + h - 10 * K, 0.75, DIM);
}
inline void bar(double x, double y, double w, double h, double frac, const char* label, Col c) {   // label above, percent below
    roundBox(x, y, x + w, y + h, 6 * K, BG);
    double f = lim(frac, 0, 1);
    if (f > 0.005) { const double fh = (h - 4 * K) * f; roundBox(x + 2 * K, y + h - 2 * K - fh, x + w - 2 * K, y + h - 2 * K, (std::min)(5 * K, fh / 2), c); }
    char v[16]; snprintf(v, sizeof v, "%.0f%%", f * 100);
    text(label, x + w / 2, y - 10 * K, 0.75, DIM);
    text(v, x + w / 2, y + h + 11 * K, 0.85, WHITE);
}
inline void lamp(double x, double y, double w, double h, const char* label, bool lit, Col c) {   // a warning lamp: dark legend when out, coloured when lit
    if (lit) { roundBox(x, y, x + w, y + h, 4 * K, Col{c.r * 0.55f, c.g * 0.55f, c.b * 0.55f, 0.9f}); text(label, x + w / 2, y + h / 2, 0.8, WHITE); }
    else { roundBox(x, y, x + w, y + h, 4 * K, Col{BG.r, BG.g, BG.b, 0.4f}); text(label, x + w / 2, y + h / 2, 0.8, Col{0.52f, 0.55f, 0.6f, 1}); }
}
struct Band { double from, to; Col c; double in = 0; };   // a coloured arc on the scale, `in` 1080p pixels inside the rim
struct Dial {
    const char* label = ""; double lo = 0, hi = 100, step = 20 /* a number every */, minor = 10 /* a tick every */, unit = 1 /* the numbers are divided by this */;
    std::vector<Band> bands; std::vector<double> redLines;
};
inline double dialDeg(const Dial& d, double v) { return 135 + 270 * lim((v - d.lo) / (d.hi - d.lo), 0, 1); }   // screen degrees (0 right, 90 down): 7:30 -> 4:30, clockwise
inline void dial(double cx, double cy, double R, const Dial& d, double v, const char* readout, Col rc = WHITE) {
    const double D = 3.14159265358979 / 180;
    auto ray = [&](double a, double r0, double r1, double t, Col c) { line(cx + cos(a * D) * r0, cy + sin(a * D) * r0, cx + cos(a * D) * r1, cy + sin(a * D) * r1, t, c); };
    disc(cx, cy, R + 3 * K, Col{0.1f, 0.1f, 0.12f, 1}); disc(cx, cy, R, FACE);
    for (auto& b : d.bands) {
        const double a0 = dialDeg(d, b.from), a1 = dialDeg(d, b.to); const int n = (std::max)(1, (int)ceil((a1 - a0) / 7)); const double r = R - (3 + b.in) * K;
        for (int i = 0; i < n; i++) { const double p = (a0 + (a1 - a0) * i / n) * D, q = (a0 + (a1 - a0) * (i + 1) / n) * D; line(cx + cos(p) * r, cy + sin(p) * r, cx + cos(q) * r, cy + sin(q) * r, 4 * K, b.c); }
    }
    const int n = (int)floor((d.hi - d.lo) / d.minor + 1e-6), every = (std::max)(1, (int)lround(d.step / d.minor));
    for (int i = 0; i <= n; i++) {
        const double x = d.lo + i * d.minor, a = dialDeg(d, x); const bool big = i % every == 0;
        ray(a, R - (big ? 11 : 8) * K, R - 1 * K, (big ? 2 : 1.2) * K, WHITE);
        if (big) { char t[16]; snprintf(t, sizeof t, "%.0f", x / d.unit); text(t, cx + cos(a * D) * (R - 20 * K), cy + sin(a * D) * (R - 20 * K), 0.72, WHITE); }
    }
    for (double x : d.redLines) ray(dialDeg(d, x), R - 14 * K, R + 1 * K, 3.5 * K, RED);
    text(d.label, cx, cy - R * 0.3, 0.7, DIM);
    const double a = dialDeg(d, v);
    ray(a + 180, 0, 0.16 * R, 3.5 * K, WHITE); ray(a, 0, R - 14 * K, 2.6 * K, WHITE);
    disc(cx, cy, 5 * K, Col{0.2f, 0.21f, 0.23f, 1}, 16);
    text(readout, cx, cy + R * 0.62, 1.35, rc);
}
// a scale from 0 to a little over `most` with a sensible number of numbers on it
inline Dial scale(const char* label, double most, double unit = 1) {
    Dial d; d.label = label; d.unit = unit; double s = 1;
    for (;;) { bool done = false; for (double m : {1.0, 2.0, 5.0}) if (most / (s * m) <= 8) { d.step = s * m; done = true; break; } if (done) break; s *= 10; }
    d.minor = d.step / 2; d.hi = ceil(most / d.minor - 1e-6) * d.minor; return d;
}

// ---- the game's own driving gauges (W_DrivingHUD, bottom right) ----
// PlayerController.InGameHUDWidget.DrivingHUD; every group is found from a widget the game itself keeps a pointer to, up to
// the child of the canvas that holds it. Moved off the screen by the render transform, not hidden: the game itself switches
// visibility on some of them (settings, damage lamps), and a gauge moved back is exactly as the game wants it. In the asset
// none of them has a translation, so "back" is always (0, 0): two plugins handing over to each other cannot save a wrong one.
struct Ref { int idx = -1; uintptr_t o = 0; };
inline bool alive(const Ref& r) { return r.o && api->object(r.idx) == r.o && !(get<uint32_t>(r.o + L().obj_flags) & 0x40000000u); }
inline uintptr_t live(uintptr_t o) { const int i = o ? get<int>(o + L().obj_index, -1) : -1; return i >= 0 && api->object(i) == o ? o : 0; }
inline uintptr_t member(uintptr_t o, const char* n) { const int at = o ? off(classOf(o), n) : -1; return at >= 0 ? live(get<uintptr_t>(o + at)) : 0; }
inline uintptr_t drivingHud(uintptr_t pc) {   // every tick: the two offsets are looked up once
    static int oIn = -1, oDr = -1; if (!pc) return 0;
    if (oIn < 0) oIn = off(classOf(pc), "InGameHUDWidget");
    const uintptr_t in = oIn >= 0 ? live(get<uintptr_t>(pc + oIn)) : 0; if (!in) return 0;
    if (oDr < 0) oDr = off(classOf(in), "DrivingHUD");
    return oDr >= 0 ? live(get<uintptr_t>(in + oDr)) : 0;
}
inline const char* const GAUGES[] = {"TachoMeter", "GearWidget", "DigitalSpeedometer", "CoolantTempGauge" /* with fuel, consumption, boost, damage lamps, shifter */,
                                     "SpeedLimitSignWidget", "PedalsBorder", "SteeringOverlay", "GMeterWidget"};   // the last three stand where the panel is
inline void moveWidget(uintptr_t w, double x) {
    static uintptr_t f = api->find_object("Function", "SetRenderTranslation", "Widget"); static const int p = f ? off(f, "Translation") : -1;
    if (p >= 0) { Buf q; q.set(p, V2{x, 0}); api->process_event(w, f, q.b); }
}
// Call once per game tick, always, with `hide` = this machine's player works the panel now. Not hidden unless a panel was
// drawn within the last second (HUD off, drawing failed, a setting: then the game's gauges stay). A new world has new widgets.
inline void gameGauges(uintptr_t pc, bool hide) {
    static const double AWAY = 100000; static std::vector<Ref> moved; static Ref from; static bool said = false;
    const uintptr_t hud = hide && GetTickCount64() - drawnAt < 1000 ? drivingHud(pc) : 0;
    if (moved.size() && (!hud || hud != from.o || !alive(from))) { for (auto& r : moved) if (alive(r)) moveWidget(r.o, 0); moved.clear(); }
    if (!hud) return;
    if (moved.empty()) {
        static uintptr_t cCanvas = api->find_object("Class", "CanvasPanel", "/Script/UMG"), fParent = api->find_object("Function", "GetParent", "Widget");
        if (!cCanvas || !fParent) return;
        from = Ref{get<int>(hud + L().obj_index, -1), hud};
        for (const char* n : GAUGES) {
            uintptr_t w = member(hud, n);
            for (int i = 0; w && i < 8; i++) { uintptr_t up = 0; api->process_event(w, fParent, &up); if (!live(up)) { w = 0; break; } if (api->is_a(classOf(up), cCanvas)) break; w = up; }
            if (w) moved.push_back(Ref{get<int>(w + L().obj_index, -1), w});
        }
        if (!said) { said = true; MT_LOG("instruments: %zu of %zu groups of the game's driving gauges hidden while our panel is up", moved.size(), sizeof GAUGES / sizeof *GAUGES); }
    }
    static uintptr_t cW = api->find_object("Class", "Widget", "/Script/UMG"); static const int oT = cW ? off(cW, "RenderTransform") : -1;   // FWidgetTransform: Translation first
    for (auto& r : moved) if (alive(r) && (oT < 0 || get<double>(r.o + oT) != AWAY)) moveWidget(r.o, AWAY);
}
// what the hidden gauges say, read from the game's own widgets (they keep running): the panel shows it instead
struct Readings { double fuel = -1, temp = -1 /* 0..1, -1 = the game shows none */; bool hot = false, engine = false, radiator = false, body = false, tyres = false, brakes = false /* its damage lamps */; };
inline Readings readings(uintptr_t pc) {
    Readings r; const uintptr_t hud = drivingHud(pc); if (!hud) return r;
    static uintptr_t cW = api->find_object("Class", "Widget", "/Script/UMG"); static const int oV = cW ? off(cW, "Visibility") : -1;
    auto shown = [&](uintptr_t w) { const uint8_t v = w && oV >= 0 ? get<uint8_t>(w + oV, 1) : 1; return v != 1 && v != 2; };   // Collapsed, Hidden
    auto gauge = [&](const char* n, bool* red) {
        const uintptr_t g = member(hud, n), b = member(g, "GaugeProgressBar"); const int oP = b ? off(classOf(b), "Percent") : -1, oC = b ? off(classOf(b), "FillColorAndOpacity") : -1;
        if (!shown(g) || oP < 0) return -1.0;
        if (red && oC >= 0) { const Col c = get<Col>(b + oC); *red = c.r > 0.5f && c.g < 0.5f * c.r; }
        return lim(get<float>(b + oP), 0, 1);
    };
    r.fuel = gauge("FuelGauge", nullptr); r.temp = gauge("CoolantTempGauge", &r.hot);
    r.engine = shown(member(hud, "EngineDamageImage")); r.radiator = shown(member(hud, "RadiatorDamageImage")); r.body = shown(member(hud, "BodyDamageImage"));
    r.tyres = shown(member(hud, "TireDamageImage")); r.brakes = shown(member(hud, "BrakePadDamageImage"));
    return r;
}
}  // namespace gpanel
