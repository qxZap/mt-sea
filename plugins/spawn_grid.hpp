// Spawn grid (23 Dec 2026, user: "a map of spawners, then realize exactly which one to tick ... ticked on changes, not
// constantly"). Actors that sleep when no player is near (the seabed's cargo spawners, their BP_TR_ items) are bucketed
// once by cell; each pass works out the cells within range of any player and only touches actors in cells that entered
// or left that set. Cells that entered go first in the queue (a player is there), cells that left go last. A new actor
// is placed and settled when it is first seen, so after a world load every far actor is switched off on its first visit.
// A cell is active when its SQUARE comes within range of a player, so every actor within range of a player is awake; an
// actor up to range + one cell diagonal may stay awake too.
// Pure logic, no game calls: the game side is the callback object (see spawn_grid_test.cpp for a fake one).
#pragma once
#include <cmath>
#include <cstdint>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace spawngrid {
struct Pt { double x, y; };
struct One { int idx; uintptr_t o; };   // the list's element: anything with idx (object index) and o (address)

inline int64_t cellOf(Pt p, double C) {
    return ((int64_t)std::floor(p.x / C) << 32) | (uint32_t)(int32_t)std::floor(p.y / C);
}
// every cell whose square lies within r of a player (all in the same units as C)
inline std::unordered_set<int64_t> activeCells(const std::vector<Pt>& players, double r, double C) {
    std::unordered_set<int64_t> s;
    for (const Pt& p : players) {
        const int64_t x0 = (int64_t)std::floor((p.x - r) / C), x1 = (int64_t)std::floor((p.x + r) / C);
        const int64_t y0 = (int64_t)std::floor((p.y - r) / C), y1 = (int64_t)std::floor((p.y + r) / C);
        for (int64_t cx = x0; cx <= x1; cx++)
            for (int64_t cy = y0; cy <= y1; cy++) {
                const double nx = std::fmax(cx * C, std::fmin(p.x, (cx + 1) * C)), ny = std::fmax(cy * C, std::fmin(p.y, (cy + 1) * C));
                if ((nx - p.x) * (nx - p.x) + (ny - p.y) * (ny - p.y) <= r * r) s.insert((cx << 32) | (uint32_t)(int32_t)cy);
            }
    }
    return s;
}

struct Grid {
    double C = 25600;
    bool movable = false;   // items: re-located while awake (they are carried and fall); spawners never move
    struct Ent { int idx; int64_t cell; bool off; unsigned stamp; };   // off = switched off by THIS grid
    std::unordered_map<uintptr_t, Ent> ents;
    std::unordered_map<int64_t, std::vector<uintptr_t>> cells;
    std::unordered_set<int64_t> active;
    std::deque<int64_t> todo;
    std::unordered_set<int64_t> queued;
    std::unordered_set<uintptr_t> watch;   // awake only because keep() says so (held, simulating): asked every pass
    size_t nOff = 0, member = 0;           // member: position in todo.front()'s list
    bool restart = false;
    unsigned gen = ~0u, stamp = 0;
    size_t ingest = 0;                     // position in the current list; == size: ingested
    int offNow = 0, onNow = 0, located = 0;

