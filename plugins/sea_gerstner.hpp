// UE 5.5's Gerstner sea, as the water mesh draws it (26 Nov 2026, the user: "recreate the game's waves so the plugin
// fits perfectly with them"). Pure math, no game access: plugins\sea_waves.hpp feeds it the ocean's live wave list,
// tools\sea_gerstner_check.cpp checks it offline.
//
// Sources (UE_5.5\Engine\Plugins\Experimental\Water):
//   Shaders/Private/GerstnerWaveFunctions.ush GetSingleGerstnerWaveNew -- what the water mesh's vertices do:
//     th = dot(TileOffset(xy0), Dir * k) - sqrt(980 k) * Time
//     WPO.xy = -(Steepness / k) * sin(th) * Dir,   WPO.z = Amplitude * cos(th)
//     with a 4 m blend at the 2097152 cm LWC render-tile borders, Time = WaterSubsystem::GetWaterTimeSeconds.
//   Source/Runtime/Private/GerstnerWaterWaves.cpp -- FGerstnerWave::Recompute (Q = Steepness / k) and the CPU queries.
// The drawn surface is the vertex grid pushed sideways as well as up, so the water at a fixed world point (x, y) is the
// height of the vertex that LANDED there: solve xy0 + WPO.xy(xy0) = (x, y), then sum WPO.z at xy0. UE's own CPU query
// (GetWaveHeightAtPosition) approximates that per wave and lerps; this solves the whole sum with Newton, so it follows the
// drawn mesh rather than the approximation. The Jeju ocean's steepness sums to 1.7, so where all six waves crest in step
// the drawn mesh folds over itself; there the solve keeps its best iterate (the fold is a few cm wide).
#pragma once
#include <cmath>
#include <utility>

namespace gerstner {

struct Wave { double dx, dy, k, w, a, q; };   // unit direction, 2pi/length, sqrt(980 k), amplitude cm, steepness/k cm
constexpr double kTile = 2097152.0;          // UE_LWC_RENDER_TILE_SIZE (LargeWorldRenderPosition.h)

inline Wave make(double lengthCm, double ampCm, double steep, double dirX, double dirY) {
    double l = std::sqrt(dirX * dirX + dirY * dirY);
    if (l <= 0) { dirX = 1; dirY = 0; l = 1; }
    double k = 6.283185307179586 / (lengthCm > 1e-4 ? lengthCm : 1e-4);
    return {dirX / l, dirY / l, k, std::sqrt(980.0 * k), ampCm, steep / k};
}

// world -> the LWC tile-local position the shader uses (FLargeWorldRenderPosition(...).GetOffset())
inline double tileLocal(double v) { return v - kTile * std::floor(v / kTile + 0.5); }

// sin/cos of one wave at a tile-local point, with UE's tile-border blend (BlendWaveBetweenLWCTiles)
inline void phase(const Wave& v, double px, double py, double t, double& s, double& c) {
    double th = v.k * (v.dx * px + v.dy * py) - v.w * t;
    s = std::sin(th); c = std::cos(th);
    double bx = kTile * 0.5 - std::fabs(px), by = kTile * 0.5 - std::fabs(py);
    if (bx < 400 || by < 400) {
        double al = (bx < 0 ? 0 : bx > 400 ? 1 : bx / 400) * (by < 0 ? 0 : by > 400 ? 1 : by / 400);
        double tb = v.k * (v.dx * bx + v.dy * by) - v.w * t, sb = std::sin(tb), cb = std::cos(tb);
        s = sb + (s - sb) * al;
        c = cb + (c - cb) * al;
    }
}

// where the vertex at rest point (px, py) is drawn, and the Jacobian of that map (for the solve)
template <class List>
inline void forward(const List& ws, double px, double py, double t, double& X, double& Y, double& Z, double J[4]) {
    X = px; Y = py; Z = 0;
    J[0] = 1; J[1] = 0; J[2] = 0; J[3] = 1;
    for (const Wave& v : ws) {
        double s, c;
        phase(v, px, py, t, s, c);
        X -= v.q * s * v.dx;
        Y -= v.q * s * v.dy;
        Z += v.a * c;
        double g = v.q * v.k * c;                 // = steepness * cos
        J[0] -= g * v.dx * v.dx; J[1] -= g * v.dx * v.dy;
        J[2] -= g * v.dy * v.dx; J[3] -= g * v.dy * v.dy;
    }
}

// The drawn wave height (cm over the flat sea) at world (x, y): the solve. iters 4 = 5 passes of the list.
template <class List>
inline double height(const List& ws, double x, double y, double t, int iters = 4) {
    double ox = x - tileLocal(x), oy = y - tileLocal(y);    // the tile origin; everything below is tile-local
    double tx = x - ox, ty = y - oy, px = tx, py = ty, X, Y, Z = 0, J[4], best = 1e300, bestZ = 0;
    for (int i = 0;; i++) {
        forward(ws, px, py, t, X, Y, Z, J);
        double ex = X - tx, ey = Y - ty, e = ex * ex + ey * ey;
        if (e < best) { best = e; bestZ = Z; }
        if (i == iters || e < 0.01) break;          // 1 mm
        double det = J[0] * J[3] - J[1] * J[2];
        double sx, sy;
        if (std::fabs(det) > 0.05) { sx = (J[3] * ex - J[1] * ey) / det; sy = (-J[2] * ex + J[0] * ey) / det; }
        else { sx = ex; sy = ey; }                 // near a fold: a plain fixed-point step
        double m = std::sqrt(sx * sx + sy * sy), cap = 150;
        if (m > cap) { sx *= cap / m; sy *= cap / m; }
        px -= sx; py -= sy;
    }
    return bestZ;
}

// UE's own CPU query, GetWaveHeightAtPosition (the per-wave two-sample lerp) -- for the self-check's comparison only
template <class List>
inline double ueCpuHeight(const List& ws, double x, double y, double t) {
    double px = tileLocal(x), py = tileLocal(y), h = 0;
    const double TwoPi = 6.283185307179586, Pi = 3.141592653589793;
    for (const Wave& v : ws) {
        double s1, c1; phase(v, px, py, t, s1, c1);
        double o1 = -v.q * s1, z1 = c1 * v.a;
        if (v.q == 0) { h += z1; continue; }
        double p1 = v.k * (v.dx * px + v.dy * py) - v.w * t;
        double m = p1 >= 0 ? std::fmod(p1, TwoPi) : TwoPi - std::fabs(std::fmod(p1, TwoPi));
        double g = m < Pi ? v.q : -v.q;
        double s2, c2; phase(v, px + v.dx * g, py + v.dy * g, t, s2, c2);
        double o2 = -v.q * s2 + g, z2 = c2 * v.a;
        if (!(m < Pi)) { std::swap(o1, o2); std::swap(z1, z2); }
        double den = o2 - o1, a = (0 - o1) / (den > 0 ? den : 1);
        h += z1 + (z2 - z1) * a;
    }
    return h;
}

}  // namespace gerstner
