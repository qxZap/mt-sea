// bt_net.hpp (27 Dec 2026) -- messages between the plugins on several machines, over the game's own connection.
//
//   guest -> server/host   MotorTownPlayerController.ServerEnterVehicleByIdAndSeatName(VehicleId = kMagic, SeatName = our text)
//   server/host -> guest   MotorTownPlayerController.ClientPlayerLoggedout(PlayerName = our text)
// Both are the game's reliable, ordered network calls with a string in them. The receiving plugin takes the call before the game sees
// it, by swapping UFunction::Func (a data pointer, no code patch): the loader's hook never sees calls on a player controller.
// Works the same in single player and on a host for himself (the call then runs locally), as a guest, and on a dedicated server.
// Without the plugin on the other side nothing happens: a server looks for vehicle -770417 and finds none; the server only ever
// writes to players who said hello first.
//
// Who sent it is the player controller the call arrived on, so a sender cannot pretend to be somebody else.
//
//   btnet::Net net("REST", 1);               channel (letters/digits), protocol version
//   net.onServer = [](Obj pc, text) {...}    the authority: decide here
//   net.onLeave  = [](Obj pc) {...}          he left, or was silent for 20 s
//   net.onClient = [](text) {...}
//   net.start()    once, on the game thread;  net.tick(localPC, now) about 10 times a second, on the game thread
//   net.up(text) / net.down(pc, text) / net.all(text);  net.linked = a server with the plugin answered
// Several plugins may each carry this header: every channel takes its own messages and hands the rest on.
#pragma once
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace btnet {
static const int64_t kMagic = -770417;
static const size_t kMaxText = 1500;   // characters in one message
static const int kPerSecond = 20;      // a sender's messages per second; more are dropped

// ---- the part without an engine (bt_net_test.cpp) ----
// "BT~<channel>~<text>" -> text, only when the channel is ours and every character is printable
inline bool unwrap(const std::string& s, const std::string& ch, std::string* out) {
    const std::string h = "BT~" + ch + "~";
    if (s.size() < h.size() || s.size() > kMaxText + h.size() || s.compare(0, h.size(), h)) return false;
    for (unsigned char c : s) if (c < 32 || c == 127) return false;
    *out = s.substr(h.size()); return true;
}
struct Bucket { double t = 0, have = kPerSecond; bool take(double now) { have = (have + (now - t) * kPerSecond); if (have > kPerSecond) have = kPerSecond; t = now; if (have < 1) return false; have -= 1; return true; } };
// words split at spaces; a number must be the whole word and in range, else the message is refused
inline std::vector<std::string> words(const std::string& s) { std::vector<std::string> v; std::string w; for (char c : s + " ") if (c == ' ') { if (!w.empty()) v.push_back(w); w.clear(); } else w += c; return v; }
inline bool num(const std::string& s, int64_t lo, int64_t hi, int64_t* out) {
    if (s.empty() || s.size() > 18) return false;
    size_t i = s[0] == '-'; if (i == s.size()) return false; int64_t v = 0;
    for (; i < s.size(); i++) { if (s[i] < '0' || s[i] > '9') return false; v = v * 10 + (s[i] - '0'); }
    if (s[0] == '-') v = -v; if (v < lo || v > hi) return false; *out = v; return true;
}
}  // namespace btnet

#ifndef BTNET_TEST
#include "../include/mt_plugin.hpp"
namespace btnet {
using namespace mt;
struct Obj { uintptr_t o = 0; int idx = -1; };
inline Obj refOf(uintptr_t o) { return {o, o ? get<int>(o + L().obj_index) : -1}; }
inline bool alive(const Obj& r) { return r.o && r.idx >= 0 && api->object(r.idx) == r.o && !(get<uint32_t>(r.o + L().obj_flags) & 0x40000000u); }
struct WStr { const wchar_t* d; int n, m; };
inline std::string utf8(const wchar_t* w, int n) { std::string s(n * 3 + 1, 0); s.resize((std::max)(0, WideCharToMultiByte(CP_UTF8, 0, w, n, &s[0], (int)s.size(), nullptr, nullptr))); return s; }
inline std::wstring utf16(const std::string& s) { std::wstring w(s.size() + 1, 0); w.resize((std::max)(0, MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], (int)w.size()))); return w; }

