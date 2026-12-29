// The container ship's stairs as on the tug (26 Dec 2026, the user's "gucci" on BT_stairs31): the motion alone, no game calls,
// so stairs3_test.cpp runs exactly this. Numbers: dc_work/boats_1226/large/stairs3/pose.json (s3_make.py).
// One vehicle door: 0 = stowed (the top section is the gate, the long part hangs down the hull), opening = lowering. The
// game's own fold-out unfolds the long part; a stair extension (e1) and a rung ladder (e2) under it are plain meshes that
// every machine slides by the same rule from the door's replicated state, so nothing new is replicated:
//   closed -> both out (the ladder to the water); moving with the long part not in line yet -> both in; in line -> e1 out.
// The authority works the door: ONE press runs the whole way (a release does not stop it), the other button turns it round.
#pragma once
#include <cmath>
namespace stairs3 {
constexpr double kStow = 75.64, kFold0 = -9.86, kFold1 = 85.64, kMax = 135.64, kE1 = 320, kE2 = 246, kSlide = 110;   // deg, cm, cm/s
constexpr double kAt[3] = {-3300, 1644.5, 707.3}, kPivot[3] = {0, 91.918, 213.886}, kDir[3] = {0, -0.248379, -0.968663};
constexpr double kFootX = 60, kTop[2] = {-3.437, -7.378}, kFoot[2] = {-89.002, -341.599};      // the underside at its hinge end and at its foot, long part's frame
enum { Closed, Opening, Opened, Closing, Stopped };
inline double smooth(double t) { t = t < 0 ? 0 : t > 1 ? 1 : t; return t * t * (3 - 2 * t); }
inline double foldAt(double a) { return 180 * smooth((a - kFold0) / (kFold1 - kFold0)); }
struct Run { int goal = 0, cmd = 0; bool rest = false, lifting = false, init = false; double e1 = 0, e2 = 0, blocked = 0; };
inline bool inLine(double a) { return a >= kFold1 - 1; }
// every machine: slide the two parts. touches(dz): the underside, its foot dz cm higher, runs into something above the sea
template <class F> void slide(Run& r, int st, double a, double dt, F&& touches) {
    const double t1 = st == Closed || inLine(a) ? kE1 : 0, t2 = st == Closed ? kE2 : 0;
    if (!r.init) { r.init = true; r.e1 = t1; r.e2 = t2; return; }
    auto go = [&](double& e, double t) { const double s = kSlide * dt; e = e < t ? (e + s < t ? e + s : t) : (e - s > t ? e - s : t); };
    if (st != Closed && r.e1 < t1 && touches(-4)) r.blocked += dt; else { go(r.e1, t1); r.blocked = 0; }
    go(r.e2, t2);
}
// the authority: what the door should do now (+1 lower, -1 raise, 0 stand)
template <class F> int drive(Run& r, int st, double a, F&& touches) {
    if (st == Opening && r.cmd != 1) { r.goal = 1; r.rest = r.lifting = false; }          // somebody pressed
    if (st == Closing && r.cmd != -1) { r.goal = -1; r.rest = r.lifting = false; }
    if (r.goal == 1 && st == Opened) { r.goal = 0; r.rest = true; }
    if (r.goal == -1 && st == Closed) r.goal = 0;
    const bool in = r.e1 < 2 && r.e2 < 2;
    if (r.goal == 1) {
        if (a < kFold1 - 0.3) return in || (inLine(a) && r.e2 < 2) ? 1 : 0;
        if (r.e1 >= kE1 - 1) { if (!touches(-6)) return 1; }
        else if (r.blocked < 0.5) return 0;
        r.goal = 0; r.rest = true; return 0;
    }
    if (r.goal == -1) return a >= kFold1 - 1.2 || in ? -1 : 0;
    if (inLine(a)) {                                                                      // down: follow what it stands on
        if (r.lifting) { if (touches(5)) return -1; r.lifting = false; r.rest = true; return 0; }
        if (touches(20)) { r.lifting = true; return -1; }
        if (r.rest && st != Opened && !touches(-40)) { r.goal = 1; r.rest = false; return 1; }
        return 0;
    }
    if (r.lifting || (st == Stopped && a > 0.3)) { r.lifting = false; r.goal = -1; }      // lifted out of line, or loaded half way: stow
    return 0;
}
}
