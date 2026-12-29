// loading_watch.hpp -- why "LOADING ..." stays after a teleport (28 Dec 2026); included by boater_town.cpp, namespace boatertown, game thread only.
// The game holds a character while any streaming cell within 5 m of it is not shown (a vehicle: its half length + 10 m), exe+0x5c0da00 on 0.7.21. The engine
// loads 4 cells at a time, the LARGEST first over the whole 2.5 km ring, so the small cells under the feet came last of 300-550 (28 Dec 12:23:25: ~55 s at
// Mangalia). wp.Runtime.RuntimeSpatialHashSortUsingCellExtent 0 (consoleVars) sorts by grid level, then distance: they come within the first ~35.
// This watch writes what is missing when a player still hangs on one spot for over 5 s.
// SHOWING was the second half (28 Dec 15:18: the cell loaded after 4 s, shown after 23 s): one level at a time, higher grid levels first, and the game's own ini
// allows 2 ms, 3 components a step and 180 components a FRAME. hold() looks 4 times a second: only while the player hangs on one spot AND a cell under him is
// missing, those cells go first, and once one is loaded the limits are lifted. All of it is put back the moment he is free.
namespace loadwatch {
struct Cell { double x, y, half; uintptr_t cell, stream, data; bool land; };
static std::vector<Cell> cells;
static uintptr_t fVisible, fLoaded, fViewTarget;
static int oLevel = -1;
static std::vector<std::pair<uintptr_t, int>> first;   // cell data, its own level

static bool within(double x, double y, double half, double px, double py, double r) {   // the cell's square and a circle
    const double dx = (std::max)(fabs(px - x) - half, 0.0), dy = (std::max)(fabs(py - y) - half, 0.0);
    return dx * dx + dy * dy < r * r;
}
// A held body on foot keeps its position to the last bit; a vehicle still trembles on its springs, so until 28 Dec evening both looks took it for moving and said nothing (a rented
// freighter hung for 75 s). And its reach: the game takes half its length + 10 m, a freighter is over the 25 m used for all.
static bool movedFrom(const Vec& a, const Vec& b, bool vehicle) { return vehicle ? fabs(a.x - b.x) > 5 || fabs(a.y - b.y) > 5 || fabs(a.z - b.z) > 5 : memcmp(&a, &b, sizeof a) != 0; }
static double reachOf(uintptr_t pawn, bool vehicle) {
    static uintptr_t f = api->find_object("Function", "GetActorBounds", "Actor"); static const int pE = f ? off(f, "BoxExtent") : -1, pO = f ? off(f, "bOnlyCollidingComponents") : -1;
    if (!vehicle) return 500;
    if (pE < 0 || pO < 0) return 2500;
    alignas(16) unsigned char q[0x80] = {0}; q[pO] = 1; api->process_event(pawn, f, q); Vec e; memcpy(&e, q + pE, sizeof e); return (std::max)(2500.0, (std::max)(e.x, e.y) + 1000);
}
static bool ask(uintptr_t o, uintptr_t fn) { unsigned char q[0x10] = {0}; api->process_event(o, fn, q); return q[0] != 0; }

static void newWorld() {   // one pass over all objects (~50 ms), while the world comes up
    cells.clear(); first.clear();
    uintptr_t cCell = api->find_object("Class", "WorldPartitionRuntimeLevelStreamingCell", "/Script/Engine");
    uintptr_t cData = api->find_object("Class", "WorldPartitionRuntimeCellDataSpatialHash", "/Script/Engine");
    fVisible = api->find_object("Function", "IsLevelVisible", "LevelStreaming");
    fLoaded = api->find_object("Function", "IsLevelLoaded", "LevelStreaming");
    fViewTarget = api->find_object("Function", "GetViewTarget", "Controller");
    const int oS = cCell ? off(cCell, "LevelStreaming") : -1, oD = cCell ? off(cCell, "RuntimeCellData") : -1, oL = cCell ? off(cCell, "DataLayers") : -1;
    const int oP = cData ? off(cData, "Position") : -1, oE = cData ? off(cData, "Extent") : -1;
    oLevel = cData ? off(cData, "HierarchicalLevel") : -1;
    if (!fVisible || !fLoaded || oS < 0 || oD < 0 || oP < 0 || oE < 0) { MT_LOG("loading watch: off, the engine's cell fields were not found"); return; }
    static const uint32_t land = (uint32_t)api->name_index("Landscape"); const int oG = off(cData, "GridName");
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        uintptr_t o = api->object(i);
        if (!o || isCDO(o) || classOf(o) != cCell) continue;
        uintptr_t s = get<uintptr_t>(o + oS), d = get<uintptr_t>(o + oD);
        if (!s || !d) continue;                                  // always loaded: no level of its own
        if (oL >= 0 && get<int>(o + oL + 16, 0) > 0) continue;   // DataLayers (a flag, then the array): the game's check skips those cells
        const Vec p = get<Vec>(d + oP);
        cells.push_back({p.x, p.y, (double)get<float>(d + oE), o, s, d, land && oG >= 0 && get<uint32_t>(d + oG) == land});
    }
    MT_LOG("loading watch: %zu map cells", cells.size());
}

