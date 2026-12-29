// The sea at a place for other plugins (include/bt_sea.h): the weather radar's water layer (29 Dec 2026). Reads sea_waves.hpp's own maps.
#pragma once
#include "../include/bt_sea.h"
#include "../include/bt_weather.h"
#include "sea_waves.hpp"

namespace seaexport {
// the variance (cm^2) and the Stokes drift (cm/s) of the sea at a place, the same terms sea::swellHeight and sea::current sum.
// Storms: boats.cpp's stormSea() gives the two storms nearest to the player a wave zone; whoever sails into another one gets it there,
// so here every storm counts, by the same rule (room = open water round its middle, cm; waves = [WaveZones] StormWaves, m).
struct Storm { double x, y, room, half, to; };
inline void at(double x, double y, const Storm* st, int n, double& var, double& dx, double& dy) {
    var = dx = dy = 0;
    auto add = [&](double ux, double uy, double k, double w, double A) { var += A * A / 2; const double s = A * A * w * k; dx += s * ux; dy += s * uy; };
    double h, m; sea::levelAt(x, y, h, m);
    if (h > 0) for (int g = 0; g < 2; g++) {
        const double q = h * (g ? 1 - m : m); if (q <= 0) continue;
        auto one = [&](const sea::spectrum::C& c) { const double k = std::hypot(c.kx, c.ky); add(c.kx / k, c.ky / k, k, c.n * 6.283185307179586 / sea::spectrum::P, q * c.a); };
        if (g) for (const auto& c : sea::spectrum::shorts) one(c); else for (const auto& c : sea::spectrum::longs) one(c);
    }
    double s, A, sig; sea::shoreAt(x, y, s, A, sig);
    for (const auto& c : sea::spectrum::shore) var += A * A * c.w * c.w / 2;
    for (const auto& w : sea::list) var += w.a * w.a / 2;
    for (const auto& z : sea::zones) {   // the map's own wave zones; the ones stormSea() filled in are counted below
        const double g = std::fabs(z.wv[0].k - 6.283185307179586 / 9500) < 1e-9 ? 0 : sea::zoneGain(z, x, y);
        if (g > 0) for (const auto& v : z.wv) add(v.dx, v.dy, v.k, v.w, g * v.a);
    }
    for (int i = 0; i < n; i++) {
        const sea::Zone z{st[i].x, st[i].y, 0.45 * st[i].room, 0.55 * st[i].room + 1, {}}; const double g = sea::zoneGain(z, x, y); if (g <= 0) continue;
        const double len[2] = {9500, 5900}, part[2] = {0.65, 0.35}, d[2] = {st[i].to, st[i].to + 0.6};
        for (int q = 0; q < 2; q++) { const double k = 6.283185307179586 / len[q]; add(sin(d[q]), -cos(d[q]), k, sqrt(980 * k), g * part[q] * st[i].half); }
    }
}
inline double roomAt(double x, double y, double top) {   // stormSea()'s: how far round a place the water is open, cm
    double r = 0;
    for (bool open = true; open && r < top;) {
        for (int a = 0; a < 48 && open; a++) { double h, m; sea::levelAt(x + r * cos(a * 0.1309), y + r * sin(a * 0.1309), h, m); open = h > 5; }
        if (open) r += 10000;
    }
    return r;
}
inline Storm stormAt(const BtStorm& b, double waves) {
    const double room = roomAt(b.x, b.y, 90 * b.radius), k = (room - 30000) / 60000;
    return Storm{b.x, b.y, room, waves * 50 * b.strength * (k < 0 ? 0 : k > 1 ? 1 : k), b.toward};
}
}  // namespace seaexport

#ifndef SEA_EXPORT_TEST
extern "C" __declspec(dllexport) int BT_SeaAt(double x, double y, BtSea* out) {   // game thread
    if (!out || out->size < sizeof(BtSea) || !sea::levels.n || !(fabs(x) + fabs(y) < 1e9)) return 0;
    static seaexport::Storm st[16]; static int n = 0; static ULONGLONG at = 0; static BtStormsFn fn = nullptr; static double waves = -1;
    if (const ULONGLONG t = GetTickCount64(); !at || t - at > 1000) {
        at = t; if (waves < 0) waves = mt::iniNum(L"boats.ini", L"WaveZones", L"StormWaves", 4);
        if (!fn) if (HMODULE m = GetModuleHandleW(L"mt_plugin_StormWeather.dll")) fn = (BtStormsFn)GetProcAddress(m, "BT_Storms");
        BtStorm b[16]; n = fn ? fn(b, 16) : 0; for (int i = 0; i < n; i++) st[i] = seaexport::stormAt(b[i], waves);
    }
    double var, s, A, sig; seaexport::at(x, y, st, n, var, out->driftX, out->driftY);
    sea::shoreAt(x, y, s, A, sig); out->land = sea::shore.n && s < 1;
    out->height = 4 * sqrt(var) / 100; return 1;
}
#endif
