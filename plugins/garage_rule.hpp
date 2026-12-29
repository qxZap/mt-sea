// garage_rule.hpp -- who may use which garage (28 Dec 2026, user: plane repairs are for planes alone, boat repairs for boats alone,
// car garages for everything that is neither). Included by boater_town.cpp and heli_garage.hpp; the first DLL in the process runs it.
//
// The kinds are the tags already in the data: a vehicle row's GarageGameplayTagQuery and a garage's GameplayTags, of which only
// Vehicle.Boat.* and Vehicle.Aircraft.* count here. Tags that cannot be read = none = a car / a car garage, so nothing vanilla is refused.
//  - Tow to Garage: one more question at the end of the game's own loop (it reads an empty query as "any garage").
//  - Driving in: the garage opens when the vehicle overlaps its InteractionCube, judged on this machine. While the local player sits in
//    a vehicle of the wrong kind, that cube's collision is off, here only. Out of the vehicle, another world, no controller: back on.
//  - Calling a vehicle up at a garage (its list, or Change Vehicle inside): every such request is the player controller's
//    ServerChangeVehicle; one for a vehicle of the wrong kind is not sent, and the player is told why. Parking spaces are not judged.
#pragma once
#include <initializer_list>
#include "../include/mt_plugin.hpp"

namespace garagerule {
using namespace mt;
typedef std::vector<std::string> Tags;

static int oQuery = -1, oTags = -1;     // vehicle -> its row's garage query; garage -> GameplayTags
static uintptr_t gameTest = 0;          // the game's own last test (garage, 0)

static Tags readTags(uintptr_t arr) {   // TArray<FGameplayTag>, only the kinds this rule knows
    Tags t;
    const uintptr_t d = get<uintptr_t>(arr); const int n = get<int>(arr + 8);
    if (!d || n < 1 || n > 64) return t;
    for (int i = 0; i < n; i++) {
        std::string s = fname(d + 8ull * i);
        if (s.rfind("Vehicle.Boat.", 0) == 0 || s.rfind("Vehicle.Aircraft.", 0) == 0) t.push_back(s);
    }
    return t;
}
static bool allowed(const Tags& vehicle, const Tags& garage) {
    if (vehicle.empty() || garage.empty()) return vehicle.empty() && garage.empty();
    for (auto& v : vehicle) for (auto& g : garage) if (v == g) return true;
    return false;
}
static bool allowed(uintptr_t garage, uintptr_t vehicle) { return allowed(readTags(vehicle + oQuery + 8), readTags(garage + oTags)); }   // +8: the query's TagDictionary

// ---- Tow to Garage ----
static bool towOk(uintptr_t garage, uintptr_t vehicle) { return allowed(garage, vehicle) && ((unsigned char (*)(uintptr_t, uintptr_t))gameTest)(garage, 0); }
static unsigned char* stub(uintptr_t site, uintptr_t ask, int oVeh) {   // for: xor edx,edx; mov rcx,rdi; call test; test al,al (12 bytes; rdi = garage, rbx = who asks)
    unsigned char* s = (unsigned char*)VirtualAlloc(nullptr, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!s) return nullptr;
    unsigned char* q = s;
    auto put = [&](std::initializer_list<int> b) { for (int x : b) *q++ = (unsigned char)x; };
    auto put64 = [&](uint64_t v) { memcpy(q, &v, 8); q += 8; };
    put({0x48, 0x8B, 0x93}); memcpy(q, &oVeh, 4); q += 4;                             // mov rdx, [rbx+vehicle]
    put({0x48, 0x89, 0xF9, 0x48, 0xB8}); put64(ask); put({0xFF, 0xD0, 0x84, 0xC0});   // mov rcx, rdi; mov rax, towOk; call rax; test al, al
    put({0xFF, 0x25, 0, 0, 0, 0}); put64(site + 12);                                  // jmp back (keeps the flags)
    FlushInstructionCache(GetCurrentProcess(), s, (SIZE_T)(q - s));
    return s;
}
static void jump(unsigned char p[12], const unsigned char* to) { p[0] = 0x48; p[1] = 0xB8; memcpy(p + 2, &to, 8); p[10] = 0xFF; p[11] = 0xE0; }   // mov rax, to; jmp rax
static bool patchTow() {   // exe+0x60a363f on 0.7.21; its code also names both offsets
    auto f = find_sig("48 8B 8B ?? ?? 00 00 48 8D 97 ?? ?? 00 00 48 81 C1 ?? ?? 00 00 E8 ?? ?? ?? ?? 84 C0 0F 84 ?? ?? ?? ?? 33 D2 48 8B CF E8 ?? ?? ?? ?? 84 C0 0F 84");
    if (f.size() != 1) return false;
    const uintptr_t site = f[0] + 34; int oVeh, rel;
    memcpy(&oVeh, (void*)(f[0] + 3), 4); memcpy(&oTags, (void*)(f[0] + 10), 4); memcpy(&oQuery, (void*)(f[0] + 17), 4); memcpy(&rel, (void*)(site + 6), 4);
    gameTest = site + 10 + rel;
    unsigned char* s = stub(site, (uintptr_t)(bool (*)(uintptr_t, uintptr_t))&towOk, oVeh);
    if (!s) return false;
    unsigned char p[12]; jump(p, s);
    return api->patch_bytes(site, p, sizeof p) != 0;
}

// ---- driving in ----
struct Off { uintptr_t cube; int idx; unsigned char was; };
static std::vector<Off> offs;           // the cubes switched off on this machine right now
static uintptr_t fSet, fGet;
static void setCollision(uintptr_t c, unsigned char v) { unsigned char q[16] = {0}; q[off(fSet, "NewType")] = v; api->process_event(c, fSet, q); }
// vehicle = the one the local player sits in, 0 = none. Everything switched off is looked at again each time, so whatever ended the ride,
// the next pass turns it back on; a cube that went with its world is only forgotten.
static void shut(uintptr_t vehicle, const std::vector<uintptr_t>& garages) {
    std::vector<uintptr_t> wrong;
    if (vehicle) for (uintptr_t g : garages) {
        if (allowed(g, vehicle)) continue;
        const int o = off(classOf(g), "InteractionCube");
        static bool told = false;
        if (o < 0 && !told) { told = true; MT_LOG("garage rule: a garage without an InteractionCube -- driving in is not judged there"); }
        if (uintptr_t c = o >= 0 ? get<uintptr_t>(g + o) : 0) wrong.push_back(c);
    }
    auto isWrong = [&](uintptr_t c) { for (uintptr_t w : wrong) if (w == c) return true; return false; };
    for (size_t i = 0; i < offs.size();) {
        const Off f = offs[i];
        const bool live = api->object(f.idx) == f.cube;
        if (live && isWrong(f.cube)) { i++; continue; }
        if (live) setCollision(f.cube, f.was);
        offs.erase(offs.begin() + i);
    }
    const size_t before = offs.size();
    for (uintptr_t c : wrong) {
        bool have = false; for (auto& f : offs) have |= f.cube == c;
        if (have) continue;
        unsigned char q[16] = {0}; api->process_event(c, fGet, q);
        const unsigned char was = q[off(fGet, "ReturnValue")];
        if (!was) continue;             // off already, not by us
        offs.push_back({c, get<int>(c + L().obj_index, -1), was});
        setCollision(c, 0);
    }
    if (offs.size() != before) MT_LOG("garage rule: %zu garage(s) closed to the vehicle you sit in", offs.size());
}

static uintptr_t engine, cVeh, cGarage, cChar, fAll, gsCDO;
// ---- calling a vehicle up ----
static uintptr_t cList, cInside, cTable, sRow, fVisible, fSysMsg, fToText, textCDO, askedBy;
static int oList = -1, oSpace = -1, oInside = -1, oRowTags = -1, oRows = -1, oStruct = -1, oParams = -1, oKey = -1, oAt = -1, oRel = -1, oRoot = -1;

// The row's garage tags. False = no such row or table: then nothing is refused.
static bool rowTags(uint64_t key, Tags& t) {
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        const uintptr_t o = api->object(i);
        if (!o || isCDO(o) || !api->is_a(classOf(o), cTable) || get<uintptr_t>(o + oStruct) != sRow || fname(o + L().obj_name) != "Vehicles") continue;
        const uintptr_t data = get<uintptr_t>(o + oRows); const int num = get<int>(o + oRows + 8), bits = get<int>(o + oRows + 16 + 28);
        const uintptr_t used = bits <= 128 ? o + oRows + 16 : get<uintptr_t>(o + oRows + 32);   // a freed slot keeps its old bytes
        for (int j = 0; data && used && j < num && j < 100000; j++) {
            if (!(get<uint32_t>(used + 4ull * (j / 32)) >> (j % 32) & 1) || get<uint64_t>(data + 24ull * j) != key) continue;
            if (const uintptr_t row = get<uintptr_t>(data + 24ull * j + 8)) { t = readTags(row + oRowTags + 8); return true; }
        }
    }
    return false;
}
static bool shown(uintptr_t widget) { alignas(8) unsigned char q[16] = {0}; api->process_event(widget, fVisible, q); return q[off(fVisible, "ReturnValue")] != 0; }
// The garage a request is for: the one whose list or menu is open here; on a server (no menus) the one it asks to stand in.
static uintptr_t garageAsked(const double at[3]) {
    uintptr_t byPlace = 0;
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        const uintptr_t o = api->object(i);
        if (!o || isCDO(o)) continue;
        const uintptr_t c = classOf(o);
        const bool list = cList && api->is_a(c, cList);
        if (list || (cInside && api->is_a(c, cInside))) {
            const uintptr_t g = get<uintptr_t>(o + (list ? oList : oInside));
            if (!g && !(list && get<uintptr_t>(o + oSpace))) continue;
            if (shown(o)) return g;      // a parking space's list: 0, not judged
        } else if (api->is_a(c, cGarage)) {
            const uintptr_t root = get<uintptr_t>(o + oRoot);
            const double x = root ? get<double>(root + oRel) - at[0] : 1e9, y = root ? get<double>(root + oRel + 8) - at[1] : 1e9;
            if (x * x + y * y < 300.0 * 300.0) byPlace = o;
        }
    }
    return byPlace;
}
static const wchar_t* refusal(const Tags& v) {
    return v.empty() ? L"This garage is not for cars and trucks" : v[0].rfind("Vehicle.Boat.", 0) == 0 ? L"Boats can only be called up at a boat garage that fits them"
         : L"Aircraft can only be called up at their own garage";
}
static const wchar_t* sayWhat;
static void say(void*) {   // from the queue: never inside the watched call
    if (!sayWhat || !fSysMsg || !fToText || !textCDO || !api->is_a(classOf(askedBy), api->find_object("Class", "PlayerController", "/Script/Engine"))) return;
    alignas(16) unsigned char a[0x40] = {0}, b[0x40] = {0};
    struct { const wchar_t* d; int n, m; } in = {sayWhat, (int)wcslen(sayWhat) + 1, (int)wcslen(sayWhat) + 1};
    memcpy(a + off(fToText, "InString"), &in, sizeof in); api->process_event(textCDO, fToText, a);
    memcpy(b + off(fSysMsg, "Message"), a + off(fToText, "ReturnValue"), 16); api->process_event(askedBy, fSysMsg, b);   // FText, 16 bytes
}
static int onCallUp(uintptr_t pc, uintptr_t, void* parms, void*) {   // non-zero = the request is not sent
    const uintptr_t p = (uintptr_t)parms + oParams;
    double at[3]; memcpy(at, (void*)(p + oAt), sizeof at);
    const uintptr_t g = garageAsked(at);
    Tags v;
    if (!g || !rowTags(get<uint64_t>(p + oKey), v)) return 0;
    const bool ok = allowed(v, readTags(g + oTags));
    MT_LOG("garage rule: %s called up at a garage: %s", fname(p + oKey).c_str(), ok ? "its own kind" : "REFUSED, not its kind");
    if (ok) return 0;
    askedBy = pc; sayWhat = refusal(v); api->run_on_game_thread(say, nullptr);
    return 1;
}
static void callUp() {
    auto cls = [](const char* n, const char* p) { return api->find_object("Class", n, p); };
    const char* mt_ = "/Script/MotorTown";
    cList = cls("ParkingSpaceSummonWidget", mt_); cInside = cls("GarageWidget", mt_); cTable = cls("DataTable", "/Script/Engine");
    sRow = api->find_object("ScriptStruct", "VehicleRow", mt_);
    const uintptr_t st = api->find_object("ScriptStruct", "MTVehicleSpawnParams", mt_), fn = api->find_object("Function", "ServerChangeVehicle", "MotorTownPlayerController"),
                    cActor = cls("Actor", "/Script/Engine"), cScene = cls("SceneComponent", "/Script/Engine");
    fVisible = api->find_object("Function", "IsVisible", "Widget"); fSysMsg = api->find_object("Function", "ClientShowSystemMessage", "MotorTownPlayerController");
    fToText = api->find_object("Function", "Conv_StringToText", "KismetTextLibrary"); textCDO = api->find_object("KismetTextLibrary", "Default__KismetTextLibrary", "/Script/Engine");
    if (cList) { oList = off(cList, "Garage"); oSpace = off(cList, "ParkingSpace"); }
    if (cInside) oInside = off(cInside, "GarageActor");
    if (cTable) { oStruct = off(cTable, "RowStruct"); oRows = oStruct + 8; }   // UDataTable: RowStruct, then RowMap
    if (sRow) oRowTags = off(sRow, "GarageGameplayTagQuery");
    if (st) { oKey = off(st, "VehicleKey"); oAt = off(st, "AbsoluteLocation"); }
    if (fn) oParams = off(fn, "SpawnParams");
    if (cActor) oRoot = off(cActor, "RootComponent");
    if (cScene) oRel = off(cScene, "RelativeLocation");
    static const char* const names[] = {"ServerChangeVehicle"};
    const bool found = cList && cInside && fVisible && oList >= 0 && oSpace >= 0 && oInside >= 0 && oStruct >= 0 && oRowTags >= 0 && oKey >= 0 && oAt >= 0 && oParams >= 0 && oRoot >= 0 && oRel >= 0;
    if (!found || !api->watch_functions(names, 1, onCallUp, nullptr)) MT_LOG("garage rule: calling a vehicle up is NOT judged -- a class or field was not found");
    else MT_LOG("garage rule: calling a vehicle up at a garage is judged too");
}

