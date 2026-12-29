// anchor_math.hpp (26 Dec 2026): the anchor's motion, hold and size as pure maths (needs only Vec, + * dot), so
// dc_work/anchor/anchor_test.cpp compiles this very file against a simulated hull.
#pragma once
enum Phase { UP, DROPPING, HOLDING, HAULING, HANGING };
struct Motion {
    Phase ph = UP;
    bool onBed = false, hasBed = false, dragging = false;
    Vec ap{}, P{}, sway{};              // the anchor's ring now / its point on the bottom / how far it hangs aside of the hawse
    double rope = 0, want = 0, bedZ = 0;
    double L = 0;                       // hawse to ring while it hangs
    double lay = 0;                     // 0 hanging upright .. 1 lying on the bed
    double set = 0;                     // 0 just landed .. 1 dug in
    bool firm = true;                   // big enough for its boat: it holds whatever pulls; false = far too small, it drags at its grip
};
struct Hold {   // [Anchor] settings, the hold in g of the boat's own weight
    double softPeriod = 18, softDamp = 0.3, chainPeriod = 80, holdG = 0.05, haulG = 0.02, maxG = 0.5,
           dropV = 300, raiseV = 120, liftV = 200, maxRope = 25000;
};
struct Gear1 { double kg, chain, scale, len, dig, setCm; };   // one fitted anchor: kg, chain kg/m, x its mesh, cm ring to crown

