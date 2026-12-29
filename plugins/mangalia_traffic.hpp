// Mangalia traffic -- part of mt_plugin_BoaterTown.dll (23 Dec 2026, 0.7.21). boater_town.ini [Traffic].
//
// Why the city had almost no traffic (offline, on the 23 Dec build's graph, dc_work/traffic_1223/analyse_graph.py):
//  1. Every traffic agent (AMTAIVehicleSpawnSystem) starts and is re-targeted through one node picker,
//         bool Pick(nav, const FVector* origin, float minDist, float maxDist, out, nodeFlagsMask, roadFlagsMask)
//     (0.7.20 exe+0x57be5e0, 0.7.21 exe+0x5dab7b0; the code is byte-identical, only nav's graph pointer moved 0x3d0 -> 0x438).
//     It takes the first node at or after rand() % N (CRT rand: 0..32767) that passes the masks. Traffic calls it with
//     masks 0x64 / 9 and (start) min -1 max -1, (target, two sites) min 10000 max -1: anywhere in the world.
//  2. So 48% of trips crossed between Mangalia and Jeju. Those take the Mud/NoAI link and Arini's off-road roads (A* +6000
//     s per entry) and last many times a city trip: most of the 1,420-agent pool sat in transit (the 7 Dec "drain"), not
//     in the streets.
//  3. Vanilla's last traffic-eligible node is #13210; every rand() from there to #17755 falls through to node #17756, a
//     single Mangalia lane start: 13.9% of ALL starts and targets land on that one node.
// The 8 Dec island-local detour (mangalia_traffic.cpp, parked) failed for the same reason as 3: it scanned forward from a
// random index over all our nodes, so every start in the long non-eligible tail wrapped onto one node -- 55% of
// Mangalia's targets on one node on today's graph.
//
// This part replaces those three picks only (recognised by their arguments, nothing else is touched) with uniform picks
// from two precomputed lists, rebuilt whenever the graph changes: eligible nodes inside Mangalia's box, eligible nodes
// outside it (Arini's roads are Offroad and never eligible). A start goes to Mangalia with probability MangaliaShare;
// a target stays on the origin's side, at least MinTripMeters away in Mangalia (the game's own 100 m elsewhere). No trip
// crosses Arini, no node gets more than its share, and the 32,768-node rand window no longer matters.
// MangaliaShare 0.66 gives both sides about the same agents per lane-km (city trips average 2.9 km, Jeju's 7.6 km).
// Server-side state: a dedicated server needs this part too (shortcut: only where this plugin runs).
#pragma once
#include <windows.h>
#include <intrin.h>
#include <algorithm>
#include <atomic>
#include <memory>
#include <vector>
#include "../include/mt_plugin.hpp"