static int oGI = -1, oLP = -1, oPC = -1, oPawn = -1, oSeat = -1;
static volatile LONG queued = 0;
static void pass(void*) {   // game thread, twice a second
    InterlockedExchange(&queued, 0);
    const uintptr_t gi = get<uintptr_t>(engine + oGI), players = gi ? get<uintptr_t>(gi + oLP) : 0;
    const uintptr_t lp = players && get<int>(gi + oLP + 8) > 0 ? get<uintptr_t>(players) : 0;   // a dedicated server has none
    const uintptr_t pc = lp ? get<uintptr_t>(lp + oPC) : 0, pawn = pc ? get<uintptr_t>(pc + oPawn) : 0;
    uintptr_t v = 0;
    if (pawn && api->is_a(classOf(pawn), cVeh)) v = pawn;
    else if (pawn && api->is_a(classOf(pawn), cChar)) {
        const uintptr_t seat = get<uintptr_t>(pawn + oSeat), o = seat ? outerOf(seat) : 0;
        if (o && api->is_a(classOf(o), cVeh)) v = o;
    }
    std::vector<uintptr_t> garages;
    if (v) {
        static unsigned char q[0x40];   // kept: the engine empties the array it is given and uses its memory again
        memcpy(q + off(fAll, "WorldContextObject"), &pc, 8); memcpy(q + off(fAll, "ActorClass"), &cGarage, 8);
        api->process_event(gsCDO, fAll, q);
        uintptr_t d; int n; const int o = off(fAll, "OutActors"); memcpy(&d, q + o, 8); memcpy(&n, q + o + 8, 4);
        for (int i = 0; d && i < n && i < 4096; i++) if (uintptr_t g = get<uintptr_t>(d + 8ull * i)) garages.push_back(g);
    }
    if (v || !offs.empty()) shut(v, garages);
}
static DWORD WINAPI driveIn(LPVOID) {
    auto cls = [](const char* n, const char* p) { return api->find_object("Class", n, p); };
    const uintptr_t cEng = cls("GameEngine", "/Script/Engine"), cGI = cls("GameInstance", "/Script/Engine"), cPl = cls("Player", "/Script/Engine"), cCtl = cls("Controller", "/Script/Engine");
    cVeh = cls("MTVehicle", "/Script/MotorTown"); cGarage = cls("MTGarageActor", "/Script/MotorTown"); cChar = cls("MTCharacter", "/Script/MotorTown");
    if (cGarage) callUp();
    fSet = api->find_object("Function", "SetCollisionEnabled", "PrimitiveComponent"); fGet = api->find_object("Function", "GetCollisionEnabled", "PrimitiveComponent");
    fAll = api->find_object("Function", "GetAllActorsOfClass", "GameplayStatics"); gsCDO = api->find_object("GameplayStatics", "Default__GameplayStatics", "/Script/Engine");
    if (cEng) { oGI = off(cEng, "GameInstance"); for (int i = 0, n = api->num_objects(); i < n && !engine; i++) { const uintptr_t o = api->object(i); if (o && !isCDO(o) && api->is_a(classOf(o), cEng)) engine = o; } }
    if (cGI) oLP = off(cGI, "LocalPlayers");
    if (cPl) oPC = off(cPl, "PlayerController");
    if (cCtl) oPawn = off(cCtl, "Pawn");
    if (cChar) oSeat = off(cChar, "Net_Seat");
    if (!engine || !cVeh || !cGarage || !fSet || !fGet || !fAll || !gsCDO || oGI < 0 || oLP < 0 || oPC < 0 || oPawn < 0 || oSeat < 0) { MT_LOG("garage rule: a class or field was not found -- towing is judged, driving in is not"); return 0; }
    while (!api->stopping()) {
        Sleep(500);
        if (api->game_thread_ready() && !InterlockedCompareExchange(&queued, 1, 0) && !api->run_on_game_thread(pass, nullptr)) InterlockedExchange(&queued, 0);
    }
    return 0;
}

