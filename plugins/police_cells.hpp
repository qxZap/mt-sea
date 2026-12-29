// police_cells.hpp -- only a policeman opens a cell (28 Dec 2026, the user). Included and started by boater_town.cpp.
// Setting: plugins\boater_town.ini [PoliceCells] OfficersOnly=1 (0 = plain F doors, as without this plugin).
//
// A cell door is the game's Base_OutDoor with the police pack's barred leaf (bp_registry PolDoor_04_*); no other door is touched. The one
//   barred leaf that is no cell, the gate into the cell corridor, stays a plain door: known by its place (GATE), so if it is moved, move that.
// Police right now = the game lets this player act as police (its own test: a server that names its policemen counts only those)
//   AND he wears the game's police uniform, or the vehicle he last drove is a police one within CAR_NEAR of him.
// Where it is refused: F ends in the door's HandleUse(Interactor) on the host/server, and ServerHandleUse has already thrown out any
//   Interactor that is not that connection's own character (exe+0x5cb54a0). So a client cannot get round it, with or without a plugin.
// The prompt: while the local player is no policeman, the door's interactable is inactive on this machine only; the game offers no F on
//   an inactive one (exe+0x5a63e3c). The leaf still stops the F ray, so nobody uses a bench through a cell door (and gets out that way).
// Way out of a cell with no officer about: the game's own menu > Respawn (100 coins). It refuses a police suspect, which lasts 90 s.
#pragma once
#include <cmath>
#include "../include/mt_plugin.hpp"