namespace mangtraffic {
using namespace mt;
static const wchar_t* const INI = L"boater_town.ini";
// Mangalia's coast bounds (dc_work/metropolis/design.py, game cm) + 500 m. shortcut: move with the island.
static const double BX0 = -2534161, BX1 = -1812581, BY0 = -1709943, BY1 = -991104;
static const uint32_t NF = 0x64, RF = 9;   // the traffic sites' masks: crossroad / 0x20 / 0x40 nodes, Offroad|NoAI roads

using PickFn = bool (*)(void*, const double*, float, float, void*, uint32_t, uint32_t);
using FillFn = void (*)(void*, const void*);
static PickFn tramp;
static FillFn fill;
static int gOff;                 // nav -> graph (0x438 on 0.7.21), read from the picker itself
static double share = 0.66, minTripCm = 100000;
static bool diag;

struct Lists { const char* data = nullptr; int n = 0; std::vector<int> m, j; };
static std::shared_ptr<const Lists> lists;   // swapped whole; readers take a copy (std::atomic_load)
static SRWLOCK buildLock = SRWLOCK_INIT;
static std::atomic<long> cStartM{0}, cStartJ{0}, cTgtM{0}, cTgtJ{0}, cFall{0}, cOther{0};

static bool inBox(const double* p) { return p[0] > BX0 && p[0] < BX1 && p[1] > BY0 && p[1] < BY1; }
static uint32_t rnd() {
    thread_local uint32_t s = GetTickCount() ^ (GetCurrentThreadId() * 2654435761u) ^ 0x9E3779B9u;
    s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s;
}
// Node layout, read from the picker: graph {+0x10 data, +0x18 count}, 0xb0 per node, flags +0x7c, road +0x00
// (RoadFlags +0x2d4), location +0x20 (3 doubles). Checked against the picker's bytes in start().
static std::shared_ptr<const Lists> current(void* nav) {
    const char* g = *(const char* const*)((const char*)nav + gOff);
    if (!g) return nullptr;
    const char* data = *(const char* const*)(g + 0x10); int n = *(const int*)(g + 0x18);
    auto l = std::atomic_load(&lists);
    if (l && l->data == data && l->n == n) return l;
    AcquireSRWLockExclusive(&buildLock);
    l = std::atomic_load(&lists);
    if (!l || l->data != data || l->n != n) {
        auto b = std::make_shared<Lists>(); b->data = data; b->n = n;
        for (int i = 0; data && i < n; i++) {
            const char* d = data + (size_t)i * 0xb0;
            if (*(const uint32_t*)(d + 0x7c) & NF) continue;
            const char* road = *(const char* const*)d;
            if (road && (*(const uint32_t*)(road + 0x2d4) & RF)) continue;
            (inBox((const double*)(d + 0x20)) ? b->m : b->j).push_back(i);
        }
        MT_LOG("traffic: graph of %d nodes: %zu traffic nodes in Mangalia, %zu elsewhere", n, b->m.size(), b->j.size());
        std::atomic_store(&lists, std::shared_ptr<const Lists>(b));
        l = b;
    }
    ReleaseSRWLockExclusive(&buildLock);
    return l;
}
// A uniform node of v at least sqrt(min2) from o (o null: any); 48 tries, then none.
static bool pickFrom(const Lists& l, const std::vector<int>& v, const double* o, double min2, void* out) {
    if (v.empty()) return false;
    for (int t = 0; t < 48; t++) {
        const char* d = l.data + (size_t)v[rnd() % v.size()] * 0xb0;
        const double* p = (const double*)(d + 0x20);
        if (o && (p[0] - o[0]) * (p[0] - o[0]) + (p[1] - o[1]) * (p[1] - o[1]) + (p[2] - o[2]) * (p[2] - o[2]) < min2) continue;
        fill(out, d);
        return true;
    }
    return false;
}
static bool detour(void* nav, const double* o, float mn, float mx, void* out, uint32_t nf, uint32_t rf) {
    bool start = mn <= 0 && mx <= 0, target = mn > 0 && mx <= 0 && o;
    if (nf != NF || rf != RF || !(start || target) || !out) { if (diag) cOther++; return tramp(nav, o, mn, mx, out, nf, rf); }
    auto l = current(nav);
    if (l) {
        if (start) {
            bool m = (rnd() % 10000) < share * 10000;
            if (pickFrom(*l, m ? l->m : l->j, nullptr, 0, out) || pickFrom(*l, m ? l->j : l->m, nullptr, 0, out)) { if (diag) (m ? cStartM : cStartJ)++; return true; }
        } else {
            bool m = inBox(o);
            double g = (double)mn * mn, want = m ? (std::max)(g, minTripCm * minTripCm) : g;
            // shortcut: an island too small for MinTripMeters falls back to the game's minimum, then to the game's own pick
            if (pickFrom(*l, m ? l->m : l->j, o, want, out) || pickFrom(*l, m ? l->m : l->j, o, g, out)) { if (diag) (m ? cTgtM : cTgtJ)++; return true; }
        }
    }
    if (diag) cFall++;
    return tramp(nav, o, mn, mx, out, nf, rf);
}

static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(600000)) return 0;
    // the picker: prologue (16 position-independent bytes, the ones the trampoline re-runs), sub rsp,0x90, mov rbx,[rcx+graph]
    auto hits = find_sig("48 8B C4 48 89 58 08 48 89 68 10 48 89 70 18 57 48 81 EC 90 00 00 00 48 8B 99 ?? ?? 00 00 48 8B F9 0F 29 70 E8 0F 28 F3");
    static const unsigned char randIdiv[] = {0x99, 0x33, 0xED, 0xF7, 0xFB};                    // +0x7a: cdq; xor ebp,ebp; idiv ebx (rand() % N)
    static const unsigned char node[] = {0x48, 0x69, 0xD0, 0xB0, 0x00, 0x00, 0x00, 0x49, 0x03, 0xD2, 0x44, 0x85, 0x5A, 0x7C, 0x75, 0x6A,
                                         0x45, 0x85, 0xC9, 0x74, 0x11, 0x48, 0x8B, 0x02, 0x48, 0x85, 0xC0, 0x74, 0x09, 0x44, 0x85, 0x88,
                                         0xD4, 0x02, 0x00, 0x00};                                // +0xca: node size, flags, road flags
    static const unsigned char fillCall[] = {0x48, 0x8B, 0x8C, 0x24, 0xC0, 0x00, 0x00, 0x00, 0xE8};   // +0x184: mov rcx,[rsp+0xc0]; call fill
    uintptr_t fn = hits.size() == 1 ? hits[0] : 0;
    if (!fn || memcmp((void*)(fn + 0x7a), randIdiv, sizeof randIdiv) || memcmp((void*)(fn + 0xca), node, sizeof node)
        || memcmp((void*)(fn + 0x184), fillCall, sizeof fillCall)) {
        MT_LOG("traffic: the game's road-node picker changed (%zu matches) -- off", hits.size());
        return 0;
    }
    gOff = *(const int*)(fn + 0x1a);
    fill = (FillFn)(fn + 0x191 + *(const int*)(fn + 0x18d));
    unsigned char* t = (unsigned char*)VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!t) return 0;
    memcpy(t, (void*)fn, 16);
    t[16] = 0xFF; t[17] = 0x25; memset(t + 18, 0, 4);   // jmp [rip+0] -> fn+16
    uintptr_t back = fn + 16; memcpy(t + 22, &back, 8);
    tramp = (PickFn)t;
    unsigned char p[16] = {0x48, 0xB8};                 // mov rax, detour; jmp rax; nop x4
    uintptr_t to = (uintptr_t)&detour; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0; memset(p + 12, 0x90, 4);
    if (!api->patch_bytes(fn, p, sizeof p)) { MT_LOG("traffic: patch failed -- off"); return 0; }
    MT_LOG("traffic: on at exe+0x%llx (graph +0x%x): Mangalia gets %.0f%% of traffic starts, trips stay on their island, city trips >= %.0f m",
           (unsigned long long)(fn - api->module_base()), gOff, share * 100, minTripCm / 100);
    while (diag) {
        Sleep(300000);
        MT_LOG("traffic diag: starts Mangalia %ld / elsewhere %ld, targets Mangalia %ld / elsewhere %ld, fell back %ld, other picks %ld",
               cStartM.load(), cStartJ.load(), cTgtM.load(), cTgtJ.load(), cFall.load(), cOther.load());
    }
    return 0;
}

// [Traffic] Enabled=1, MangaliaShare=0.66 (0..1 of traffic starts), MinTripMeters=1000, Diag=0
static void start() {
    if (iniInt(INI, L"Traffic", L"Enabled", 1) == 0) { MT_LOG("traffic: off (boater_town.ini [Traffic] Enabled=0)"); return; }
    share = (std::min)(1.0, (std::max)(0.0, iniNum(INI, L"Traffic", L"MangaliaShare", 0.66)));
    minTripCm = (std::max)(100.0, iniNum(INI, L"Traffic", L"MinTripMeters", 1000)) * 100;
    diag = iniInt(INI, L"Traffic", L"Diag", 0) != 0;
    CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr));
}
}  // namespace mangtraffic