// True = the rule holds in this process, by this DLL or another. After wait_engine, any thread.
static bool install() {
    wchar_t n[64]; swprintf_s(n, L"Local\\BT_GarageRule_%lu", GetCurrentProcessId());
    const HANDLE lock = CreateMutexW(nullptr, FALSE, n);
    if (!lock) return false;
    WaitForSingleObject(lock, INFINITE);
    wcscat_s(n, L"_on");
    const HANDLE on = OpenEventW(SYNCHRONIZE, FALSE, n);
    bool ok = on != nullptr;
    if (on) { CloseHandle(on); MT_LOG("garage rule: another plugin runs it"); }
    else if ((ok = patchTow())) {
        CreateEventW(nullptr, TRUE, TRUE, n);   // kept open for the session: the sign for the other plugin
        CloseHandle(CreateThread(nullptr, 0, driveIn, nullptr, 0, nullptr));
        MT_LOG("garage rule: planes, helicopters and boats to their own garages, everything else to the others");
    } else MT_LOG("garage rule: OFF -- the game's code moved, or an older aircraft plugin patched it first");
    ReleaseMutex(lock); CloseHandle(lock);
    return ok;
}

// ---- offline check, no game: 0 = good ----
#if defined(GARAGE_RULE_SELFTEST) || defined(HELI_SELFTEST)
static int selfTest() {
    const Tags car, plane{"Vehicle.Aircraft.Plane"}, heli{"Vehicle.Aircraft.Heli"}, little{"Vehicle.Boat.Small"}, big{"Vehicle.Boat.Large"}, dock{"Vehicle.Boat.Medium", "Vehicle.Boat.Large"};
    if (!allowed(car, car) || !allowed(plane, plane) || !allowed(heli, heli) || !allowed(big, dock)) return 1;
    if (allowed(car, plane) || allowed(car, heli) || allowed(car, dock) || allowed(plane, car) || allowed(plane, heli) || allowed(heli, plane) || allowed(big, car) || allowed(little, dock) || allowed(big, plane)) return 2;
    // the 12 patched bytes run for real on a copy of the game's code
    const unsigned char game[] = {0x57, 0x53, 0x48, 0x83, 0xEC, 0x28, 0x48, 0x89, 0xCF, 0x48, 0x89, 0xD3,   // push rdi, rbx; sub rsp, 28h; mov rdi, rcx (garage); mov rbx, rdx (asker)
        0x33, 0xD2, 0x48, 0x8B, 0xCF, 0xE8, 0, 0, 0, 0, 0x84, 0xC0, 0x74, 0x07, 0xB8, 1, 0, 0, 0, 0xEB, 0x02, 0x31, 0xC0, 0x48, 0x83, 0xC4, 0x28, 0x5B, 0x5F, 0xC3};
    unsigned char* code = (unsigned char*)VirtualAlloc(nullptr, 256, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    memcpy(code, game, sizeof game);
    bool (*ask)(uintptr_t, uintptr_t) = [](uintptr_t g, uintptr_t v) { return g == v; };
    jump(code + 12, stub((uintptr_t)code + 12, (uintptr_t)ask, 0x328));
    static unsigned char who[0x400]; const uintptr_t seven = 7; memcpy(who + 0x328, &seven, 8);
    auto fn = (int (*)(uintptr_t, void*))code;
    if (fn(7, who) != 1 || fn(8, who) != 0) return 3;
    // closing and opening again, on pretend objects: 0 = car garage, 1 = boat garage; a cube is its index, its state in col[]
    static MtApi fake; static MtLayout lay; const MtApi* real = api;
    struct Obj { uintptr_t cls; int idx; int pad; uintptr_t cube, tags; int n, max; uintptr_t qv, qd; int qn, qm; };
    static Obj o[6]; static uint64_t boatTag = 1; static unsigned char col[6]; static bool gone;
    memset(o, 0, sizeof o); col[2] = col[3] = 1; gone = false;
    for (int i = 0; i < 6; i++) o[i].idx = i;
    lay.obj_class = 0; lay.obj_index = 8; fake.layout = &lay;
    fake.log = [](const MtApi*, const char*, ...) {};
    fake.fname = [](uintptr_t at, char* b, int cap) { return at < 0x10000 ? 0 : *(uint64_t*)at == 1 ? sprintf_s(b, cap, "Vehicle.Boat.Large") : sprintf_s(b, cap, "Vehicle.MineTruck"); };
    fake.object = [](int i) { return gone ? 0 : (uintptr_t)&o[i]; };
    fake.field_offset = [](uintptr_t, const char* n) { return !strcmp(n, "InteractionCube") ? (int)offsetof(Obj, cube) : 0; };
    fake.process_event = [](uintptr_t c, uintptr_t f, void* p) { unsigned char& k = col[(Obj*)c - o]; if (f == 1) k = *(unsigned char*)p; else *(unsigned char*)p = k; };
    api = &fake; fSet = 1; fGet = 2; oTags = offsetof(Obj, tags); oQuery = offsetof(Obj, qv);
    o[0].cube = (uintptr_t)&o[2]; o[1].cube = (uintptr_t)&o[3]; o[1].tags = (uintptr_t)&boatTag; o[1].n = 1;
    const std::vector<uintptr_t> gs{(uintptr_t)&o[0], (uintptr_t)&o[1]}; const uintptr_t carV = (uintptr_t)&o[4], boatV = (uintptr_t)&o[5];
    static uint64_t mine = 2; o[4].qd = (uintptr_t)&mine; o[4].qn = 1;   // a car with a tag of its own (vanilla's mine truck) is a car
    o[5].qd = (uintptr_t)&boatTag; o[5].qn = 1;
    auto is = [&](int a, int b) { return col[2] == a && col[3] == b; };
    int r = 0;
    shut(carV, gs); if (!is(1, 0)) r = 4;
    shut(carV, gs); if (!is(1, 0) || offs.size() != 1) r = 5;
    shut(boatV, gs); if (!is(0, 1)) r = 6;              // straight from the car into a boat
    shut(0, {}); if (!is(1, 1) || !offs.empty()) r = 7;   // out of it
    o[4].qd = 16; shut(carV, gs); if (!is(1, 0)) r = 8;   // unreadable tags = a car
    gone = true; shut(0, {}); if (!offs.empty() || col[3] != 0) r = 9;   // the world went: forgotten, not written to
    // calling up: 0 / 1 = the garages, 2 = the open list, 3 = the table; its rows: key 7 = the boat, key 8 = the car
    gone = false; memset(o, 0, sizeof o);
    static struct { unsigned char row[64]; } boatRow, carRow; static struct { uint64_t key; uintptr_t row; int h[2]; } map[2]; static unsigned char slab[4][256]; static bool open;
    memset(slab, 0, sizeof slab); memset(&boatRow, 0, sizeof boatRow); memset(&carRow, 0, sizeof carRow);
    auto put = [](void* d, size_t at, auto v) { memcpy((char*)d + at, &v, sizeof v); };
    for (int i = 0; i < 4; i++) { put(slab[i], 0, (uintptr_t)(100 + i)); put(slab[i], 24, i == 3 ? 3ull : 9ull); }
    put(&boatRow, 8 + 8, (uintptr_t)&boatTag); put(&boatRow, 8 + 16, 1); map[0] = {7, (uintptr_t)&boatRow, {}}; map[1] = {8, (uintptr_t)&carRow, {}};
    put(slab[1], 200, (uintptr_t)&boatTag); put(slab[1], 208, 1);                                 // garage 1 = boats
    put(slab[3], 40, (uintptr_t)55); put(slab[3], 48, (uintptr_t)map); put(slab[3], 56, 2); put(slab[3], 64, 3u); put(slab[3], 92, 128);
    lay.obj_name = 24; lay.obj_flags = 16;
    fake.num_objects = [] { return 4; }; fake.object = [](int i) { return (uintptr_t)slab[i]; };
    fake.is_a = [](uintptr_t c, uintptr_t w) { return c == w || (c == 100 && w == 101) ? 1 : 0; };   // both garages are 101
    fake.fname = [](uintptr_t at, char* b, int cap) { const uint64_t v = *(uint64_t*)at; return sprintf_s(b, cap, v == 1 ? "Vehicle.Boat.Large" : v == 3 ? "Vehicles" : "x"); };
    fake.field_offset = [](uintptr_t, const char*) { return 0; };
    fake.process_event = [](uintptr_t, uintptr_t, void* p) { *(unsigned char*)p = open; };
    fake.run_on_game_thread = [](void (*)(void*), void*) { return 1; };
    cGarage = 101; cList = 102; cInside = 999; cTable = 103; sRow = 55; oList = 100; oSpace = 108; oInside = 100; oStruct = 40; oRows = 48; oRowTags = 8; oTags = 200; oKey = 0; oAt = 8; oParams = 0; oRoot = 120; oRel = 0; fVisible = 1;
    static double here[2][3] = {{0, 0, 0}, {5000, 0, 0}}; put(slab[0], 120, (uintptr_t)here[0]); put(slab[1], 120, (uintptr_t)here[1]);
    struct { uint64_t key; double at[3]; } ask1{};
    auto refused = [&](uint64_t key, int garage, bool space, bool isOpen, double x) {
        put(slab[2], 100, garage < 0 ? (uintptr_t)0 : (uintptr_t)slab[garage]); put(slab[2], 108, space ? (uintptr_t)1 : (uintptr_t)0); open = isOpen;
        ask1.key = key; ask1.at[0] = x; return onCallUp(0, 0, &ask1, nullptr) != 0; };
    if (!r && (!refused(7, 0, false, true, 9e5) || refused(7, 1, false, true, 9e5) || refused(8, 0, false, true, 9e5) || !refused(8, 1, false, true, 9e5))) r = 10;   // the open list's garage
    if (!r && (refused(7, -1, true, true, 0) || refused(99, 0, false, true, 0))) r = 11;             // a parking space beside a garage; a key without a row
    if (!r && (!refused(7, 1, false, false, 0) || refused(7, 0, false, false, 5000) || refused(7, 0, false, false, 2000))) r = 12;   // the list is closed: the place decides
    cGarage = cList = cInside = cTable = sRow = fVisible = 0; sayWhat = nullptr;
    offs.clear(); api = real; oTags = oQuery = oList = oSpace = oInside = oStruct = oRows = oRowTags = oKey = oAt = oParams = oRoot = oRel = -1; fSet = fGet = 0;
    return r;
}
#endif
}  // namespace garagerule