struct Limit { const wchar_t* name; float up, was; };
static Limit limits[] = {{L"s.LevelStreamingActorsUpdateTimeLimit", 100, -1}, {L"s.LevelStreamingComponentsRegistrationGranularity", 50, -1}, {L"s.LevelStreamingComponentsRegistrationMaxPerFrame", 100000, -1}};
static bool lifted;

static float varNow(const wchar_t* name) {
    static uintptr_t fGetF = api->find_object("Function", "GetConsoleVariableFloatValue", "KismetSystemLibrary");
    if (!fGetF || !systemCDO) return -1;
    struct { const wchar_t* d; int n, m; } in = {name, (int)wcslen(name) + 1, (int)wcslen(name) + 1};
    alignas(16) unsigned char g[0x40] = {0};
    memcpy(g + off(fGetF, "VariableName"), &in, sizeof in);
    api->process_event(systemCDO, fGetF, g);
    float v; memcpy(&v, g + off(fGetF, "ReturnValue"), 4); return v;
}
static void setLimits(uintptr_t ctx, bool up) {
    if (up == lifted) return;
    for (Limit& l : limits) {
        if (up) l.was = varNow(l.name);
        if (!(l.was > 0)) continue;            // unknown to this game version: never written, so never to be put back
        wchar_t c[128]; swprintf_s(c, L"%s %g", l.name, up ? l.up : l.was); console1(ctx, c);
    }
    lifted = up;
}
static void release(uintptr_t ctx) {
    for (auto& f : first) if (alive(f.first)) wr(f.first + oLevel, &f.second, 4);
    first.clear(); setLimits(ctx, false);
}
static void hold(uintptr_t pawn) {   // every 250 ms
    static uintptr_t fLoc = api->find_object("Function", "K2_GetActorLocation", "Actor");
    static Vec last; static ULONGLONG since, liftAt; static int on = -1;
    if (on < 0) on = GetPrivateProfileIntW(L"Streaming", L"FastShow", 1, (gameDir() + L"plugins\\" + INI).c_str()) != 0;
    if (!on || cells.empty() || !fLoc || oLevel < 0) { if (lifted || !first.empty()) release(pawn); return; }
    const ULONGLONG t = GetTickCount64();
    Vec at{}; api->process_event(pawn, fLoc, &at);
    const bool veh = cVeh && api->is_a(classOf(pawn), cVeh), moved = movedFrom(at, last, veh);
    bool missing = false, ready = false;
    if (moved) { last = at; }
    else {
        const double r = reachOf(pawn, veh);
        for (const Cell& c : cells) {
            if (!within(c.x, c.y, c.half, at.x, at.y, r)) continue;
            if (!alive(c.stream) || !alive(c.data)) { cells.clear(); release(pawn); return; }
            if (ask(c.stream, fVisible)) continue;
            missing = true; ready |= ask(c.stream, fLoaded);
            const int own = get<int>(c.data + oLevel), top = c.land ? 8 : 10;   // the grids' highest levels: before everything but the few cells up there
            bool have = false; for (auto& f : first) have |= f.first == c.data;
            if (!have && own < top && wr(c.data + oLevel, &top, 4)) first.push_back({c.data, own});
        }
    }
    if (missing) { if (!since) { since = t; liftAt = 0; } if (ready && !lifted) { setLimits(pawn, true); liftAt = t; } return; }
    if (!since) return;
    const size_t n = first.size(); const bool was = lifted;
    release(pawn);
    MT_LOG("fast show: held %.1f s, %zu cell(s) put first, limits %s%.1f s; now %.0f ms, %.0f a step, %.0f a frame", (t - since) / 1000.0, n, was ? "lifted for " : "not lifted, ",
           was ? (t - liftAt) / 1000.0 : 0.0, varNow(limits[0].name), varNow(limits[1].name), varNow(limits[2].name));
    since = 0;
}

