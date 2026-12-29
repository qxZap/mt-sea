// f_look.hpp -- which of our F units is the player looking at? (29 Dec 2026, user: beside a compressor every F opened the compressor,
// though he looked at the weather radar.) Plain maths, no game: deck_ui.hpp fills in the boxes, dc_work/tests/f_look_test.cpp tries layouts.
// A unit is one or more turned boxes (its visible meshes). It is looked at when
//   its nearest point is within the unit's reach of the character,
//   the line of sight passes it within max(30 cm, 10 % of the distance), counted from the character on (what lies between the camera and his back does not count),
//   and nothing solid stands between his head and it.
// Several: the one nearest the crosshair; under the crosshair itself the smaller box (a box in front of a big crane), None: 0.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace flook {
struct P { double x, y, z; };
inline P operator+(P a, P b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline P operator-(P a, P b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline P operator*(P a, double k) { return {a.x * k, a.y * k, a.z * k}; }
inline double dot(P a, P b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline double len(P a) { return sqrt(dot(a, a)); }
struct Box { uintptr_t unit; double reach; P c, ax[3]; double h[3]; };   // centre, unit axes, half sizes (cm)
inline P nearest(const Box& b, P p) { P r = b.c; for (int i = 0; i < 3; i++) r = r + b.ax[i] * (std::max)(-b.h[i], (std::min)(b.h[i], dot(p - b.c, b.ax[i]))); return r; }

template <class Solid> uintptr_t pick(const std::vector<Box>& boxes, P eye, P dir, P head, Solid solid) {   // solid(from, to, unit): something other than the unit is in the way
    struct Fit { const Box* b; double off, vol; P at; };
    std::vector<Fit> fits;
    const double t0 = (std::max)(0.0, dot(head - eye, dir));
    for (const Box& b : boxes) {
        if (len(nearest(b, head) - head) > b.reach) continue;
        auto miss = [&](double t) { const P p = eye + dir * t; return len(nearest(b, p) - p); };
        double lo = t0, hi = t0 + b.reach + 2 * len(P{b.h[0], b.h[1], b.h[2]}) + 200;
        for (int i = 0; i < 70; i++) { const double a = lo + (hi - lo) / 3, z = hi - (hi - lo) / 3; if (miss(a) <= miss(z)) hi = z; else lo = a; }   // the distance to a box along a line has one valley
        double t = lo, m = miss(t);
        if (m < 0.01) {                                              // through the box: where the line enters it
            m = 0; double out = t0, in = t;
            if (miss(t0) < 0.01) { if (dot(b.c - (eye + dir * t0), dir) <= 0) continue; in = t0; }   // he stands inside its box: only when he looks into it
            else for (int i = 0; i < 40; i++) { const double q = (out + in) / 2; (miss(q) < 0.01 ? in : out) = q; }
            t = in;
        }
        if (t <= t0 + 1e-6 && m > 0) continue;                       // beside or behind him
        if (m > (std::max)(30.0, 0.1 * t)) continue;
        fits.push_back({&b, m / (std::max)(t, 1.0), b.h[0] * b.h[1] * b.h[2], nearest(b, eye + dir * t)});
    }
    std::sort(fits.begin(), fits.end(), [](const Fit& a, const Fit& b) { return a.off != b.off ? a.off < b.off : a.vol < b.vol; });
    for (const Fit& f : fits)
        for (const P& q : {f.at, nearest(*f.b, head), f.b->c}) {     // one clear line is enough: a unit stands on a deck and against walls
            const double d = len(q - head);
            if (d < 10 || !solid(head, head + (q - head) * ((d - 5) / d), f.b->unit)) return f.b->unit;
        }
    return 0;
}
}  // namespace flook