namespace policecells {
using namespace mt;
static const char* LEAF = "/Game/Models/PolygonPoliceStation/Meshes/Buildings/SM_Bld_Door_04";
static const double CAR_NEAR = 30000;           // 300 m: the station's own car park

static const double GATE[2] = {-2184610.6, -1278318.8};   // world, dc_work/police: the building's (28.91, 11.68)

static uintptr_t cChar, cPC, mayBePolice;       // mayBePolice(controller): the game's own function
static int oCtl = -1, oLast = -1, oPolice = -1, oParts = -1, oSlots = -1, oKey = -1, entSize = 0, oRoot = -1, oLoc = -1, oWear = -1, oItem = -1, wearSize = 0;

static bool isCell(uintptr_t door) {
    if (objName(classOf(door)) != "Base_OutDoor_C") return false;
    const int o = off(classOf(door), "DoorMesh"); const uintptr_t m = o >= 0 ? get<uintptr_t>(door + o) : 0;
    if (!m || objName(outerOf(m)) != LEAF) return false;
    double at[2]; const uintptr_t root = get<uintptr_t>(door + oRoot);
    return !root || !rd(root + oLoc, at, sizeof at) || std::fabs(at[0] - GATE[0]) > 100 || std::fabs(at[1] - GATE[1]) > 100;
}
// what he wears, by key: the body parts, then the equipment slots -- a bought costume is only in the second, the body part stays his own (28 Dec, in game)
template <class F> static void eachWorn(uintptr_t c, F f) {
    const int at[2] = {oParts + oSlots, oWear}, size[2] = {entSize, wearSize}, key[2] = {oKey, oItem};
    for (int l = 0; c && l < 2; l++) { const uintptr_t a = get<uintptr_t>(c + at[l]); const int n = get<int>(c + at[l] + 8); for (int i = 0; a && i < n && i < 32; i++) f(fname(a + (uintptr_t)i * size[l] + key[l])); }
}
static bool uniform(uintptr_t c) {              // shortcut: vanilla's two uniforms are Police_01/02, sold as Costume_Police_01/02 (their rows say Job=Police); read the row's Job if a mod adds others
    bool is = false; eachWorn(c, [&](const std::string& k) { is |= k.rfind("Police_", 0) == 0 || k.rfind("Costume_Police_", 0) == 0; }); return is;
}
static std::string worn(uintptr_t c) { std::string s; eachWorn(c, [&](const std::string& k) { s += " " + k; }); return s; }   // for the log
static bool policeCar(uintptr_t c, uintptr_t pc) {
    const uintptr_t v = get<uintptr_t>(pc + oLast), rc = get<uintptr_t>(c + oRoot), rv = v ? get<uintptr_t>(v + oRoot) : 0;
    if (!rc || !rv || !get<uintptr_t>(v + oPolice)) return false;
    double a[3], b[3];
    if (!rd(rc + oLoc, a, sizeof a) || !rd(rv + oLoc, b, sizeof b)) return false;
    const double x = a[0] - b[0], y = a[1] - b[1]; return x * x + y * y < CAR_NEAR * CAR_NEAR;
}
static bool officer(uintptr_t c) {
    if (!c || !api->is_a(classOf(c), cChar)) return false;
    const uintptr_t pc = get<uintptr_t>(c + oCtl);
    if (!pc || !api->is_a(classOf(pc), cPC) || !((bool (*)(uintptr_t))mayBePolice)(pc)) return false;
    return uniform(c) || policeCar(c, pc);
}
static int onUse(uintptr_t door, uintptr_t func, void* parms, void*) {   // host/server: 1 = the press never happened
    const int o = off(func, "Interactor");
    if (o < 0 || !isCell(door)) return 0;
    const uintptr_t who = get<uintptr_t>((uintptr_t)parms + o); const bool ok = officer(who);
    MT_LOG("police cells: %s at a cell door, wearing%s -- %s", ok ? "an officer" : "no officer", worn(who).c_str(), ok ? "it moves" : "nothing happens");
    return !ok;
}

// ---- the F prompt, on this machine ----
struct Cell { uintptr_t door; int idx; bool shown; };
static std::vector<Cell> cells, found;          // found: from the worker, taken over by pass()
static SRWLOCK lock = SRWLOCK_INIT;
static uintptr_t gsCDO, fPawn, fActive;
static volatile LONG queued = 0, known = 0;     // known: cell doors of the world we are in
static void prompt(Cell& c, bool show) {
    const int o = off(classOf(c.door), "MotorTownInteractable"); const uintptr_t use = o >= 0 ? get<uintptr_t>(c.door + o) : 0;
    if (!use) return;
    unsigned char q[16] = {0}; q[off(fActive, "bNewActive")] = show; api->process_event(use, fActive, q); c.shown = show;
}
static void pass(void*) {                       // game thread, twice a second while there are cells
    InterlockedExchange(&queued, 0);
    AcquireSRWLockExclusive(&lock); if (!found.empty()) { cells.swap(found); found.clear(); } ReleaseSRWLockExclusive(&lock);
    for (size_t i = cells.size(); i--;) if (api->object(cells[i].idx) != cells[i].door) cells.erase(cells.begin() + i);   // the world went
    InterlockedExchange(&known, (LONG)cells.size());
    if (cells.empty()) return;
    unsigned char q[32] = {0}; memcpy(q + off(fPawn, "WorldContextObject"), &cells[0].door, 8); api->process_event(gsCDO, fPawn, q);
    uintptr_t me; memcpy(&me, q + off(fPawn, "ReturnValue"), 8);
    const bool show = officer(me); int turned = 0;
    for (auto& c : cells) if (c.shown != show) { prompt(c, show); turned++; }
    if (turned) MT_LOG("police cells: F %s on %d cell door(s) here", show ? "is offered" : "is not offered", turned);
}
static void look() {                            // worker: reads only
    const int nm = api->name_index("Base_OutDoor_C");
    if (nm <= 0) return;
    std::vector<Cell> f;
    for (int i = 0, n = api->num_objects(); i < n; i++) { const uintptr_t o = api->object(i); if (o && get<int>(classOf(o) + L().obj_name) == nm && !isCDO(o) && isCell(o)) f.push_back({o, i, true}); }
    if (f.empty()) return;
    MT_LOG("police cells: %zu cell doors in this world", f.size());
    AcquireSRWLockExclusive(&lock); found.swap(f); ReleaseSRWLockExclusive(&lock);
    InterlockedExchange(&known, 1);
}

static bool ready() {
    auto cls = [](const char* n, const char* p) { return api->find_object("Class", n, p); };
    const uintptr_t cVeh = cls("MTVehicle", "/Script/MotorTown"), cCtl = cls("Pawn", "/Script/Engine"), cAct = cls("Actor", "/Script/Engine"), cSc = cls("SceneComponent", "/Script/Engine");
    const uintptr_t sEntry = api->find_object("ScriptStruct", "MTCharacterCustomizationSlotEntry", "/Script/MotorTown"), sParts = api->find_object("ScriptStruct", "MTCharacterCustomizationParts", "/Script/MotorTown");
    const uintptr_t sInv = api->find_object("ScriptStruct", "MTEquipmentInventory", "/Script/MotorTown"), sSlot = api->find_object("ScriptStruct", "MTEquipmentInventorySlot", "/Script/MotorTown");
    cChar = cls("MTCharacter", "/Script/MotorTown"); cPC = cls("MotorTownPlayerController", "/Script/MotorTown");
    if (!cVeh || !cCtl || !cAct || !cSc || !sEntry || !sParts || !sInv || !sSlot || !cChar || !cPC) return false;
    oCtl = off(cCtl, "Controller"); oLast = off(cPC, "LastVehicle"); oPolice = off(cVeh, "PoliceComponent"); oRoot = off(cAct, "RootComponent"); oLoc = off(cSc, "RelativeLocation");
    oParts = off(cChar, "Net_CustomizationParts"); oSlots = off(sParts, "Slots"); oKey = off(sEntry, "PartKey"); entSize = get<int>(sEntry + L().struct_child_props + 8);   // PropertiesSize
    const int inv = off(cChar, "Net_EquipmentInventory"), list = off(sInv, "EquipmentSlots"); oWear = inv >= 0 && list >= 0 ? inv + list : -1; oItem = off(sSlot, "ItemKey"); wearSize = get<int>(sSlot + L().struct_child_props + 8);
    const auto f = find_sig("48 89 5C 24 ?? 57 48 83 EC 30 48 8B D9 48 85 C9 0F 84 ?? ?? ?? ?? 48 8B 01 FF 90 ?? ?? 00 00 48 85 C0 0F 84 ?? ?? ?? ?? 48 8D B8 ?? ?? 00 00 48 83 3F 00 0F 84 ?? ?? ?? ?? "
                            "E8 ?? ?? ?? ?? 48 8B D0 48 8B CF E8 ?? ?? ?? ?? 84 C0 0F 84 ?? ?? ?? ?? 48 8B 3F 48 85 FF 0F 84 ?? ?? ?? ?? 80 BF ?? ?? 00 00 00 0F 84");   // exe+0x5c85690 on 0.7.21, server exe+0x563e5c0
    if (f.size() == 1) mayBePolice = f[0];
    return mayBePolice && oCtl >= 0 && oLast >= 0 && oPolice >= 0 && oRoot >= 0 && oLoc >= 0 && oParts >= 0 && oSlots >= 0 && oKey >= 0 && entSize > 0 && entSize <= 256 && oWear >= 0 && oItem >= 0 && wearSize > 0 && wearSize <= 256;
}
static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    if (!ready()) { MT_LOG("police cells: OFF -- the game changed, the cells are plain doors"); return 0; }
    static const char* use[] = {"HandleUse"};
    while (!api->watch_functions(use, 1, onUse, nullptr)) { if (api->stopping()) return 0; Sleep(2000); }
    MT_LOG("police cells: only policemen open them");
    wchar_t exe[MAX_PATH] = L""; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (wcsstr(exe, L"Server")) return 0;       // a dedicated server has no prompt to hide
    gsCDO = api->find_object("GameplayStatics", "Default__GameplayStatics", "/Script/Engine"); fPawn = api->find_object("Function", "GetPlayerPawn", "GameplayStatics");
    fActive = api->find_object("Function", "SetActive", "ActorComponent");
    if (!gsCDO || !fPawn || !fActive) { MT_LOG("police cells: the F prompt stays for everybody (a function was not found)"); return 0; }
    for (int n = 0; !api->stopping(); n++) {
        Sleep(500);
        if (!api->game_thread_ready()) continue;
        if (!known && n % 20 == 0) look();      // every 10 s until this world's doors are found, then not again
        if (known && !InterlockedCompareExchange(&queued, 1, 0) && !api->run_on_game_thread(pass, nullptr)) InterlockedExchange(&queued, 0);
    }
    return 0;
}
static void start() {                           // from boater_town.cpp's BoaterTownInit
    if (iniInt(L"boater_town.ini", L"PoliceCells", L"OfficersOnly", 1) == 0) { MT_LOG("police cells: switched off, plain doors"); return; }
    CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr));
}