static void tick(uintptr_t pawn, uintptr_t ctrl) {   // every 2 s
    static uintptr_t fLoc = api->find_object("Function", "K2_GetActorLocation", "Actor");
    static Vec last; static ULONGLONG since, said; static bool held;
    if (cells.empty() || !fLoc) return;
    const ULONGLONG t = GetTickCount64();
    Vec at{}; api->process_event(pawn, fLoc, &at);
    const bool veh = cVeh && api->is_a(classOf(pawn), cVeh), moved = movedFrom(at, last, veh);
    if (moved) {
        if (held) MT_LOG("LOADING over: the player moves again after %.0f s", (t - since) / 1000.0);
        last = at; since = t; said = 0; held = false; return;
    }
    if (t - since < 5000 || (said && t - said < 10000)) return;
    const double r = reachOf(pawn, veh);
    int under = 0, missing = 0, ring = 0; std::string what;
    for (const Cell& c : cells) {
        const bool u = within(c.x, c.y, c.half, at.x, at.y, r);
        if (!u && !within(c.x, c.y, c.half, at.x, at.y, c.land ? 256000 : 25600)) continue;
        if (!alive(c.stream)) { cells.clear(); return; }   // another world
        under += u;
        if (ask(c.stream, fVisible)) continue;
        ring++;
        if (!u) continue;
        char b[160]; snprintf(b, sizeof b, "%s%s (%s, %.0f m, %s)", missing++ ? ", " : "", objName(c.cell).c_str(), c.land ? "Landscape" : "MainGrid", c.half / 50,
                              ask(c.stream, fLoaded) ? "loaded, waiting to be shown" : "not loaded: in the queue, or its old copy is not collected yet");
        if (what.size() < 700) what += b;
    }
    if (!missing) { if (held) MT_LOG("LOADING over: every cell under the player is in after %.0f s", (t - since) / 1000.0); held = false; said = t; return; }
    held = true; said = t;
    uintptr_t vt = 0; Vec v = at;
    if (fViewTarget) api->process_event(ctrl, fViewTarget, &vt);
    if (vt && alive(vt)) api->process_event(vt, fLoc, &v);
    MT_LOG("LOADING%s: %.0f s on one spot, %.0f %.0f %.0f: %d of %d cell(s) under the player missing, %d in the whole ring; the map loads round %s, %.0f m away; missing: %s",
           veh ? " in a vehicle" : "", (t - since) / 1000.0, at.x, at.y, at.z, missing, under, ring, vt ? objName(vt).c_str() : "nothing", sqrt((v.x - at.x) * (v.x - at.x) + (v.y - at.y) * (v.y - at.y)) / 100, what.c_str());
}

static void demo() {
    if (!within(0, 0, 100, 0, 0, 5) || !within(0, 0, 100, 104, 0, 5) || within(0, 0, 100, 106, 0, 5) || within(0, 0, 100, 104, 104, 5) || movedFrom({0, 0, 3}, {0, 0, 0}, true) || !movedFrom({0, 0, 3}, {0, 0, 0}, false) || !movedFrom({9, 0, 0}, {0, 0, 0}, true)) MT_LOG("SELF-CHECK FAILED: loading watch");
}
}  // namespace loadwatch
