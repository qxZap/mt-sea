// boat_sync.hpp (28 Dec 2026) -- what the boats' gear and the swallowing creature look like on the other players' PCs.
// First two-player test (dc_work/tests/tommy_1228/COMPARE.md): a value a plugin writes into a replicated field never reaches a
// guest, and a replicated actor made by the plugin never appears there. So the host sends both as bt_net messages:
//   S  one boat: its levers by socket name, per crane the catch / net depth / shark     host -> guests, on change + every 3 s while in use
//   W  every swallowing creature: id, kind, head place, turn, mouth                      host -> guests, 8 a second
//   E  you are swallowed: creature, kind, where the gut lies                             host -> that guest
//   T  a test key, O  out of the gut (and where, with a submarine)                       guest -> host
// A guest's lever press still goes through the game's own ServerSetDoorControl, so the game's permission and distance rules hold.
// This file has no engine code (boat_sync_test.cpp).
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>
#include "bt_net.hpp"

namespace bsync {
// ---- one lever ----
// The game drives our two-state doors in its manual mode: Net_DoorProgress never moves, but every accepted press adds 1 to
// Net_DoorMotionSeq (a byte) and leaves Net_DoorState 1 / 2 (opening, open) or 3 / 0 (closing, closed).
struct Lever { bool seen = false, on = false; uint8_t seq = 0; uint32_t presses = 0; };
inline bool poll(Lever& l, uint8_t seq, int state) {   // the authority, every tick: true = pressed since
    const bool open = state == 1 || state == 2;
    if (!l.seen) { l.seen = true; l.seq = seq; l.on = open; return open; }
    const uint8_t n = (uint8_t)(seq - l.seq);
    if (!n) return false;
    l.seq = seq; l.presses += n; l.on = open; return true;
}

// ---- S: one boat ----
struct CraneS { int64_t slot = 0, fill = 0, tow = 0, shark = 0; };   // fill in 1/200, tow in m
struct BoatS { int64_t vid = -1, x = 0, y = 0, z = 0; std::string cls; std::vector<std::pair<std::string, bool>> lev; std::vector<CraneS> cranes; };
inline bool leverName(const std::string& s) {
    if (s == "BTANC_A" || s == "BTAIR_A") return true;
    const size_t u = s.find('_');
    return s.size() <= 9 && s.compare(0, 5, "BTNET") == 0 && u != std::string::npos && u > 5 && u + 2 == s.size() && std::string("ALEDPQ").find(s[u + 1]) != std::string::npos;
}
inline std::string enc(const BoatS& b) {
    std::string s = "S " + std::to_string(b.vid) + " " + b.cls + " " + std::to_string(b.x) + " " + std::to_string(b.y) + " " + std::to_string(b.z);
    for (auto& l : b.lev) s += " " + l.first + "=" + (l.second ? "1" : "0");
    for (auto& c : b.cranes) s += " C=" + std::to_string(c.slot) + "," + std::to_string(c.fill) + "," + std::to_string(c.tow) + "," + std::to_string(c.shark);
    return s;
}
static const int64_t kFar = 100000000;   // cm: no place on the map is farther out
inline bool dec(const std::vector<std::string>& w, BoatS* o) {
    BoatS b;
    if (w.size() < 6 || w[0] != "S" || !btnet::num(w[1], -1, INT64_C(999999999999), &b.vid) || w[2].size() > 80) return false;
    if (!btnet::num(w[3], -kFar, kFar, &b.x) || !btnet::num(w[4], -kFar, kFar, &b.y) || !btnet::num(w[5], -kFar, kFar, &b.z)) return false;
    b.cls = w[2];
    for (size_t i = 6; i < w.size(); i++) {
        const size_t e = w[i].find('=');
        if (e == std::string::npos) return false;
        const std::string k = w[i].substr(0, e), v = w[i].substr(e + 1);
        if (k == "C") {
            CraneS c; std::string t = v; for (char& ch : t) if (ch == ',') ch = ' ';
            const auto n = btnet::words(t);
            if (n.size() != 4 || !btnet::num(n[0], 0, 15, &c.slot) || !btnet::num(n[1], 0, 200, &c.fill) || !btnet::num(n[2], 0, 200, &c.tow) || !btnet::num(n[3], 0, 1, &c.shark)) return false;
            b.cranes.push_back(c);
        } else if (leverName(k) && (v == "0" || v == "1")) b.lev.push_back({k, v == "1"});
        else return false;
    }
    *o = b; return true;
}

// ---- W: the creatures ----
struct Pose { int64_t id = 0, kind = 0; double x = 0, y = 0, z = 0, yaw = 0, pitch = 0, roll = 0, tilt = 0, gape = 0, speed = 0, yawRate = 0; };   // cm, radians, gape 0..1, cm/s; kind 0 whale, 1 shark
inline std::string enc(const std::vector<Pose>& v) {
    std::string s = "W";
    for (auto& p : v) {
        s += " " + std::to_string(p.id) + " " + std::to_string(p.kind);
        for (double d : {p.x, p.y, p.z}) s += " " + std::to_string((long long)llround(d));
        for (double d : {std::remainder(p.yaw, 6.283185307179586), p.pitch, p.roll, p.tilt, p.gape}) s += " " + std::to_string((long long)llround(d * 1000));
        s += " " + std::to_string((long long)llround(p.speed)) + " " + std::to_string((long long)llround(p.yawRate * 1000));
    }
    return s;
}
inline bool dec(const std::vector<std::string>& w, std::vector<Pose>* o) {
    if (w.empty() || w[0] != "W" || (w.size() - 1) % 12 || w.size() > 1 + 12 * 8) return false;
    std::vector<Pose> v;
    for (size_t i = 1; i < w.size(); i += 12) {
        Pose p; int64_t n[12];
        static const int64_t hi[12] = {1000000000, 1, kFar, kFar, kFar, 7000, 7000, 7000, 7000, 1000, 10000, 7000};
        for (int k = 0; k < 12; k++) if (!btnet::num(w[i + k], k < 2 || k == 9 || k == 10 ? 0 : -hi[k], hi[k], &n[k])) return false;
        p.id = n[0]; p.kind = n[1]; p.x = (double)n[2]; p.y = (double)n[3]; p.z = (double)n[4];
        p.yaw = n[5] / 1e3; p.pitch = n[6] / 1e3; p.roll = n[7] / 1e3; p.tilt = n[8] / 1e3; p.gape = n[9] / 1e3; p.speed = (double)n[10]; p.yawRate = n[11] / 1e3;
        v.push_back(p);
    }
    *o = v; return true;
}
// a guest, every frame: `shown` swims on by itself and is drawn toward where the last message says it is by now
inline void follow(Pose& shown, const Pose& net, double age, double dt) {
    age = age < 0 ? 0 : age > 0.6 ? 0.6 : age;
    const double yaw = net.yaw + net.yawRate * age, mid = net.yaw + net.yawRate * age * 0.5, f = net.speed * age;
    const double tx = net.x + cos(mid) * cos(net.pitch) * f, ty = net.y + sin(mid) * cos(net.pitch) * f, tz = net.z + sin(net.pitch) * f;
    const double go = net.speed * dt, k = 1 - exp(-dt * 8);
    shown.x += cos(shown.yaw) * cos(shown.pitch) * go; shown.y += sin(shown.yaw) * cos(shown.pitch) * go; shown.z += sin(shown.pitch) * go;
    const double dx = tx - shown.x, dy = ty - shown.y, dz = tz - shown.z;
    if (dx * dx + dy * dy + dz * dz > 3000.0 * 3000.0) { shown = net; shown.x = tx; shown.y = ty; shown.z = tz; shown.yaw = yaw; return; }   // lost the thread
    shown.x += dx * k; shown.y += dy * k; shown.z += dz * k;
    shown.yaw += std::remainder(yaw - shown.yaw, 6.283185307179586) * k;
    shown.pitch += (net.pitch - shown.pitch) * k; shown.roll += (net.roll - shown.roll) * k; shown.tilt += (net.tilt - shown.tilt) * k; shown.gape += (net.gape - shown.gape) * k;
    shown.speed = net.speed; shown.yawRate = net.yawRate; shown.id = net.id; shown.kind = net.kind;
}
}  // namespace bsync