    bool busy(size_t listSize, unsigned listGen) const { return !todo.empty() || listGen != gen || ingest < listSize; }
    void setActive(std::unordered_set<int64_t> now) {
        for (int64_t c : now) if (!active.count(c)) { queued.insert(c); todo.push_front(c); member = 0; }   // a dupe further back is skipped
        for (int64_t c : active) if (!now.count(c) && queued.insert(c).second) todo.push_back(c);
        active.swap(now);
    }
    void unlink(uintptr_t o, int64_t c) {
        auto it = cells.find(c);
        if (it == cells.end()) return;
        auto& v = it->second;
        for (size_t i = 0; i < v.size(); i++) if (v[i] == o) { v[i] = v.back(); v.pop_back(); break; }
        if (v.empty()) cells.erase(it);
        if (!todo.empty() && todo.front() == c) restart = true;   // the list under the cursor changed: start it again (settling is idempotent)
    }
    void forget(uintptr_t o) {
        auto it = ents.find(o);
        if (it == ents.end()) return;
        if (it->second.off) nOff--;
        unlink(o, it->second.cell);
        watch.erase(o);
        ents.erase(it);
    }
    // one actor to the state its cell (and keep) asks for; false: out of flips
    template <class Cb> bool settle(uintptr_t o, Ent& e, Cb& cb, int& budget) {
        if (!cb.alive(e.idx, o)) return true;   // freed since it was listed (teleport, stream-out): never touch it; the list pass drops it
        if (movable && !e.off) {
            located++;
            const int64_t c = cellOf(cb.locate(o), C);
            if (c != e.cell) { unlink(o, e.cell); e.cell = c; cells[c].push_back(o); }
        }
        const bool keep = !e.off && cb.keep(o);
        if (keep) watch.insert(o); else watch.erase(o);
        const bool wantOff = !keep && !active.count(e.cell);
        if (wantOff == e.off) return true;
        if (budget <= 0) return false;
        if (wantOff) { if (!cb.setOff(o)) return true; e.off = true; nOff++; offNow++; }   // the game's own off: never ours
        else { cb.setOn(o); e.off = false; nOff--; onNow++; }
        budget--;
        return true;
    }
    // one pass: players and range in the units of C; list = every such actor alive now, listGen changes when it is replaced
    template <class L, class Cb> void pass(const std::vector<L>& list, unsigned listGen, const std::vector<Pt>& players, double range, Cb& cb, int& budget) {
        offNow = onNow = located = 0;
        if (players.empty() || range <= 0) return;
        setActive(activeCells(players, range, C));
        for (auto it = watch.begin(); it != watch.end();) {   // held / simulating ones: may have moved, may have let go
            const uintptr_t o = *it++;
            auto e = ents.find(o);
            if (e == ents.end()) { watch.erase(o); continue; }
            if (!settle(o, e->second, cb, budget) || cb.over()) return;
        }
        while (!todo.empty()) {   // cells that changed: front = entered, back = left
            const int64_t c = todo.front();
            if (queued.count(c))
                for (;;) {
                    auto cl = cells.find(c);
                    if (cl == cells.end() || member >= cl->second.size()) break;
                    const uintptr_t o = cl->second[member];
                    restart = false;
                    if (!settle(o, ents[o], cb, budget)) return;   // out of flips: this one again next pass
                    member = restart ? 0 : member + 1;
                    if (cb.over()) return;
                }
            queued.erase(c); todo.pop_front(); member = 0;
        }
        if (listGen != gen) { gen = listGen; ingest = 0; stamp++; }
        for (; ingest < list.size(); ingest++) {   // the list: known ones stamped, new ones placed and settled at once
            const L& r = list[ingest];
            if ((ingest & 63) == 63 && cb.over()) return;
            if (!cb.alive(r.idx, r.o)) continue;
            auto it = ents.find(r.o);
            if (it != ents.end() && it->second.idx == r.idx) { it->second.stamp = stamp; continue; }
            if (it != ents.end()) forget(r.o);   // a new actor at a dead one's address: not ours
            located++;
            const int64_t c = cellOf(cb.locate(r.o), C);
            Ent& e = ents[r.o] = {r.idx, c, false, stamp};
            cells[c].push_back(r.o);
            if (!settle(r.o, e, cb, budget)) { forget(r.o); return; }   // out of flips: placed again next pass
            if (cb.over()) { ingest++; return; }
        }
        for (auto it = ents.begin(); it != ents.end();) {   // not in the list any more: gone
            if (it->second.stamp == stamp) { ++it; continue; }
            const uintptr_t o = it->first; ++it;
            forget(o);
        }
    }
};
}  // namespace spawngrid