// The size (user, 26 Dec: "too small for the ship"): the class rules' equipment number without its displacement term, from the
// hull box alone so every machine agrees: EN = 0.3 L B + 0.015 L^2 (m), anchor kg = 4 EN -- a 41 m trawler ~480 kg, a 145 m
// ship ~7 t, an 8 m boat ~30 kg. S / M / L are 0.85 / 1 / 1.25 of that length, never under the size's least weight (MassS/M/L), so
// a ship's anchor still sinks a tender. Ring to crown = 100 cm x cbrt(kg / 220).
static Gear1 fitAnchor(int si, double Lm, double Bm, const double* kg0, const double* chain0, const double* len0, const double* dig0, const double* set0) {
    static const double f[3] = {0.85, 1, 1.25}, least[3] = {1, 0.7, 0.7};
    const double kg = (std::max)(kg0[si], 4 * (0.3 * Lm * Bm + 0.015 * Lm * Lm) * f[si] * f[si] * f[si]);
    const double k = (std::max)(least[si], 100 * cbrt(kg / 220) / len0[si]);
    return {kg, chain0[si] * k * k, k, len0[si] * k, dig0[si] * k, set0[si] * 100};
}
// what it holds, in g: the anchor (25 % just landed .. 100 % dug in) and the chain lying on the bed (friction 0.7)
static double gripOf(const Motion& a, const Hold& H, double holdKg, double sizeF, double chain, double depth, double m) {
    if (m <= 0) return 0;
    const double g = (std::max)(holdKg / m, H.holdG * sizeF) * (0.25 + 0.75 * a.set) + 0.7 * chain * (std::max)(0.0, a.rope - depth) / 100 / m;
    return (std::min)(a.ph == HAULING ? (std::min)(g, H.haulG) : g, H.maxG);
}
// an anchor holds sideways: the pull along a sloping chain may be that much larger
static double alongChain(const Vec& d) { const double l = sqrt(dot(d, d)); return l > 1 ? 1 / (std::max)(0.3, sqrt(d.x * d.x + d.y * d.y) / l) : 1; }
// the chain's pull on the boat, cm/s2 toward the anchor: its own weight draws the boat back over the anchor from the first
// metre (without it a boat drifts the whole slack, 40 m on 53 m of chain, before anything holds: the "slow creep"); taut, a
// soft spring; never more than the anchor holds
static Vec chainAccel(const Motion& a, const Hold& H, const Vec& hw, const Vec& vel, double gripG, double* taut = nullptr) {
    const Vec d = a.P + hw * -1; const double l = sqrt(dot(d, d)), top = gripG * 980;
    Vec out{0, 0, 0}; double T = 0;
    if (l > a.rope && l > 1) {
        const Vec u = d * (1 / l); const double w = 6.283185307179586 / H.softPeriod;
        T = std::clamp(w * w * (l - a.rope) - 2 * H.softDamp * w * dot(vel, u), 0.0, top * alongChain(d));
        out = u * T;
    }
    if (taut) *taut = T;
    const double x = sqrt(d.x * d.x + d.y * d.y);
    if (a.ph == HOLDING && x > 1) {
        const Vec u{d.x / x, d.y / x, 0}; const double w = 6.283185307179586 / H.chainPeriod;
        out = out + u * std::clamp(w * w * x - w * dot(vel, u), 0.0, (std::max)(0.0, (std::min)(0.6 * top, top - T / alongChain(d))));
    }
    return out;
}
// 27 Dec 2026 (user: "it drops and I feel a push, but I can still drive the ship away"): a firm anchor stops the boat. HoldG 0.05 lost
// to any engine (0.07-0.3 g). Now, HOLDING and firm:
//   circle   the hawse stays within sqrt(chain^2 - depth^2) of the anchor. Over the outer 60 % of it the chain comes up softly:
//            a spring, plus the even braking that stops the outward way at the rim (v^2 / 2 x what is left)
//   engine   its push fades with the way it makes (none past PushV) and toward the rim, unless it pushes back toward the anchor,
//            so full throttle of any engine balances the spring inside the circle
struct Ring { double R, zone, x, s; Vec out; };   // radius, soft zone, hawse's distance, how far into the zone, unit vector away
static Ring ringOf(const Motion& a, const Vec& hw) {
    const double D = (std::max)(0.0, hw.z - a.P.z), R = sqrt((std::max)(0.0, a.want * a.want - D * D)), dx = hw.x - a.P.x, dy = hw.y - a.P.y, x = sqrt(dx * dx + dy * dy);
    const double zone = (std::max)(1.0, 0.6 * R);
    return {R, zone, x, (std::max)(0.0, x - (R - zone)), x > 1 ? Vec{dx / x, dy / x, 0} : Vec{0, 0, 0}};
}
static bool firmHold(const Motion& a) { return a.firm && a.onBed && a.ph == HOLDING; }
static Vec firmAccel(const Motion& a, const Hold& H, const Vec& hw, const Vec& vel) {
    const Ring r = ringOf(a, hw);
    const double w = 6.283185307179586 / H.softPeriod, v = dot(vel, r.out), wc = 6.283185307179586 / H.chainPeriod;
    const Vec back = r.out * -std::clamp(wc * wc * r.x + wc * v, 0.0, 0.6 * H.holdG * 980);   // the chain's own weight, from the first metre
    if (r.s <= 0) return back;
    const double in = (std::min)(1.0, r.s / (0.25 * r.zone));
    double T = w * w * r.s + in * 1.4 * w * v;
    if (v > 0) T += in * v * v / (2 * (std::max)(50.0, r.R - r.x));
    if (r.x > r.R) T += 8 * w * w * (r.x - r.R);
    const Vec rim = r.out * -std::clamp(T, 0.0, H.maxG * 980);
    return dot(rim, rim) > dot(back, back) ? rim : back;
}
static const double kPushV = 150;   // cm/s
static double pushShare(const Motion& a, const Vec& hw, const Vec& vel, const Vec& dir) {   // dir: unit, the way the engine pushes
    if (!firmHold(a)) return 1;
    const Ring r = ringOf(a, hw);
    return std::clamp(1 - dot(vel, dir) / kPushV, 0.0, 1.0) * (1 - (std::min)(1.0, r.s / r.zone) * std::clamp(1 + dot(dir, r.out), 0.0, 1.0));
}
// one step on every machine; returns what happened, for the log
enum Event { E_NONE, E_LANDED, E_NOBED, E_BROKE, E_UP };
static Event motionStep(Motion& a, const Hold& H, const Gear1& g, const Vec& hw, double gripG, double h) {
    auto to = [&](double& x, double want, double v) { x += std::clamp(want - x, -v * h, v * h); };
    const double pr = 78 * 3.14159265358979 / 180;
    auto lie = [&] { return g.len * (cos(pr * a.lay) - cos(pr)) / (1 - cos(pr)); };   // the ring's height over its resting place as it falls over
    auto hang = [&] {   // under the hawse, a break-out's sideways offset swinging away
        const double s = sqrt(dot(a.sway, a.sway)), s1 = (std::min)(s - (std::min)(s / 2.5, 300.0) * h, 0.6 * a.L);
        if (s > 0) a.sway = a.sway * (s1 / s);
        a.ap = hw + a.sway + Vec{0, 0, -sqrt((std::max)(0.0, a.L * a.L - dot(a.sway, a.sway)))};
        to(a.lay, 0, 1);
    };
    a.dragging = false;
    switch (a.ph) {
    case UP: return E_NONE;
    case DROPPING:
        a.L += H.dropV * h; hang(); a.rope = a.L;
        if (a.hasBed && a.ap.z <= a.bedZ + g.len) {   // the crown touches: it falls over, the rest of the chain runs out
            a.P = {a.ap.x, a.ap.y, a.bedZ}; a.onBed = true; a.ph = HOLDING; a.set = 0; a.ap.z = a.bedZ + lie(); return E_LANDED;
        }
        if (a.L >= H.maxRope) { a.L = a.rope = H.maxRope; a.ph = HANGING; return E_NOBED; }
        return E_NONE;
    case HANGING: hang(); return E_NONE;
    case HOLDING: case HAULING: {
        if (!a.onBed) {   // coming up
            a.L -= H.liftV * h * (a.L > a.rope ? 2 : 1);   // first the stretch it broke out with
            if (a.L <= 5) { a.ph = UP; a.L = a.rope = 0; a.lay = 0; a.sway = {0, 0, 0}; return E_UP; }
            hang(); a.rope = (std::min)(a.rope, a.L);
            return E_NONE;
        }
        const double D = (std::max)(0.0, hw.z - a.P.z);
        if (firmHold(a)) {   // the chain runs out with the boat; until it has dug in (10 s) the anchor slides rather than snatch
            const double x = ringOf(a, hw).x;
            a.rope = (std::min)(a.want, (std::max)(a.rope + H.dropV * h, sqrt(x * x + D * D)));
        } else if (a.ph == HOLDING) { if (a.rope < a.want) a.rope = (std::min)(a.want, a.rope + H.dropV * h); }
        else a.rope = (std::max)((std::min)(a.rope, D), a.rope - H.raiseV * h);   // the windlass always wins chain
        // the anchor gives way only by what the chain stretches past its hold: a steady boat never moves it
        const Vec d = hw + a.P * -1;
        const double w = 6.283185307179586 / H.softPeriod, R = a.rope + gripG * 980 * alongChain(d) / (w * w);
        const double x = sqrt(d.x * d.x + d.y * d.y), xMax = firmHold(a) ? (a.set < 1 ? ringOf(a, hw).R : 1e18) : R > D ? sqrt(R * R - D * D) : 0;
        if (x > xMax && x > 1) {
            const double go = x - xMax;
            a.P.x += d.x / x * go; a.P.y += d.y / x * go;
            a.dragging = go > 5 * h;
            if (a.ph == HOLDING) a.set = (std::min)(1.0, a.set + go / g.setCm);
        }
        if (a.ph == HOLDING) a.set = (std::min)(1.0, a.set + h / (a.firm ? 10 : 60));   // it also works itself in
        to(a.lay, 1, (std::min)(1.0, 200 / g.len));   // a big one topples slower
        a.ap = a.P + Vec{0, 0, lie() - g.dig * a.set};
        if (a.ph == HAULING && a.rope <= D + 1) {   // up and down: it breaks out and hangs from where it is
            const Vec o = a.ap + hw * -1;
            a.onBed = false; a.set = 0; a.L = sqrt(dot(o, o)); a.sway = {o.x, o.y, 0};
            return E_BROKE;
        }
        return E_NONE;
    }
    }
    return E_NONE;
}