// ---- offline check, no game: 0 = good ----
#ifdef POLICE_CELLS_SELFTEST
static int selfTest() {
    struct Obj { uint64_t cls; int idx, name; uint64_t outer, a, b, c, d; double loc[3]; };   // a..d: whatever the kind needs
    static Obj o[16]; static MtApi fake; static MtLayout lay; static bool role = true, gone = false; static int shown = 1, sets = 0;
    enum { CDOOR = 1, CCHAR, CPC, DOOR, OTHER, LEAFMESH, PACK, WOOD, MAN, CTL, CAR, ROOTM, ROOTC, PANEL, FUSE };
    static const char* names[] = {"", "Base_OutDoor_C", "", "", "", "", "SM_Bld_Door_04", "/Game/Models/PolygonPoliceStation/Meshes/Buildings/SM_Bld_Door_04", "SM_Bld_Door_02", "", "", "", "", "", "", ""};
    static uint64_t slots[2] = {1, 2}; static const char* keys[] = {"", "Hat_01", "Casual_03", "Police_02", "Costume_Police_01"}; static struct { uint64_t* d; int n, m; } bag; static uint64_t item[1] = {1};
    auto at = [](int i) { return (uint64_t)&o[i]; };
    memset(o, 0, sizeof o); for (int i = 0; i < 16; i++) { o[i].idx = i; o[i].name = i; }
    o[DOOR].cls = o[OTHER].cls = at(CDOOR); o[DOOR].a = at(LEAFMESH); o[LEAFMESH].outer = at(PACK); o[OTHER].a = at(WOOD); o[DOOR].b = o[OTHER].b = at(PANEL);
    o[MAN].cls = at(CCHAR); o[MAN].a = at(CTL); o[MAN].b = at(ROOTM); o[MAN].c = (uint64_t)slots; o[MAN].d = 2; o[CTL].cls = at(CPC); o[CAR].b = at(ROOTC); o[CAR].c = 77; o[ROOTC].loc[0] = 20000;
    lay.obj_class = offsetof(Obj, cls); lay.obj_index = offsetof(Obj, idx); lay.obj_name = offsetof(Obj, name); lay.obj_outer = offsetof(Obj, outer); fake.layout = &lay;
    fake.log = [](const MtApi*, const char*, ...) {}; fake.read = [](uintptr_t p, void* out, size_t n) { if (p < 0x10000) return 0; memcpy(out, (void*)p, n); return 1; };
    fake.name = [](uint32_t i, char* b, int cap) { return i < 16 ? sprintf_s(b, cap, "%s", names[i]) : 0; };
    fake.fname = [](uintptr_t p, char* b, int cap) { return sprintf_s(b, cap, "%s", keys[*(uint64_t*)p]); };
    fake.is_a = [](uintptr_t c, uintptr_t t) { return (int)(c == t); }; fake.object = [](int i) { return gone ? 0 : (uintptr_t)&o[i]; };
    fake.field_offset = [](uintptr_t, const char* n) { return !strcmp(n, "DoorMesh") ? (int)offsetof(Obj, a) : !strcmp(n, "MotorTownInteractable") ? (int)offsetof(Obj, b) : !strcmp(n, "ReturnValue") ? 8 : 0; };
    fake.process_event = [](uintptr_t, uintptr_t f, void* p) { auto q = (unsigned char*)p; if (f == 1) { shown = q[0]; sets++; } else { uint64_t m = (uint64_t)&o[MAN]; memcpy(q + 8, &m, 8); } };
    const MtApi* real = api; api = &fake;
    cChar = at(CCHAR); cPC = at(CPC); bool (*may)(uintptr_t) = [](uintptr_t) { return role; }; mayBePolice = (uintptr_t)may;
    oCtl = offsetof(Obj, a); oRoot = offsetof(Obj, b); oParts = offsetof(Obj, c); oSlots = 0; oKey = 0; entSize = 8; oLast = offsetof(Obj, d); oPolice = offsetof(Obj, c); oLoc = offsetof(Obj, loc); oWear = offsetof(Obj, loc); oItem = 0; wearSize = 8; bag = {item, 1, 1}; memcpy(o[MAN].loc, &bag, sizeof bag);   // a character's own place is never read, so his bag sits there
    fActive = 1; fPawn = 3; gsCDO = 1;
    uint64_t man = at(MAN), npc = at(CTL); auto use = [&](int door, uint64_t& who) { return onUse(at(door), at(FUSE), &who, nullptr); };
    int r = 0;
    if (!use(DOOR, man)) r = 1;                 // plain clothes, no car: refused
    if (use(OTHER, man)) r = 2;                 // any other door of the station: untouched
    o[PANEL].loc[0] = GATE[0]; o[PANEL].loc[1] = GATE[1]; if (use(DOOR, man)) r = 13;   // the corridor gate: the same leaf, a plain door
    o[PANEL].loc[0] = 0;
    slots[1] = 3; if (use(DOOR, man)) r = 3;    // the uniform
    slots[1] = 2; item[0] = 4; if (use(DOOR, man)) r = 14; item[0] = 1; slots[1] = 3;   // the bought uniform: body parts unchanged, the costume slot has it
    role = false; if (!use(DOOR, man)) r = 4;   // in uniform, but this server names its policemen and he is not one
    role = true; slots[1] = 2; o[CTL].d = at(CAR); if (use(DOOR, man)) r = 5;   // came in a police car, 200 m off
    o[ROOTC].loc[0] = 40000; if (!use(DOOR, man)) r = 6;   // the car is 400 m away
    o[ROOTC].loc[0] = 0; o[CAR].c = 0; if (!use(DOOR, man)) r = 7;   // an ordinary car
    if (!use(DOOR, npc)) r = 8;                 // no character
    fake.name_index = [](const char*) { return (int)CDOOR; }; fake.num_objects = [] { return 16; }; lay.obj_flags = offsetof(Obj, idx);
    look(); if (found.size() != 1 || !known) r = 12;   // the barred door of the two
    pass(nullptr); pass(nullptr); if (shown || sets != 1 || cells.size() != 1) r = 9;   // hidden once
    slots[1] = 3; pass(nullptr); if (!shown || sets != 2) r = 10;   // uniform on: back as it was
    gone = true; pass(nullptr); if (!cells.empty() || known) r = 11;   // the world went: look again
    api = real; return r;
}
#endif
}  // namespace policecells
