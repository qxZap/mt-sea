// roll_home.hpp (27 Dec 2026): how a roll net's catch comes home. The user: after a catch the bag "swings wildly, never settles,
// goes against the retract", and it should come IN over the deck. The bag hung on the crane's pendulum, which on a roll net
// (no arm, no hook block) had a length of 1 cm. A roll net has no pendulum now: the winch draws the bag in on a line aft of the
// boat, lifts it over the roller and sets it on the deck, every step on a clock, nothing waits for the water or a swing.
// Pure maths (needs Vec, + * dot, Frame, toWorld, smoother): dc_work/fishing/retract_sim.cpp compiles this very file.
#pragma once
struct RollGeo { Vec out; double drumTop, flange, axle, upOut, lowOut; Vec gauge; };   // drum frame, cm: x the axle, y outboard, z up; out = the roller's top
static const RollGeo kRollBig{{0, 80, 100}, 104, 52, 75, 130, 300, {74, -10, 140}},   // fish_models.py ROLL_*
                     kRollSmall{{0, 56, 72}, 96, 44, 52, 215, 450, {80, -6, 105}};    // _export_roll_s.py RS_*: upOut clears the fishing boat's outboards
static const double kInS = 3.0;
// the lift point while the net is closed and off the drum: k 1 = in the water aft (zLow), 0 = up, clear of the boat
static Vec rollHaul(const RollGeo& G, const Frame& F, double k, double zLow) {
    const Vec up = toWorld(F, {0, G.out.y + G.upOut, G.out.z}); Vec low = toWorld(F, {0, G.out.y + G.lowOut, 0}); low.z = zLow;
    const double s = smoother(k); return up * (1 - s) + low * s;
}
// over the roller and the drum and down (drum frame): a clamped quadratic B-spline. len = what hangs below the point, r its
// radius, end = the point at home
static Vec rollPath(const RollGeo& G, const Vec& end, double len, double r, double t) {
    const double top = G.drumTop + len + 25, yo = G.out.y + 20 + r + 45;
    const Vec C[6] = {{0, G.out.y + G.upOut, G.out.z}, {0, (std::max)(yo + 40, G.out.y + G.upOut), top + 20}, {0, yo - 20, top + 45}, {0, 0, top + 45}, {end.x, end.y, top + 20}, end};
    const double u = std::clamp(smoother(t), 0.0, 1.0) * 4; const int i = (std::min)(3, (int)u); const double f = u - i;
    const Vec a = i == 0 ? C[0] : (C[i] + C[i + 1]) * 0.5, b = C[i + 1], c = i == 3 ? C[5] : (C[i + 1] + C[i + 2]) * 0.5;
    return a * ((1 - f) * (1 - f)) + b * (2 * f * (1 - f)) + c * (f * f);
}
// closed net, one tick, after `low` was eased toward its lever. down: the lever wants it in the water; dry: the bag is out of it.
// `low` waits at 0.02 while the catch swings plumb (hang) and, on a roll net, while the bag rides over the roller (in: 0 out ..
// 1 home). Both run on time alone once the bag is up: a wave over it cannot hold the net out for ever (it could: hang ran back)
static void reelGate(bool roll, bool down, bool dry, bool full, double h, double hangS, double& low, double& hang, double& in) {
    const bool up = low <= 0.02;
    if (down) {
        if (roll && in > 0) { in = (std::max)(0.0, in - h / kInS); low = (std::min)(low, 0.02); }
        hang = full && dry ? (std::min)(1.0, hang + h / hangS) : (std::max)(0.0, hang - h / hangS);
        return;
    }
    if (full) hang = dry || up ? (std::min)(1.0, hang + h / hangS) : (std::max)(0.0, hang - h / hangS);
    else hang = 0;
    if (!up) return;
    if (roll && (!full || hang >= 1)) in = (std::min)(1.0, in + h / kInS);
    low = (full && hang < 1) || (roll && in < 1) ? 0.02 : 0;
}
