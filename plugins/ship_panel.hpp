// ship_panel.hpp (29 Dec 2026) -- the instrument panel at a boat's wheel, drawn with bottom_panel.hpp (shared with the aircraft).
// Only the drawing: ship_helm.hpp fills the View; ship_helm_test.cpp draws it offline.
#pragma once
#include "bottom_panel.hpp"

namespace shippanel {
struct View {
    double knots = 0, topKn = 30, rpm = 0, maxRpm = 0, lever = 0, rudder = 0, heading = 0 /* degrees, 0 north */, draughtM = -1, cargoT = 0, underM = -1 /* water under the keel */, deepM = -1 /* a submarine's own depth */;
    bool anchor = false, hasAnchor = false; gpanel::Readings r;
};
static void draw(int W, int H, const View& v) {
    using namespace gpanel;
    const double X = W / 2.0 + 111 * K, Y = H;   // the middle of the free strip: 663..1480 at 1080p
    char t[32], u[40];
    // speed and revs
    const double R = 72 * K, dy = Y - 108 * K;
    snprintf(t, sizeof t, "%.1f", v.knots); snprintf(u, sizeof u, "%.0f km/h", v.knots * 1.852);
    dial(X - 300 * K, dy, R, scale("KNOTS", v.topKn), v.knots, t); text(u, X - 300 * K, dy + R + 16 * K, 1.1, WHITE);
    const double top = v.maxRpm > 0 ? v.maxRpm : 3000; const double per = top > 4000 ? 1000 : 100;
    Dial d = scale(per > 500 ? "RPM x1000" : "RPM x100", top, per); if (v.maxRpm > 0) d.redLines = {v.maxRpm};
    snprintf(t, sizeof t, "%.0f", v.rpm); dial(X + 300 * K, dy, R, d, v.rpm, t);
    // heading, water under the keel, draught and cargo
    static const char* P[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    const int h = ((int)lround(v.heading) % 360 + 360) % 360; const double tw = 126 * K, ty = Y - 212 * K, th = 58 * K;
    snprintf(t, sizeof t, "%03d", h); tape(X - 203 * K, ty, tw, th, "HEADING", t, P[((h + 22) / 45) % 8], WHITE);
    const bool shallow = v.underM >= 0 && v.underM < 3;
    if (v.underM >= 0) snprintf(t, sizeof t, "%.*f m", v.underM < 20 ? 1 : 0, v.underM); else snprintf(t, sizeof t, "--");
    if (v.deepM >= 0) { snprintf(u, sizeof u, "%s under the keel", t); snprintf(t, sizeof t, "%.0f m", v.deepM); tape(X - 63 * K, ty, tw, th, "DEPTH", t, u, shallow ? RED : WHITE); }
    else tape(X - 63 * K, ty, tw, th, "UNDER KEEL", t, "", shallow ? RED : WHITE);
    snprintf(u, sizeof u, "cargo %.0f t", v.cargoT); snprintf(t, sizeof t, "%.1f m", v.draughtM);
    if (v.draughtM >= 0) tape(X + 77 * K, ty, tw, th, "DRAUGHT", t, u, WHITE); else tape(X + 77 * K, ty, tw, th, "CARGO", u + 6, "", WHITE);
    // the lever: a slot with zero in the middle, coloured from zero to the handle
    const double lx = X - 170 * K, l0 = Y - 134 * K, l1 = Y - 24 * K, lm = (l0 + l1) / 2, half = (l1 - l0) / 2 - 8 * K, ly = lm - lim(v.lever, -1, 1) * half;
    roundBox(lx - 14 * K, l0, lx + 14 * K, l1, 6 * K, BG);
    if (fabs(v.lever) > 0.005) box(lx - 5 * K, (std::min)(lm, ly), lx + 5 * K, (std::max)(lm, ly), v.lever > 0 ? GREEN : AMBER);
    for (int i = -4; i <= 4; i++) line(lx + 14 * K, lm - i * half / 4, lx + (i % 4 ? 19 : 25) * K, lm - i * half / 4, (i ? 1.2 : 2.5) * K, WHITE);
    roundBox(lx - 21 * K, ly - 6 * K, lx + 21 * K, ly + 6 * K, 4 * K, WHITE);
    text("AHEAD", lx + 30 * K, lm - half, 0.7, DIM, false); text("ASTERN", lx + 30 * K, lm + half, 0.7, DIM, false);
    snprintf(t, sizeof t, "%.0f%%", fabs(v.lever) * 100); text(t, lx + 30 * K, lm, 1.15, WHITE, false);
    // the rudder
    const double rx = X + 28 * K, rh = 82 * K, ry = Y - 100 * K, ra = lim(v.rudder, -1, 1) * 35;
    text("RUDDER", rx, ry - 26 * K, 0.75, DIM); roundBox(rx - rh - 10 * K, ry - 13 * K, rx + rh + 10 * K, ry + 13 * K, 6 * K, BG);
    for (int i = -3; i <= 3; i++) line(rx + i * rh / 3.5, ry - 13 * K, rx + i * rh / 3.5, ry - (i ? 6 : 1) * K, (i ? 1.2 : 2.5) * K, WHITE);
    if (fabs(ra) > 0.5) { const double a = rx, b = rx + ra / 35 * rh; box((std::min)(a, b), ry + 1 * K, (std::max)(a, b), ry + 8 * K, ra > 0 ? GREEN : RED); }
    line(rx + ra / 35 * rh, ry - 11 * K, rx + ra / 35 * rh, ry + 11 * K, 4 * K, WHITE);
    snprintf(t, sizeof t, "%.0f%s", fabs(ra), fabs(ra) < 0.5 ? "" : ra > 0 ? " STBD" : " PORT"); text(t, rx, ry + 26 * K, 0.95, WHITE);
    // fuel, lamps
    if (v.r.fuel >= 0) bar(X + 160 * K, Y - 118 * K, 24 * K, 74 * K, v.r.fuel, "FUEL", v.r.fuel < 0.1 ? RED : v.r.fuel < 0.25 ? AMBER : CYAN);
    const double wy = Y - 44 * K, wh = 20 * K, ww = 62 * K; double wx = X - 86 * K;
    if (v.hasAnchor) { lamp(wx, wy, ww, wh, "ANCHOR", v.anchor, AMBER); wx += ww + 4 * K; }
    lamp(wx, wy, ww, wh, "ENGINE", v.r.engine || v.r.hot, RED); lamp(wx + ww + 4 * K, wy, ww, wh, "HULL", v.r.body, RED);
    if (!v.hasAnchor) lamp(wx + 2 * (ww + 4 * K), wy, ww, wh, "COOLANT", v.r.radiator, RED);
}
}  // namespace shippanel