struct Net;
inline Net*& self() { static Net* n = nullptr; return n; }   // one per DLL
typedef void (*Native)(void* ctx, void* stack, void* result);

struct Net {
    std::string ch; int ver;
    std::function<void(Obj, const std::string&)> onServer; std::function<void(Obj)> onLeave, onJoin; std::function<void(const std::string&)> onClient;
    bool linked = false, wrongVersion = false; int refused = 0;
    Net(const char* c, int v) : ch(c), ver(v) {}

    bool start() {
        fUp = api->find_object("Function", "ServerEnterVehicleByIdAndSeatName", "MotorTownPlayerController"); fDown = api->find_object("Function", "ClientPlayerLoggedout", "MotorTownPlayerController");
        if (!fUp || !fDown) { MT_LOG("bt_net: the game's calls were not found -- no messages"); return false; }
        uId = off(fUp, "VehicleId"); uTxt = off(fUp, "SeatName"); dTxt = off(fDown, "PlayerName");
        const int a = funcSlot(fUp), b = funcSlot(fDown);
        if (uId < 0 || uTxt < 0 || dTxt < 0 || a < 0 || a != b) { MT_LOG("bt_net: the calls look different after a game update (%d %d %d, %d %d) -- no messages", uId, uTxt, dTxt, a, b); return false; }
        self() = this;
        prevUp = get<Native>(fUp + a); prevDown = get<Native>(fDown + b);
        const Native u = upHook, d = downHook; wr(fUp + a, &u, 8); wr(fDown + b, &d, 8);
        MT_LOG("bt_net %s v%d ready (Func at +%x)", ch.c_str(), ver, a);
        return true;
    }
    bool up(const std::string& s) { if (!alive(local)) return false; send(local.o, fUp, uTxt, s, true); return true; }
    void down(const Obj& pc, const std::string& s) { if (alive(pc)) send(pc.o, fDown, dTxt, s, false); }
    void all(const std::string& s) { for (auto& p : peers) down(p.second.pc, s); }

