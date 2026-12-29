// ship_helm_math.hpp (29 Dec 2026) -- the boats' throttle lever without an engine: how it moves, the course it holds, when it
// lets go, its message between the players, and the "read a deck position as a map position" rule. Tested by ship_helm_test.cpp.
#pragma once
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>
#include "bt_net.hpp"

namespace helmm {
static const double RATE = 0.6;            // lever travel a second: zero to full in 1.7 s
struct Lever { double pos = 0; int was = 0; bool latch = false; };   // pos -1 full astern .. +1 full ahead
// way: +1 / -1 while its key is held, 0 none. It stays where it is let go; at zero it stops until the key is pressed again.
inline void move(Lever& l, int way, double dt) {
    if (way != l.was) { l.was = way; l.latch = false; }
    if (!way || l.latch) return;
    const double to = l.pos + way * RATE * dt;
    if (l.pos != 0 && to * l.pos <= 0) { l.pos = 0; l.latch = true; return; }
    l.pos = to > 1 ? 1 : to < -1 ? -1 : to;
}
// W / S as a foot pedal: full ahead / astern while held; against the lever it also puts the lever back to zero
inline double pedal(Lever& l, int foot) { if (foot && l.pos * foot < 0) l.pos = 0; return foot ? foot : l.pos; }

inline double wrap(double a) { while (a > 3.14159265358979) a -= 6.28318530717959; while (a < -3.14159265358979) a += 6.28318530717959; return a; }
// the rudder (+ = to starboard going ahead) that keeps a course: full at 20 degrees off, less by how fast it already turns
inline double hold(double course, double yaw, double rate, int way) {
    const double r = wrap(course - yaw) / 0.35 - 3.0 * rate;
    return (r > 1 ? 1 : r < -1 ? -1 : r) * (way < 0 ? -1 : 1);
}

// nobody at the wheel: why the lever goes back to zero (null = carry on)
struct Watch { double nearM = 0, halfLenM = 0, stuckS = 0, offS = 0, awayS = 0; bool anchored = false, noFuel = false, sunk = false, dealer = false; };
inline double reachM(double halfLenM) { return halfLenM + 60; }
inline const char* stop(const Watch& w) {
    return w.dealer ? "a dealer's boat" : w.sunk ? "sunk" : w.noFuel ? "no fuel" : w.anchored ? "at anchor" : w.awayS > 3 ? "nobody near it"
         : w.stuckS > 20 ? "it does not move (aground or against something)" : w.offS > 30 ? "its engine stays off" : nullptr;
}

// H <vehicle id> <class> <x> <y> <z> <lever> <rudder>    up: the one at the wheel; down: the host to everybody. In percent, places in cm
struct Msg { int64_t vid = -1, x = 0, y = 0, z = 0, lever = 0, rudder = 0; std::string cls; };
inline std::string enc(const Msg& m) {
    return "H " + std::to_string(m.vid) + " " + m.cls + " " + std::to_string(m.x) + " " + std::to_string(m.y) + " " + std::to_string(m.z) + " " + std::to_string(m.lever) + " " + std::to_string(m.rudder);
}
inline bool dec(const std::vector<std::string>& w, Msg* o) {
    const int64_t F = 100000000; Msg m;
    if (w.size() != 8 || w[0] != "H" || w[2].size() > 80 || !btnet::num(w[1], -1, INT64_C(999999999999), &m.vid) || !btnet::num(w[3], -F, F, &m.x) || !btnet::num(w[4], -F, F, &m.y)
        || !btnet::num(w[5], -F, F, &m.z) || !btnet::num(w[6], -100, 100, &m.lever) || !btnet::num(w[7], -100, 100, &m.rudder)) return false;
    m.cls = w[2]; *o = m; return true;
}

// A character stands on a boat; his place is kept in the boat's frame. When the boat is gone, a move still under way is read as a
// place on the map: he appears a few metres from the map's origin. now / good: where he is and last stood; rel: his place on the deck.
inline bool misread(const double* now, const double* good, const double* rel) {
    const double a = hypot(now[0] - rel[0], now[1] - rel[1]), b = hypot(now[0] - good[0], now[1] - good[1]);
    return a < 5000 && b > 10000;   // he may have fallen: only across
}
}  // namespace helmm