    // localPC: this machine's own player controller, 0 on a dedicated server or in the menu
    void tick(uintptr_t localPC, double now) {
        if (!prevUp) return;
        if (localPC != local.o || (localPC && !alive(local))) { local = refOf(localPC); linked = wrongVersion = false; tries = 0; hiAt = -1e9; }
        if (localPC && !wrongVersion && now - hiAt > (linked ? 5 : 3) && (linked || tries < 6 || now - hiAt > 60)) { hiAt = now; tries++; up("hi " + std::to_string(ver)); }
        std::deque<In> q; q.swap(in);
        for (In& m : q) {
            if (!m.toServer) {
                if (m.text == "ok") { if (!linked) MT_LOG("bt_net: the server has the plugin"); linked = true; tries = 0; }
                else if (m.text.compare(0, 3, "no ") == 0) { if (!wrongVersion) MT_LOG("bt_net: the server has version %s, we have %d", m.text.c_str() + 3, ver); wrongVersion = true; linked = false; }
                else if (onClient) onClient(m.text);
                continue;
            }
            if (!alive(m.pc)) continue;
            auto it = peers.find(m.pc.o); if (it != peers.end() && it->second.pc.idx != m.pc.idx) { gone(it->second.pc); peers.erase(it); it = peers.end(); }
            if (m.text.compare(0, 3, "hi ") == 0) {
                if (m.text != "hi " + std::to_string(ver)) { down(m.pc, "no " + std::to_string(ver)); continue; }
                const bool fresh = it == peers.end(); Peer& p = peers[m.pc.o]; p.pc = m.pc; p.seen = now; down(m.pc, "ok");
                if (fresh && onJoin) onJoin(m.pc);
            } else if (it == peers.end()) refused++;                     // never said hello
            else { it->second.seen = now; if (onServer) onServer(m.pc, m.text); }
        }
        for (auto it = peers.begin(); it != peers.end();) if (!alive(it->second.pc) || now - it->second.seen > 20) { gone(it->second.pc); it = peers.erase(it); } else ++it;
    }
    size_t players() const { return peers.size(); }

private:
    struct In { bool toServer; Obj pc; std::string text; }; struct Peer { Obj pc; double seen = 0; };
    std::deque<In> in; std::map<uintptr_t, Peer> peers; std::map<uintptr_t, Bucket> rate; Obj local; double hiAt = -1e9; int tries = 0;
    uintptr_t fUp = 0, fDown = 0; int uId = -1, uTxt = -1, dTxt = -1; Native prevUp = nullptr, prevDown = nullptr;
    void gone(const Obj& pc) { rate.erase(pc.o); if (onLeave) onLeave(pc); }
    // UFunction::Func: the only pointer into the game's code in the tail of the object (0xD8 in 0.7.21)
    static int funcSlot(uintptr_t f) {
        for (int o = 0xB0; o < 0x100; o += 8) { const uintptr_t v = get<uintptr_t>(f + o); MEMORY_BASIC_INFORMATION m;
            if (v > 0x10000 && VirtualQuery((void*)v, &m, sizeof m) && m.State == MEM_COMMIT && m.Type == MEM_IMAGE && (m.Protect & 0xF0)) return o; }   // executable, an exe or another plugin's hook
        return -1;
    }
    void send(uintptr_t pc, uintptr_t f, int at, const std::string& s, bool toServer) {
        const std::wstring w = utf16("BT~" + ch + "~" + s); const WStr t{w.c_str(), (int)w.size() + 1, (int)w.size() + 1};
        alignas(16) unsigned char b[128] = {0}; memcpy(b + at, &t, sizeof t); if (toServer) memcpy(b + uId, &kMagic, 8);
        api->process_event(pc, f, b);
    }
    bool take(void* ctx, void* stack, uintptr_t f, int at, bool toServer) {   // inside the game's call: only copy, the work is done in tick()
        const uintptr_t s = (uintptr_t)stack;                                  // FFrame: Node +10, Code +20 (null for a direct call), Locals = the parameters +28
        if (get<uintptr_t>(s + 0x10) != f || get<uintptr_t>(s + 0x20)) return false;
        const uintptr_t p = get<uintptr_t>(s + 0x28); if (!p || (toServer && get<int64_t>(p + uId) != kMagic)) return false;
        const WStr t = get<WStr>(p + at, WStr{}); if (!t.d || t.n < 5 || t.n > (int)kMaxText + 64) return false;
        std::wstring w(t.n - 1, 0); if (!api->read((uintptr_t)t.d, &w[0], w.size() * 2)) return false;
        std::string x; if (!unwrap(utf8(w.data(), (int)w.size()), ch, &x)) return false;
        const uintptr_t pc = (uintptr_t)ctx;
        if (toServer && !rate[pc].take(GetTickCount64() / 1000.0)) { refused++; return true; }
        if (in.size() < 1000) in.push_back({toServer, refOf(pc), x});
        return true;
    }
    static void upHook(void* c, void* s, void* r) { Net* n = self(); if (!n->take(c, s, n->fUp, n->uTxt, true)) n->prevUp(c, s, r); }
    static void downHook(void* c, void* s, void* r) { Net* n = self(); if (!n->take(c, s, n->fDown, n->dTxt, false)) n->prevDown(c, s, r); }
};
// this machine's own player controller (a host also has his guests' controllers): the one a LocalPlayer sits in. 0 = none
inline uintptr_t localController() {
    static Obj r; static ULONGLONG last = 0; if (alive(r)) return r.o;
    if (GetTickCount64() - last < 5000) return 0; last = GetTickCount64();
    static uintptr_t cPC = api->find_object("Class", "MotorTownPlayerController", "/Script/MotorTown"), cLP = api->find_object("Class", "LocalPlayer", "/Script/Engine"); static const int oP = cPC ? off(cPC, "Player") : -1;
    if (!cPC || !cLP || oP < 0) return 0;
    for (int i = 0, n = api->num_objects(); i < n; i++) { const uintptr_t o = api->object(i); if (!o || isCDO(o) || !api->is_a(classOf(o), cPC) || (get<uint32_t>(o + L().obj_flags) & 0x40000000u)) continue;
        const uintptr_t pl = get<uintptr_t>(o + oP); if (pl && api->is_a(classOf(pl), cLP)) { r = refOf(o); return o; } }
    return 0;
}
}  // namespace btnet
#endif
