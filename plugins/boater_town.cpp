// BoaterTown -- places Boater Town's delivery points (and pontoons out at sea) when a world loads, as
// plugins\mt_plugin_BoaterTown.dll.
//
// 2026-11-11: Boater Town: Beyond the Waves is its own pak, but delivery points only persist in the island's
// persistent level, which the pak cannot touch. The game itself spawns delivery points at runtime (depots,
// construction sites, road events), and saves key them by DeliveryPointGuid as a string, so a point spawned
// here with a fixed GUID behaves like one of those. Data: plugins\boatertown_points.ini, written from Arini's
// manifest by tools\boatertown_points.py.
//   points   server/single-player only (they replicate to clients), never twice: a point whose GUID already
//            exists in the world is skipped. Name: PointName.FullStringOverride + MissionPointName.
//   props    static meshes with collision (the pontoon of a point in open sea, where no low world cell exists),
//            on every machine: StaticMeshActors don't replicate.
//   garages  MTGarageActor zones on the water (the user: "a persistent repair shop around that area, where I can
//            change things about the boat"): [Garages] Count, [G<n>] X Y Z Yaw, ExtX ExtY ExtZ (half size, cm), Flags
//            (EMTGarageFlags: 1 large vehicles, 2 wheel specialist -- the propellers are wheels), Sizes (24 Dec 2026: the boat
//            sizes it takes, Small,Medium,Large by default -> GameplayTags Vehicle.Boat.<Size>, matched by the boat rows'
//            GarageGameplayTagQuery in Tow to Garage; "none" = no boat). Every machine.
// Settings: plugins\boater_town.ini, [General] Disabled.
// shortcut: spawns once per world, after the game state appears; if a point's saved state doesn't come back
// (restore ran before the spawn), spawn earlier or re-apply it.

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include "../include/mt_plugin.hpp"
#include "soft_load.hpp"
#include "nan_guard.hpp"
#include "garage_rule.hpp"
#include "police_cells.hpp"
#include "shop_light.hpp"
#include "police_bar.hpp"

using namespace mt;

// 30 Nov 2026: part of mt_plugin_BoaterTown.dll with the Sea and Water Physics halves (sea.cpp starts it); its own
// namespace, so its Vec and helpers stay its own.
namespace boatertown {

static const wchar_t* INI = L"boater_town.ini";
static uintptr_t fExec;
static const wchar_t* TREE_DISTANCE = L"50000,80000,0,0,300000";   // [Streaming] TreeDistance, see treeEnd
struct FStr { const wchar_t* data; int num, max; };
struct Vec { double x, y, z; };   // FVector: three doubles in UE5
static FStr str(const wchar_t* s) { int n = (int)wcslen(s) + 1; return {s, n, n}; }

static uintptr_t cBox, fCompsByClass, cPrimComp, fWorldScale, cGarage, fBoxExtent, cGS, cDP, cSMA, fBegin, fFinish, fAuth, fSetMesh, fToText, textCDO, gameplayCDO, systemCDO, fPath, fRef, fLoad;
static uintptr_t fCollision;   // PrimitiveComponent::SetCollisionEnabled
static uintptr_t fToName, fAddTag, stringCDO, tagLibCDO;   // Conv_StringToName, BlueprintGameplayTagLibrary::AddGameplayTag
static int oGTags = -1;      // MTGarageActor.GameplayTags (FGameplayTagContainer)
static int oCollType = -1;    // its ECollisionEnabled parameter
static uintptr_t cVeh;   // the vehicle class, for the cargo deck scan
static int oFlags = -1, oSizeBox = -1, oGuid = -1, oPointName = -1, oMission = -1, oSMC = -1, pTextIn = -1, pTextRet = -1;
static int oZoneVolume = -1, oMaxStorage = -1, oMaxDeliveries = -1, oMaxPassive = -1, oMaxReceive = -1;
static int oDemOff = -1, oSupOff = -1;
static volatile LONG queued;
static uintptr_t worldGS;  // the game state the current world's spawn was done for

static std::wstring data(const wchar_t* sec, const wchar_t* key) {
    wchar_t b[512] = {0};
    GetPrivateProfileStringW(sec, key, L"", b, 512, (gameDir() + L"plugins\\boatertown_points.ini").c_str());
    return b;
}
static double num(const wchar_t* sec, const wchar_t* key) { return _wtof(data(sec, key).c_str()); }

static uintptr_t loadAsset(const wchar_t* path) {
    if (softload::gone(path)) return 0;
    unsigned char a[0x80] = {0}, b[0x80] = {0}, c[0x80] = {0};
    FStr s = str(path);
    int in = off(fRef, "SoftObjectPath"), load = off(fLoad, "Asset"), got = off(fLoad, "ReturnValue");
    memcpy(a + off(fPath, "PathString"), &s, sizeof s);
    api->process_event(systemCDO, fPath, a);
    memcpy(b + in, a + off(fPath, "ReturnValue"), off(fRef, "ReturnValue") - in);
    api->process_event(systemCDO, fRef, b);
    memcpy(c + load, b + off(fRef, "ReturnValue"), got - load);
    api->process_event(systemCDO, fLoad, c);
    uintptr_t out = 0;
    memcpy(&out, c + got, 8);
    return rooted(out);
}

// FTransform (doubles): Rotation quat at 0, Translation at 32, Scale3D at 64; 96 bytes
static void transform(unsigned char* t, double x, double y, double z, double yawDeg) {
    double h = yawDeg * 3.14159265358979 / 360, q[4] = {0, 0, sin(h), cos(h)}, at[3] = {x, y, z}, one[3] = {1, 1, 1};
    memcpy(t, q, 32); memcpy(t + 32, at, 24); memcpy(t + 64, one, 24);
}

static bool parseGuid(const std::wstring& s, uint32_t g[4]) {
    if (s.size() != 32) return false;
    for (int i = 0; i < 4; i++) g[i] = (uint32_t)wcstoul(s.substr(i * 8, 8).c_str(), nullptr, 16);
    return true;
}

static uintptr_t spawnDeferred(uintptr_t ctx, uintptr_t cls, const unsigned char* t) {
    alignas(16) unsigned char p[0xA0] = {0};
    memcpy(p, &ctx, 8); memcpy(p + 8, &cls, 8); memcpy(p + 16, t, 96);
    p[112] = 1;  // ESpawnActorCollisionHandlingMethod::AlwaysSpawn
    api->process_event(gameplayCDO, fBegin, p);
    uintptr_t a = 0; memcpy(&a, p + 136, 8);
    return a;
}
static void finish(uintptr_t actor, const unsigned char* t) {
    alignas(16) unsigned char p[0x80] = {0};
    memcpy(p, &actor, 8); memcpy(p + 16, t, 96);
    api->process_event(gameplayCDO, fFinish, p);
}

static void setText(uintptr_t at, const std::wstring& s) {  // an FText made by Conv_StringToText, moved in (its one reference)
    unsigned char p[0x40] = {0};
    FStr fs = str(s.c_str());
    memcpy(p + pTextIn, &fs, sizeof fs);
    api->process_event(textCDO, fToText, p);
    wr(at, p + pTextRet, 16);
}

// 24 Dec 2026: a garage's GameplayTags, one AddGameplayTag per size. The container goes through the call by reference
// and comes back in parms, so every array in it is the engine's own allocation (nothing of ours lands in it).
// Unregistered tags are fine: MT ships ClearInvalidTags=False and a query compares tag names.
static int tagGarage(uintptr_t a, const wchar_t* sec) {
    if (oGTags < 0 || !fToName || !fAddTag || !stringCDO || !tagLibCDO) return -1;
    std::wstring list = data(sec, L"Sizes");
    if (list.empty()) list = L"Small,Medium,Large";
    int n = 0, pIn = off(fToName, "InString"), pRet = off(fToName, "ReturnValue"), pC = off(fAddTag, "TagContainer"), pT = off(fAddTag, "Tag");
    std::wstring cur;
    for (wchar_t c : list + L",") {
        if (c != L',' && c != L' ') { cur += c; continue; }
        if (!cur.empty() && _wcsicmp(cur.c_str(), L"none") != 0) {
            std::wstring tag = L"Vehicle.Boat." + cur;
            unsigned char pn[0x20] = {0};
            FStr fs = str(tag.c_str());
            memcpy(pn + pIn, &fs, sizeof fs);
            api->process_event(stringCDO, fToName, pn);
            alignas(8) unsigned char pa[0x40] = {0};
            memcpy(pa + pC, (void*)(a + oGTags), 32);
            memcpy(pa + pT, pn + pRet, 8);     // FGameplayTag is its FName
            api->process_event(tagLibCDO, fAddTag, pa);
            wr(a + oGTags, pa + pC, 32);
            n++;
        }
        cur.clear();
    }
    return n;
}

// The loading area: the BP's InteractionCube component (what level designers scale per point), set to ZoneX/Y/Z
// half-extents. A box gets SetBoxExtent; anything else (a 100 cm cube mesh) is scaled to match.
static bool sizeComp(uintptr_t c, double hx, double hy, double hz) {
    if (!c) return false;
    if (api->is_a(classOf(c), cBox)) {
        struct { double x, y, z; bool upd; } e = {hx, hy, hz, true};
        api->process_event(c, fBoxExtent, &e);
    } else {
        struct { double x, y, z; } sc = {hx / 50, hy / 50, hz / 50};
        api->process_event(c, fWorldScale, &sc);
    }
    return true;
}

// The cube the player interacts with: a box gets SetBoxExtent, anything else (a 100 cm cube
// mesh) is scaled to match. The vanilla garage has no size box of its own, so this is what the
// game's repair shop measures it by.
// trigger: the zone a vehicle must be in, never a wall. A garage's zone is metres wide and a solid box that big
// stands exactly where the vehicle is spawned: the game refuses the spawn for the overlap (25 Nov 2026, the freighter).
static void makeTrigger(uintptr_t c) {
    if (!fCollision || oCollType < 0) return;
    unsigned char p[8] = {0};
    p[oCollType] = 1;   // ECollisionEnabled::QueryOnly
    api->process_event(c, fCollision, p);
}

static bool sizeInteractionCube(uintptr_t a, double hx, double hy, double hz, const wchar_t* sec, bool trigger = false) {
    if (hx <= 0) return false;
    struct { uintptr_t cls; uintptr_t data; int num, max; } p = {cPrimComp, 0, 0, 0};
    api->process_event(a, fCompsByClass, &p);
    for (int i = 0; p.data && i < p.num && i < 128; i++) {
        uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
        if (!c || objName(c).find("InteractionCube") == std::string::npos) continue;
        sizeComp(c, hx, hy, hz);
        if (trigger) makeTrigger(c);
        MT_LOG("%ls: the interaction zone is %.0f x %.0f x %.0f m (%s%s)", sec, hx / 50, hy / 50, hz / 50,
               objName(classOf(c)).c_str(), trigger ? ", trigger" : "");
        return true;
    }
    MT_LOG("%ls: no InteractionCube component", sec);
    return false;
}

// The seller's own preview (25 Nov 2026, the user: "the big ships still fail with 'failed to load / failed to spawn'
// while the dealer's preview is fine -- the game refuses the player's copy"): the VehicleBuyer shows a copy of the
// vehicle it sells, and that copy stands on the very spot the bought one has to appear in, so the game refuses the
// spawn for the overlap. The preview keeps its look but stops colliding: it is a display, not a wall.
static void freePreview(uintptr_t seller, const wchar_t* sec) {
    static uintptr_t cChild = 0, fNoColl = 0;
    static int oChild = -1;
    if (!cChild || !fNoColl) {
        cChild = api->find_object("Class", "ChildActorComponent", "/Script/Engine");
        fNoColl = api->find_object("Function", "SetActorEnableCollision", "Actor");
        if (cChild) oChild = off(cChild, "ChildActor");
    }
    if (!cChild || oChild < 0 || !fNoColl) { MT_LOG("seller %ls: the preview could not be found (no ChildActorComponent)", sec); return; }
    struct { uintptr_t cls; uintptr_t data; int num, max; } p = {cChild, 0, 0, 0};
    api->process_event(seller, fCompsByClass, &p);
    for (int i = 0; p.data && i < p.num && i < 64; i++) {
        uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
        if (!c) continue;
        uintptr_t prev = get<uintptr_t>(c + oChild);
        if (!prev) continue;
        unsigned char q[0x10] = {0};
        api->process_event(prev, fNoColl, q);
        MT_LOG("seller %ls: the preview %s no longer collides -- it stood where the bought vehicle is spawned", sec, objName(classOf(prev)).c_str());
    }
}

static void setZone(uintptr_t a, double hx, double hy, double hz, const wchar_t* sec) {
    if (hx <= 0) return;
    // The zone the cargo is placed in is ZoneVolume, not the InteractionCube
    // (which is what the player interacts with). Both are sized, or the cargo
    // has nowhere to go and the point takes one load and no more.
    if (oZoneVolume >= 0) {
        uintptr_t zv = get<uintptr_t>(a + oZoneVolume);
        if (zv && sizeComp(zv, hx, hy, hz))
            MT_LOG("point %ls: the cargo zone is %.0f x %.0f x %.0f m (%s)", sec, hx / 50, hy / 50, hz / 50,
                   objName(classOf(zv)).c_str());
        else
            MT_LOG("point %ls: no cargo zone component, the class's own is used", sec);
    }
    struct { uintptr_t cls; uintptr_t data; int num, max; } p = {cPrimComp, 0, 0, 0};
    api->process_event(a, fCompsByClass, &p);
    for (int i = 0; p.data && i < p.num && i < 128; i++) {
        uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
        if (!c || objName(c).find("InteractionCube") == std::string::npos) continue;
        sizeComp(c, hx, hy, hz);
        MT_LOG("point %ls: loading zone %.0f x %.0f x %.0f m (%s)", sec, hx / 50, hy / 50, hz / 50, objName(classOf(c)).c_str());
        return;
    }
    MT_LOG("point %ls: no InteractionCube component, loading zone left as the class has it", sec);
}

static bool guidExists(const uint32_t g[4]) {
    for (int i = 0, n = api->num_objects(); i < n; i++) {
        uintptr_t o = api->object(i);
        if (!o || isCDO(o) || !api->is_a(classOf(o), cDP)) continue;
        uint32_t h[4]; rd(o + oGuid, h, 16);
        if (!memcmp(g, h, 16)) return true;
    }
    return false;
}

// Static meshes with collision listed under <sec>.Prop<n>: pontoons, a garage building. Every machine -- except a
// dedicated server (2026-11-15): the pontoon's mesh is a client cook, it has no render data there, and setting it
// crashed the server with an access violation in SetStaticMesh. The pontoon is only there because a low world cell does
// not exist where a CLIENT needs ground; the server has the cells, so it does not need it. A server cook of the mesh
// would put the collision back.
// Is this a dedicated server? The executable says so: the server build is
// MotorTownServer-Win64-Shipping.exe and the client is
// MotorTown-Win64-Shipping.exe. Asking the engine (IsDedicatedServer on the
// KismetSystemLibrary CDO) needs the return value at the function's own
// ReturnValue offset, not at the start of the parameter block -- and the
// dedicated server got the props anyway, so the mesh was set there and the
// server crashed in SetStaticMesh (2026-11-16, twice).
static bool onServer() {
    static bool checked = false, isServer = false;
    if (!checked) {
        checked = true;
        wchar_t exe[MAX_PATH] = {0};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        isServer = wcsstr(exe, L"MotorTownServer") != nullptr;
    }
    return isServer;
}

static int spawnProps(uintptr_t gs, const wchar_t* sec, int np) {
    int made = 0;
    bool server = onServer();
    for (int j = 1; j <= np; j++) {
        wchar_t ps[48]; swprintf_s(ps, L"%ls.Prop%d", sec, j);
        uintptr_t mesh = loadAsset(data(ps, L"Mesh").c_str());
        if (!mesh) { MT_LOG("prop %ls: mesh %ls not found", ps, data(ps, L"Mesh").c_str()); continue; }
        alignas(16) unsigned char t[96];
        transform(t, num(ps, L"X"), num(ps, L"Y"), num(ps, L"Z"), num(ps, L"Yaw"));
        uintptr_t a = spawnDeferred(gs, cSMA, t);
        uintptr_t c = a ? get<uintptr_t>(a + oSMC) : 0;
        if (!c) continue;
        if (server) {
            finish(a, t);
            MT_LOG("prop %ls: a server has no render data for %ls, so it is skipped here (the client still has it)",
                   ps, data(ps, L"Mesh").c_str());
            continue;
        }
        struct { uintptr_t m; bool ret; } sm = {mesh, false};
        api->process_event(c, fSetMesh, &sm);
        finish(a, t);
        made++;
    }
    return made;
}

// How much the point takes. The vanilla iron and steel points set MaxStorage 200
// and MaxDeliveries 8-15 (SteelMill_IronOreDrop and IronOreWarehouse in the
// vanilla export); this point is an empty copy of the class, so it keeps the
// native default and takes one load and no more.
static void setCapacity(uintptr_t a, const wchar_t* sec) {
    int cap = (int)num(sec, L"MaxStorage");
    if (!cap) cap = (int)num(L"Points", L"MaxStorage");
    if (!cap) cap = 500;
    int del = (int)num(sec, L"MaxDeliveries");
    if (!del) del = (int)num(L"Points", L"MaxDeliveries");
    if (!del) del = 50;
    int pas = (int)num(sec, L"MaxPassiveDeliveries");
    if (!pas) pas = (int)num(L"Points", L"MaxPassiveDeliveries");
    if (!pas) pas = 50;
    int rec = (int)num(sec, L"MaxReceive");
    if (!rec) rec = (int)num(L"Points", L"MaxReceive");
    if (!rec) rec = 500;
    // A floor, not a value: the class may already have a bigger capacity (the mod's own point
    // classes carry 1000), and that is not ours to lower.
    if (oMaxStorage >= 0) {
        int was = get<int>(a + oMaxStorage, 0);
        if (was < cap) wr(a + oMaxStorage, &cap, 4);
    }
    if (oMaxDeliveries >= 0) {
        int was = get<int>(a + oMaxDeliveries, 0);
        if (was < del) wr(a + oMaxDeliveries, &del, 4);
    }
    if (oMaxPassive >= 0) {
        int was = get<int>(a + oMaxPassive, 0);
        if (was < pas) wr(a + oMaxPassive, &pas, 4);
    }
    // What it takes in one go. The class default is 3 (the user, 2026-11-17: "I can still only carry
    // up to like 3 steel coils to the other location").
    if (oMaxReceive >= 0) {
        int was = get<int>(a + oMaxReceive, 0);
        if (was < rec) wr(a + oMaxReceive, &rec, 4);
    }
}

// ---- the cargo deck of the boats ----
// How much a boat can carry is its cargo space: a box component on the vehicle
// (MTVehicleCargoSpaceComponent), and the world size is the box extent times the component's
// scale. The tug's own box is 7.2 x 5.0 x 1.8 m, which takes one steel coil (the user,
// 2026-11-16).
//
// The box comes from the vehicle class, so every boat gets it -- and the plugin runs on the
// server as well, which is where the cargo is checked.
static std::vector<uintptr_t> g_decks;   // the boats waiting to be sized (the game thread's list)

// ---- the cargo the points deal in ----
// A delivery point takes what you bring (its storage) and hands out what it has: PassiveSupplies
// says "on this delivery, give between Min and Max of this cargo", DemandConfigs says "I want this
// much of this cargo". The class's own lists carry the standard cargoes and the counts in them are
// small; here the counts are raised and the cargo keys are replaced with the list from the ini, so
// a point can take and hand out every cargo the mod has (the user, 2026-11-16: "carry grains, fuel,
// containers, steel coils, pallets, hemp pallets ... testing out every shit possible that we have").
//
// The lists are arrays of structs on the class, so the counts are written in place and the keys are
// overwritten -- no new entries, so nothing has to be allocated.
static uintptr_t sDemand, sSupply;
static int oDemKey = -1, oDemType = -1, oDemMax = -1, oDemSize = 0;
static int oSupKey = -1, oSupType = -1, oSupMaxN = -1, oSupDel = -1, oSupSize = 0;
static std::vector<std::string> cargoKeys;   // the cargo the points deal in, from the ini

// The size of a struct: its last member's offset plus that member's size, rounded up to the
// struct's alignment (8 when it holds a tag query, 4 when it does not).
static void cargoLists(uintptr_t a, const wchar_t* sec) {
    // The counts are in the [Points] section, with a per-point override on top of them.
    int give = (int)num(sec, L"Give");   // how many it hands out per delivery (0: leave it)
    if (!give) give = (int)num(L"Points", L"Give");
    int take = (int)num(sec, L"Take");   // how much it takes of each cargo (0: leave it)
    if (!take) take = (int)num(L"Points", L"Take");
    if (give <= 0 && take <= 0 && cargoKeys.empty()) return;
    // PassiveSupplies: what it hands out
    if (sSupply && oSupSize > 0) {
        uintptr_t data = get<uintptr_t>(a + oSupOff);
        int num = get<int>(a + oSupOff + 8, 0);
        for (int i = 0; data && i < num && i < 128; i++) {
            uintptr_t e = data + (uintptr_t)i * oSupSize;
            if (!cargoKeys.empty()) {
                // the key is an FName: the name's index in the pool, and a number for the suffix
                std::string k = cargoKeys[i % cargoKeys.size()];
                int32_t idx = api->name_index(k.c_str());
                if (idx >= 0) {
                    // the number of the FName stays 0: a cargo row's name is whole ("SteelCoil_10t",
                    // not "SteelCoil_10" plus 10 -- only a trailing plain number is a suffix)
                    int32_t num2 = 0;
                    wr(e + oSupKey, &idx, 4);
                    wr(e + oSupKey + 4, &num2, 4);
                }
            }
            if (give > 0 && oSupMaxN >= 0) wr(e + oSupMaxN, &give, 4);
            if (give > 0 && oSupDel >= 0) wr(e + oSupDel, &give, 4);
        }
        if (data && num > 0)
            MT_LOG("%ls: it hands out %d cargo kind(s), %d of each", sec, num, give);
    }
    // DemandConfigs: what it wants
    if (sDemand && oDemSize > 0) {
        uintptr_t data = get<uintptr_t>(a + oDemOff);
        int num = get<int>(a + oDemOff + 8, 0);
        for (int i = 0; data && i < num && i < 128; i++) {
            uintptr_t e = data + (uintptr_t)i * oDemSize;
            if (!cargoKeys.empty()) {
                std::string k = cargoKeys[i % cargoKeys.size()];
                int32_t idx = api->name_index(k.c_str());
                if (idx >= 0) {
                    int32_t num2 = 0;
                    wr(e + oDemKey, &idx, 4);
                    wr(e + oDemKey + 4, &num2, 4);
                }
            }
            if (take > 0 && oDemMax >= 0) wr(e + oDemMax, &take, 4);
        }
        if (data && num > 0)
            MT_LOG("%ls: it wants %d cargo kind(s), %d of each", sec, num, take);
    }
}

// Is this object still in the game? A pointer read out of a field that was never linked is
// garbage, and the engine dereferences it, so every call goes through this first.
static bool alive(uintptr_t o) {
    if (!o) return false;
    int i = get<int>(o + L().obj_index, -1);
    return i >= 0 && api->object(i) == o;
}
static void call(uintptr_t obj, uintptr_t fn, void* parms) {
    if (fn && obj && alive(obj)) api->process_event(obj, fn, parms);
}
static void spawnAll(void* ctxp);   // defined below
static void consoleVars(uintptr_t ctx);   // defined below
static int rangeQuality = -1;             // the View Distance quality consoleVars last used

// ---- the ship garage's camera (20 Dec 2026, r2) ----
// GarageActorBP's Camera sits 4.9 m behind and 1.9 m up, framed for a car: with a 90-145 m ship in one of our garages it
// is inside the hull and the tuning screen shows nothing. While the local player's BOAT is inside one of the garages this
// plugin spawned, the camera is put behind and above the vessel by its own size: back half its length + 0.6 x its length
// from its middle, up 0.25 x its length, looking at its middle. Vanilla garages and cars are left alone.
struct SpawnedGarage { uintptr_t a; int idx; double hx, hy, yaw; };
static std::vector<SpawnedGarage> g_garages;   // the game thread's list, refilled with every world
static uintptr_t fActBounds, fActFwd, fActLoc, fSetWorldLR;
static int oGarageCam = -1;
extern "C" int SeaIsBoat(uintptr_t veh);
static void fitGarageCameras(uintptr_t pawn) {
    if (!pawn || g_garages.empty() || oGarageCam < 0 || !fActBounds || !fActFwd || !fActLoc || !fSetWorldLR || !SeaIsBoat(pawn)) return;
    static const bool params = off(fActBounds, "bOnlyCollidingComponents") >= 0 && off(fActBounds, "Origin") >= 0 && off(fActBounds, "BoxExtent") >= 0
        && off(fSetWorldLR, "NewLocation") >= 0 && off(fSetWorldLR, "NewRotation") >= 0 && off(fSetWorldLR, "bTeleport") >= 0;
    if (!params) return;
    struct V3 { double x, y, z; };
    alignas(16) unsigned char bq[0x80] = {0};
    bq[off(fActBounds, "bOnlyCollidingComponents")] = 1;
    api->process_event(pawn, fActBounds, bq);
    V3 o, e; memcpy(&o, bq + off(fActBounds, "Origin"), 24); memcpy(&e, bq + off(fActBounds, "BoxExtent"), 24);
    const double L = 2 * (std::max)(e.x, e.y);
    if (!(L > 100)) return;
    for (const SpawnedGarage& g : g_garages) {
        if (!g.a || api->object(g.idx) != g.a) continue;
        V3 gl{}; api->process_event(g.a, fActLoc, &gl);
        const double c = cos(g.yaw * 3.14159265358979 / 180), s = sin(g.yaw * 3.14159265358979 / 180);
        const double dx = o.x - gl.x, dy = o.y - gl.y, lx = dx * c + dy * s, ly = -dx * s + dy * c;
        if (fabs(lx) > g.hx + 3000 || fabs(ly) > g.hy + 3000) continue;   // the boat is not in this one
        uintptr_t cam = get<uintptr_t>(g.a + oGarageCam);
        if (!cam || !alive(cam)) continue;
        V3 f{}; api->process_event(pawn, fActFwd, &f);
        const double fl = sqrt(f.x * f.x + f.y * f.y);
        if (fl < 1e-3) continue;
        const double fx = f.x / fl, fy = f.y / fl, back = 0.5 * L + 0.6 * L, up = 0.25 * L;
        alignas(16) unsigned char q[0x200] = {0};
        V3 at{o.x - fx * back, o.y - fy * back, o.z + up};
        V3 rot{-atan2(up, back) * 57.29577951308232, atan2(fy, fx) * 57.29577951308232, 0};   // pitch, yaw, roll
        if (!nanguard::okD("garage camera", &at.x, 3) || !nanguard::okD("garage camera rotation", &rot.x, 3)) return;
        memcpy(q + off(fSetWorldLR, "NewLocation"), &at, 24);
        memcpy(q + off(fSetWorldLR, "NewRotation"), &rot, 24);
        q[off(fSetWorldLR, "bTeleport")] = 1;
        api->process_event(cam, fSetWorldLR, q);
        static uintptr_t told; static double toldL;
        if (told != g.a || fabs(toldL - L) > 100) { told = g.a; toldL = L; MT_LOG("garage camera: %s (%.0f m) -- %.0f m back, %.0f m up", objName(classOf(pawn)).c_str(), L / 100, back / 100, up / 100); }
        return;
    }
}

// ---- the world the player is in ----
// The local player controller's pawn. The pawn only exists in the world the player is in, so it
// is also what says "a different world": the menu has none, and loading a save makes a new one.
static uintptr_t cPlayerCtrl, fIsLocalCtrl, fGetPawn;
static std::vector<uintptr_t> g_controllers;   // the candidates, found on the plugin thread
static uintptr_t lastWorld;   // the world the harbour was last placed in

static void findControllers() {
    g_controllers.clear();
    if (!cPlayerCtrl) return;
    for (int i = 0, n = api->num_objects(); i < n && g_controllers.size() < 8; i++) {
        uintptr_t o = api->object(i);
        if (!o || isCDO(o)) continue;
        if (!api->is_a(classOf(o), cPlayerCtrl)) continue;
        g_controllers.push_back(o);
    }
}

// The harbour is in the map now (Arini_P.pak, 2026-11-17), so the plugin does not place it any
// more. It does still own what those points can take: the island harbour's class carries no
// storage of its own, so its capacity is the native default -- one load -- and the class's demand
// list is the three kinds the vanilla donor had. The points in the world are given the same
// capacity and the same cargo list as the ones this plugin used to place.
static void patchWorldPoints() {
    if (!cDP) return;
    // The ini still says which class is which point: P1 is the depot, P2 the island harbour.
    std::wstring ini = gameDir() + L"plugins\boatertown_points.ini";
    wchar_t buf[4096];
    DWORD got = GetPrivateProfileSectionNamesW(buf, 4096 / sizeof(wchar_t), ini.c_str());
    // the names come back one after another, each ending in a null
    std::vector<std::wstring> secs;
    for (const wchar_t* q = buf; *q && secs.size() < 64;) {
        secs.emplace_back(q);
        q += wcslen(q) + 1;
    }
    for (const std::wstring& secName : secs) {
        const wchar_t* sec = secName.c_str();
        if (!sec[0] || sec[0] != 'P') continue;
        std::wstring cls = data(sec, L"Class");
        if (cls.empty()) continue;
        // the class path's last part is the class name: /Game/.../ModA5551A.ModA5551A_C
        size_t dot = cls.find_last_of(L'.');
        std::string c = dot == std::wstring::npos ? "" : std::string(cls.begin() + dot + 1, cls.end());
        for (int i = 0, n = api->num_objects(); i < n; i++) {
            uintptr_t o = api->object(i);
            if (!o || isCDO(o)) continue;
            if (!api->is_a(classOf(o), cDP)) continue;
            if (objName(classOf(o)) != c) continue;
            setCapacity(o, sec);
            cargoLists(o, sec);
        }
    }
}


// 25 Dec 2026 (user: the far forest should follow the graphics settings): the real trees cull at 1.8-2.0 km x
// r.ViewDistanceScale (Low 0.4 ... Epic 1.0), but M_FarForest faded its blobs in from a fixed 1.75 km, so below Epic a ring
// between the two showed no trees at all. Every far-forest tile (persistent StaticMeshActors, mesh SM_FF_*) gets its
// FadeStart scaled the same way (175000 x min(r.ViewDistanceScale, 1)), checked every 10 s so a menu change or a governor
// that moves the scale is followed. [Streaming] FarForestFollow=0 leaves the material's own 175000.
// The player's View Distance quality (0 Low .. 4 Cinematic), -1 unknown.
static int viewQuality() {
    static uintptr_t cdo = api->find_object("GameUserSettings", "Default__GameUserSettings", "/Script/Engine");
    static uintptr_t fGet = api->find_object("Function", "GetGameUserSettings", "GameUserSettings");
    static uintptr_t fVdq = api->find_object("Function", "GetViewDistanceQuality", "GameUserSettings");
    if (!cdo || !fGet || !fVdq) return -1;
    uintptr_t gus = 0; api->process_event(cdo, fGet, &gus);
    struct { int ret; } r = {-1};
    if (gus) api->process_event(gus, fVdq, &r);
    return r.ret;
}
static void console1(uintptr_t ctx, const wchar_t* c) {
    if (!fExec || off(fExec, "WorldContextObject") < 0 || off(fExec, "Command") < 0) return;
    unsigned char a[0x40] = {0}; FStr fs = str(c);
    memcpy(a + off(fExec, "WorldContextObject"), &ctx, 8); memcpy(a + off(fExec, "Command"), &fs, sizeof fs);
    api->process_event(systemCDO, fExec, a);
}
// Where the real trees stop, in cm: 300000 x r.ViewDistanceScale (the build's sm_tree cull, .env MTMI_FOLIAGE_CULL_OVERRIDES; Cinematic is 3.0, limited to 3 km), or less by [Streaming]
// TreeDistance=Low,Medium,High,Epic,Cinematic (26 Dec 2026; 0 = no limit). The limit is foliage.MaxEndCullDistance, so it takes
// ALL instanced foliage (street surface and sea floor tiles too). The far forest always starts just inside it. Read again
// every 10 s: edit the ini with the game running and watch.
static float treeEnd(uintptr_t ctx, float vds) {
    static int sent = 0;
    wchar_t rb[128] = {0};
    GetPrivateProfileStringW(L"Streaming", L"TreeDistance", TREE_DISTANCE, rb, 128, (gameDir() + L"plugins\\" + INI).c_str());
    int d[5] = {0, 0, 0, 0, 0};
    swscanf_s(rb, L"%d,%d,%d,%d,%d", &d[0], &d[1], &d[2], &d[3], &d[4]);
    const int q = viewQuality(), cap = q >= 0 && q < 5 && d[q] >= 5000 ? d[q] : 0;
    if (cap != sent) {
        wchar_t c[64]; swprintf_s(c, L"foliage.MaxEndCullDistance %d", cap);
        console1(ctx, c); sent = cap;
        MT_LOG("trees: view distance quality %d, limit %d cm%s", q, cap, cap ? "" : " (none)");
    }
    const float own = (std::min)(300000.f * vds, 400000.f);   // past 4 km the cells are not loaded
    return cap && cap < own ? (float)cap : own;
}
static void farForestFade(uintptr_t world, uintptr_t ctx) {
    static uintptr_t fOnMats = api->find_object("Function", "SetScalarParameterValueOnMaterials", "MeshComponent");
    static uintptr_t fGetF = api->find_object("Function", "GetConsoleVariableFloatValue", "KismetSystemLibrary");
    static uintptr_t cSMC = api->find_object("Class", "StaticMeshComponent", "/Script/Engine");
    static int oMesh = cSMC ? off(cSMC, "StaticMesh") : -1;
    static int follow = GetPrivateProfileIntW(L"Streaming", L"FarForestFollow", 1, (gameDir() + L"plugins\\" + INI).c_str());
    static std::vector<uintptr_t> comps;
    static uintptr_t compsWorld; static int scans; static DWORD scanAt, at; static float applied = -1;
    if (!follow || !fOnMats || !fGetF || !cSMC || oMesh < 0 || !systemCDO) return;
    const DWORD now = GetTickCount();
    if (world != compsWorld) { compsWorld = world; comps.clear(); scans = 0; scanAt = 0; applied = -1; }
    bool fresh = false;
    if (scans < 4 && comps.empty() && now - scanAt > 20000) {   // the tiles are persistent actors: the first look finds them all (each look is ~50 ms on the game thread)
        scanAt = now; scans++;
        std::vector<uintptr_t> got;
        for (int i = 0, n = api->num_objects(); i < n; i++) {
            uintptr_t o = api->object(i);
            if (!o || isCDO(o) || !api->is_a(classOf(o), cSMC)) continue;
            uintptr_t m = get<uintptr_t>(o + oMesh);
            if (m && objName(m).rfind("SM_FF_", 0) == 0) got.push_back(o);
        }
        if (got.size() != comps.size()) { comps.swap(got); fresh = true; }
        // The build gives the tiles DetailMode Medium, which hides them on Effects Low -- where the real trees stop closest
        // (26 Dec 2026). They cost little: shown on every level. DetailMode is read when the render state is made: visibility off and on.
        static int oDet = off(cSMC, "DetailMode");
        static uintptr_t fVis = api->find_object("Function", "SetVisibility", "SceneComponent");
        if (fresh && fVis && oDet >= 0) for (uintptr_t c : comps) if (get<uint8_t>(c + oDet)) {
            const uint8_t low = 0; if (!wr(c + oDet, &low, 1)) break;
            struct { bool vis, kids; } v{false, false}; api->process_event(c, fVis, &v); v.vis = true; api->process_event(c, fVis, &v);
        }
    }
    if (!fresh && now - at < 10000) return;
    at = now;
    if (viewQuality() != rangeQuality) consoleVars(ctx);    // 27 Dec 2026: the menu was changed in the world: its ranges apply now
    const wchar_t* cv = L"r.ViewDistanceScale";
    struct { const wchar_t* d; int n, m; } in = {cv, (int)wcslen(cv) + 1, (int)wcslen(cv) + 1};
    alignas(16) unsigned char g[0x40] = {0};
    memcpy(g + off(fGetF, "VariableName"), &in, sizeof in);
    api->process_event(systemCDO, fGetF, g);
    float vds; memcpy(&vds, g + off(fGetF, "ReturnValue"), 4);
    if (!(vds > 0.05f && vds < 20)) return;
    const float end = treeEnd(ctx, vds), start = 0.875f * end, len = 0.125f * end;
    if (!fresh && fabsf(start - applied) < 1) return;
    uint32_t nm = (uint32_t)api->name_index("FadeStart"), nl = (uint32_t)api->name_index("FadeLength");
    if (!nm) return;
    for (uintptr_t c : comps) {
        if (!alive(c)) continue;
        struct { uint32_t name, number; float v; } q{nm, 0, start};
        api->process_event(c, fOnMats, &q);
        if (nl) { q.name = nl; q.v = len; api->process_event(c, fOnMats, &q); }
    }
    applied = start;
    MT_LOG("far forest: FadeStart %.0f cm on %zu tile(s) (r.ViewDistanceScale %.2f)", start, comps.size(), vds);
}

#include "shop_lamps.hpp"     // 29 Dec 2026: real light in the boat and dive shops
#include "loading_watch.hpp"   // 28 Dec 2026: names the missing cells when LOADING sticks

// The game thread's turn: the local controller's pawn, and the harbour in that world.
static uintptr_t holdPawn;   // placeAll's pawn, for the looks in between
static volatile LONG holdQueued;
static void holdTick(void*) { InterlockedExchange(&holdQueued, 0); if (holdPawn && alive(holdPawn)) loadwatch::hold(holdPawn); }

static void placeAll(void*) {
    InterlockedExchange(&queued, 0);
    uintptr_t pawn = 0, ctrl = 0;
    for (uintptr_t c : g_controllers) {
        if (!alive(c)) continue;
        unsigned char q[0x10] = {0};
        call(c, fIsLocalCtrl, q);
        if (!q[0]) continue;
        uintptr_t p = 0;
        call(c, fGetPawn, &p);
        if (p && alive(p)) { pawn = p; ctrl = c; break; }
    }
    // Nobody is local on a dedicated server: any guest's controller names the world (29 Dec 2026: no garage, no seller ever stood there).
    if (onServer()) for (uintptr_t c : g_controllers) {
        uintptr_t p = 0;
        if (alive(c)) call(c, fGetPawn, &p);
        if (p && alive(p)) { pawn = p; ctrl = c; break; }
    }
    holdPawn = onServer() ? 0 : pawn;
    patchWorldPoints();
    if (!pawn) return;               // no player: no world to place things in
    fitGarageCameras(pawn);
    // A new WORLD, not a new pawn: the pawn changes on every vehicle enter/exit, and each one used to place another
    // garage + seller on the same spot (20 Nov 2026: ten stacked ship garages in ten minutes; the freighter would not
    // summon). The pawn's outer is its level, the level's outer the world.
    // 24 Nov 2026: and not the pawn's level either -- a vehicle a dealer spawned lives in that dealer's streaming-cell
    // level, whose outer is the cell's own world, so boarding a rental placed the garage + sellers again (3 garage zones
    // stacked over the ferry, 12:44). The local controller lives in the persistent level and is new with every world.
    uintptr_t lvl = get<uintptr_t>(ctrl + api->layout->obj_outer);
    uintptr_t world = lvl ? get<uintptr_t>(lvl + api->layout->obj_outer) : 0;
    if (world && world != lastWorld) {
        lastWorld = world;
        MT_LOG("the player is in a new world: the harbour is placed there");
        spawnAll((void*)pawn);
        consoleVars(pawn);
        loadwatch::newWorld();
    }
    if (onServer()) return;          // the rest is for eyes
    loadwatch::tick(pawn, ctrl);
    shoplamps::tick(pawn);
    if (world) farForestFade(world, pawn);
}

// Console variables the boats need, run once per world through KismetSystemLibrary::ExecuteConsoleCommand (20 Nov 2026,
// user: winches up to 1 km to haul things from the seabed; the winch PARTS carry MaxLength 100000, and the game also stops
// the remote control at mh.winchControllerMaxDistance). pluginsoater_town.ini [ConsoleVariables] Name=Value, one per
// line; with no such section the default below. Cheat variables need the loader's [CVars] UnlockCheat=1 (its default).
static void consoleVars(uintptr_t ctx) {
    if (!fExec) return;
    rangeQuality = viewQuality();
    std::vector<std::wstring> cmds;
    wchar_t buf[4096] = {0};
    DWORD n = GetPrivateProfileSectionW(L"ConsoleVariables", buf, 4096, (gameDir() + L"plugins\\" + INI).c_str());
    for (wchar_t* p = buf; n && *p; p += wcslen(p) + 1) {
        std::wstring kv = p;
        size_t eq = kv.find(L'=');
        if (eq == std::wstring::npos || kv[0] == L';') continue;
        cmds.push_back(kv.substr(0, eq) + L" " + kv.substr(eq + 1));
    }
    // 18 Dec 2026: the ocean's local detail window (8 km, build.bat MTMI_OCEAN_LOCAL_TESS) only slides once the view is
    // within r.Water.WaterMesh.LocalTessellation.UpdateMargin (150 m default) of its edge: a gap ahead of the boat. 3 km.
    if (cmds.empty()) for (const wchar_t* c : {L"mh.winchControllerMaxDistance 100000",
                                               L"r.Water.WaterMesh.LocalTessellation.UpdateMargin 300000",
                                               // 19 Dec 2026 (user OK in game): distant tree shadows calm with full-res DF shadows
                                               // (half-res tiles crawl on thin foliage) + 4096 CSM; no LOD-distance or height-field change
                                               L"r.DFFullResolution 1", L"r.Shadow.MaxCSMResolution 4096"}) cmds.push_back(c);
    // 22 Dec 2026 RAM pass: our foliage, seabed floor tiles and Mangalia's street surface stream on the LANDSCAPE grid
    // (index 1, vanilla 409600 = 4.1 km) but draw to 2 km x r.ViewDistanceScale at most, so half the resident radius was
    // never drawn. The range follows the player's View Distance quality (UGameUserSettings), like the cull does:
    // [Streaming] LandscapeRange=Low,Medium,High,Epic,Cinematic in cm, 0 = leave the map's own. An explicit
    // wp.Runtime.OverrideRuntimeSpatialHashLoadingRange line in [ConsoleVariables] wins. Vanilla terrain streams on the
    // same grid, so a short range also brings the far landscape in later (test visually before lowering further).
    bool own = false, ownStops = false, ownSort = false;
    for (auto& c : cmds) ownSort |= c.rfind(L"wp.Runtime.RuntimeSpatialHashSortUsingCellExtent", 0) == 0, own |= c.rfind(L"wp.Runtime.OverrideRuntimeSpatialHashLoadingRange", 0) == 0, ownStops |= c.rfind(L"mh.busPassengerStartBusStopShareDistance", 0) == 0;
    // 27 Dec 2026: residents pick a stop within this range (cm, game 10000) of the nearest one, weighted by the buses running
    // a route through it: at 600 m a line somebody drives collects the people of the streets round it. Host / server side.
    if (!ownStops) cmds.push_back(L"mh.busPassengerStartBusStopShareDistance 60000");
    // 28 Dec 2026: the cells under the player load first, not the largest of the whole ring (LOADING for ~55 s after a teleport); see loading_watch.hpp.
    if (!ownSort) cmds.push_back(L"wp.Runtime.RuntimeSpatialHashSortUsingCellExtent 0");
    if (!own && !onServer()) {       // View Distance is a player's setting; a server keeps the map's range
        int q = -1;
        uintptr_t gusCDO = api->find_object("GameUserSettings", "Default__GameUserSettings", "/Script/Engine");
        uintptr_t fGet = api->find_object("Function", "GetGameUserSettings", "GameUserSettings");
        uintptr_t fVdq = api->find_object("Function", "GetViewDistanceQuality", "GameUserSettings");
        if (gusCDO && fGet && fVdq) {
            uintptr_t gus = 0;
            api->process_event(gusCDO, fGet, &gus);
            struct { int ret; } r = {-1};
            if (gus) { api->process_event(gus, fVdq, &r); q = r.ret; }
        }
        wchar_t rb[128] = {0};
        // 25 Dec 2026: High was 1.54 km while its trees draw to 1.6 km and the far forest fades in from 1.75 km (and the
        // subcells put placed meshes on this grid too): an empty band in between. Now High 2.56 km, Medium 2.05, Epic 3.07.
        GetPrivateProfileStringW(L"Streaming", L"LandscapeRange", L"153600,204800,256000,307200,409600", rb, 128,
                                 (gameDir() + L"plugins\\" + INI).c_str());
        double ranges[5] = {0, 0, 0, 0, 0};
        swscanf_s(rb, L"%lf,%lf,%lf,%lf,%lf", &ranges[0], &ranges[1], &ranges[2], &ranges[3], &ranges[4]);
        double r = (q >= 0 && q < 5) ? ranges[q] : 0;
        MT_LOG("view distance quality %d: Landscape grid range %s", q, r > 0 ? "set" : "left at the map's");
        if (r > 0) {
            wchar_t c[128];
            swprintf_s(c, L"wp.Runtime.OverrideRuntimeSpatialHashLoadingRange -grid=1 -range=%.0f", r);
            cmds.push_back(c);
        }
        // 22 Dec 2026 LOD pass: static-mesh LODs switch earlier on low View Distance (r.StaticMeshLODDistanceScale, every
        // static mesh, vanilla too; 2 = half the distance). Mangalia's draw distances already follow r.ViewDistanceScale.
        // [Streaming] MeshLODScale=Low,Medium,High,Epic,Cinematic, 0 = leave the engine's; a [ConsoleVariables] line wins.
        bool ownLod = false;
        for (auto& c : cmds) ownLod |= c.rfind(L"r.StaticMeshLODDistanceScale", 0) == 0;
        GetPrivateProfileStringW(L"Streaming", L"MeshLODScale", L"2,1.5,1,1,1", rb, 128, (gameDir() + L"plugins\\" + INI).c_str());
        double ls[5] = {0, 0, 0, 0, 0};
        swscanf_s(rb, L"%lf,%lf,%lf,%lf,%lf", &ls[0], &ls[1], &ls[2], &ls[3], &ls[4]);
        double l = (q >= 0 && q < 5) ? ls[q] : 0;
        if (!ownLod && l > 0) {
            wchar_t c[96];
            swprintf_s(c, L"r.StaticMeshLODDistanceScale %.2f", l);
            cmds.push_back(c);
        }
    }
    int oCtx = off(fExec, "WorldContextObject"), oCmd = off(fExec, "Command"), oPc = off(fExec, "SpecificPlayer");
    if (oCtx < 0 || oCmd < 0 || oPc < 0) { MT_LOG("console variables: ExecuteConsoleCommand's parameters not found"); return; }
    for (auto& c : cmds) {
        unsigned char a[0x40] = {0};
        FStr fs = str(c.c_str());
        memcpy(a + oCtx, &ctx, 8);
        memcpy(a + oCmd, &fs, sizeof fs);
        api->process_event(systemCDO, fExec, a);
        MT_LOG("console variable set: %ls", c.c_str());
    }
}

static void spawnAll(void* ctxp) {
    InterlockedExchange(&queued, 0);
    uintptr_t gs = (uintptr_t)ctxp;
    struct { bool ret; } auth = {false};
    api->process_event(gs, fAuth, &auth);
    int n = (int)num(L"Points", L"Count"), made = 0, props = 0;
    for (int i = 1; i <= n; i++) {
        wchar_t sec[16]; swprintf_s(sec, L"P%d", i);
        alignas(16) unsigned char t[96];
        int np = (int)num(sec, L"Props");
        props += spawnProps(gs, sec, np);  // the pontoon, on every machine
        if (!auth.ret) continue;  // a client: the server's point replicates here
        uint32_t g[4];
        if (!parseGuid(data(sec, L"Guid"), g)) { MT_LOG("point %ls: bad Guid", sec); continue; }
        if (guidExists(g)) { MT_LOG("point %ls (%ls) already in the world", sec, data(sec, L"Name").c_str()); continue; }
        uintptr_t cls = loadAsset(data(sec, L"Class").c_str());
        if (!cls) { MT_LOG("point %ls: class %ls not found (is BoaterTown_P installed?)", sec, data(sec, L"Class").c_str()); continue; }
        transform(t, num(sec, L"X"), num(sec, L"Y"), num(sec, L"Z"), num(sec, L"Yaw"));
        uintptr_t a = spawnDeferred(gs, cls, t);
        if (!a) { MT_LOG("point %ls: spawn failed", sec); continue; }
        wr(a + oGuid, g, 16);
        std::wstring name = data(sec, L"Name");
        if (!name.empty()) {
            setText(a + oPointName + 48, name);  // MTTextByTexts.FullStringOverride
            setText(a + oMission, name);
        }
        // The zone and the capacity go on twice: before the actor finishes spawning,
        // so BeginPlay sees them, and again after, in case the class creates the
        // cargo zone or sets its own limits when it wakes up.
        setZone(a, num(sec, L"ZoneX"), num(sec, L"ZoneY"), num(sec, L"ZoneZ"), sec);
        setCapacity(a, sec);
        cargoLists(a, sec);
        finish(a, t);
        setZone(a, num(sec, L"ZoneX"), num(sec, L"ZoneY"), num(sec, L"ZoneZ"), sec);
        setCapacity(a, sec);
        made++;
        MT_LOG("point %ls spawned: %ls at %.0f %.0f %.0f (storage %d, deliveries %d)",
               sec, name.c_str(), num(sec, L"X"), num(sec, L"Y"), num(sec, L"Z"),
               oMaxStorage >= 0 ? get<int>(a + oMaxStorage, -1) : -1,
               oMaxDeliveries >= 0 ? get<int>(a + oMaxDeliveries, -1) : -1);
    }
    int garages = 0, ng = (int)num(L"Garages", L"Count");
    g_garages.clear();
    for (int i = 1; i <= ng; i++) {
        wchar_t sec[16]; swprintf_s(sec, L"G%d", i);
        if (data(sec, L"X").empty()) continue;   // a removed one keeps its number free: the editor's BoatPoint_G<n> markers go by it
        props += spawnProps(gs, sec, (int)num(sec, L"Props"));
        alignas(16) unsigned char t[96];
        transform(t, num(sec, L"X"), num(sec, L"Y"), num(sec, L"Z"), num(sec, L"Yaw"));
        // the game's GarageActorBP: the native MTGarageActor has no size box of its own (2026-11-11: "no size box!")
        std::wstring gp = data(sec, L"Class");
        if (gp.empty()) gp = L"/Game/Objects/GarageActorBP.GarageActorBP_C";
        uintptr_t gcls = loadAsset(gp.c_str());
        if (!gcls) { MT_LOG("garage %ls: class %ls not found, using the native one", sec, gp.c_str()); gcls = cGarage; }
        uintptr_t a = spawnDeferred(gs, gcls, t);
        if (!a) { MT_LOG("garage %ls: spawn failed", sec); continue; }
        int flags = (int)num(sec, L"Flags");
        wr(a + oFlags, &flags, 4);
        int tags = tagGarage(a, sec);   // before BeginPlay, on every machine: tows are judged locally
        finish(a, t);
        uintptr_t box = get<uintptr_t>(a + oSizeBox);
        if (box) {
            struct { double x, y, z; bool upd; } e = {num(sec, L"ExtX"), num(sec, L"ExtY"), num(sec, L"ExtZ"), true};
            api->process_event(box, fBoxExtent, &e);
        }
        sizeInteractionCube(a, num(sec, L"ExtX"), num(sec, L"ExtY"), num(sec, L"ExtZ"), sec, true);
        g_garages.push_back({a, get<int>(a + L().obj_index, -1), num(sec, L"ExtX"), num(sec, L"ExtY"), num(sec, L"Yaw")});
        garages++;
        MT_LOG("garage %ls at %.0f %.0f %.0f, %.0f x %.0f x %.0f m, flags %d, %d boat size tag(s)%s%s", sec, num(sec, L"X"), num(sec, L"Y"), num(sec, L"Z"),
               num(sec, L"ExtX") / 50, num(sec, L"ExtY") / 50, num(sec, L"ExtZ") / 50, flags, tags < 0 ? 0 : tags,
               tags < 0 ? " (GameplayTags NOT set: no boat will be towed here)" : "", box ? "" : " (no size box!)");
    }
    // Vehicle sell spots: the game's own VehicleBuyer (an overlap cube + SellVehicle interaction), scaled up for ships.
    // Vanilla keeps them in the persistent level, on every machine, so they are spawned on every machine too.
    int sellers = 0, ns = (int)num(L"Sellers", L"Count");
    for (int i = 1; i <= ns; i++) {
        wchar_t sec[16]; swprintf_s(sec, L"S%d", i);
        if (data(sec, L"X").empty()) continue;
        props += spawnProps(gs, sec, (int)num(sec, L"Props"));
        uintptr_t cls = loadAsset(data(sec, L"Class").c_str());
        if (!cls) { MT_LOG("seller %ls: class %ls not found", sec, data(sec, L"Class").c_str()); continue; }
        alignas(16) unsigned char t[96];
        transform(t, num(sec, L"X"), num(sec, L"Y"), num(sec, L"Z"), num(sec, L"Yaw"));
        double sc[3] = {num(sec, L"ScaleX"), num(sec, L"ScaleY"), num(sec, L"ScaleZ")};
        if (sc[0] > 0 && sc[1] > 0 && sc[2] > 0) memcpy(t + 64, sc, 24);
        uintptr_t a = spawnDeferred(gs, cls, t);
        if (!a) { MT_LOG("seller %ls: spawn failed", sec); continue; }
        finish(a, t);
        {   // the buyer's own overlap cube: a trigger, or it blocks the vehicle it sells
            struct { uintptr_t cls; uintptr_t data; int num, max; } p = {cPrimComp, 0, 0, 0};
            api->process_event(a, fCompsByClass, &p);
            for (int i = 0; p.data && i < p.num && i < 128; i++) {
                uintptr_t c = get<uintptr_t>(p.data + 8ull * i);
                if (!c) continue;
                std::string n = objName(c);
                if (n.find("Overlap") != std::string::npos || n.find("Cube") != std::string::npos) makeTrigger(c);
            }
        }
        sellers++;
        freePreview(a, sec);
        MT_LOG("seller %ls (%ls) at %.0f %.0f %.0f, scale %.0f x %.0f x %.0f", sec, data(sec, L"Name").c_str(), num(sec, L"X"), num(sec, L"Y"),
               num(sec, L"Z"), sc[0], sc[1], sc[2]);
    }
    MT_LOG("Boater Town: %d delivery point(s) spawned%s, %d prop(s), %d garage(s), %d seller(s)", made, auth.ret ? "" : " (client: points come from the server)", props, garages, sellers);
}

#include "mang_crowd.hpp"   // 23 Dec 2026: Mangalia's pedestrians ([Crowd] in boater_town.ini)

static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    garagerule::install();   // 28 Dec 2026: boats and aircraft to their own garages, cars to the others
    cGS = api->find_object("Class", "MotorTownGameState", "/Script/MotorTown");
    cDP = api->find_object("Class", "MTDeliveryPoint", "/Script/MotorTown");
    cSMA = api->find_object("Class", "StaticMeshActor", "/Script/Engine");
    cGarage = api->find_object("Class", "MTGarageActor", "/Script/MotorTown");
    fBoxExtent = api->find_object("Function", "SetBoxExtent", "BoxComponent");
    fCollision = api->find_object("Function", "SetCollisionEnabled", "PrimitiveComponent");
    if (fCollision) oCollType = off(fCollision, "NewType");
    cBox = api->find_object("Class", "BoxComponent", "/Script/Engine");
    cPrimComp = api->find_object("Class", "PrimitiveComponent", "/Script/Engine");
    fCompsByClass = api->find_object("Function", "K2_GetComponentsByClass", "Actor");
    fWorldScale = api->find_object("Function", "SetWorldScale3D", "SceneComponent");
    if (cGarage) { oFlags = off(cGarage, "GarageFlags"); oSizeBox = off(cGarage, "SizeBoxComponent"); oGarageCam = off(cGarage, "Camera"); oGTags = off(cGarage, "GameplayTags"); }
    fToName = api->find_object("Function", "Conv_StringToName", "KismetStringLibrary");
    fAddTag = api->find_object("Function", "AddGameplayTag", "BlueprintGameplayTagLibrary");
    stringCDO = api->find_object("KismetStringLibrary", "Default__KismetStringLibrary", "/Script/Engine");
    tagLibCDO = api->find_object("BlueprintGameplayTagLibrary", "Default__BlueprintGameplayTagLibrary", "/Script/GameplayTags");
    if (oGTags < 0 || !fToName || !fAddTag || !stringCDO || !tagLibCDO)
        MT_LOG("garage tags: MISSING (GameplayTags %d, Conv_StringToName %s, AddGameplayTag %s) -- boats will not tow to our garages",
               oGTags, fToName ? "ok" : "no", fAddTag ? "ok" : "no");
    fActBounds = api->find_object("Function", "GetActorBounds", "Actor");
    fActFwd = api->find_object("Function", "GetActorForwardVector", "Actor");
    fActLoc = api->find_object("Function", "K2_GetActorLocation", "Actor");
    fSetWorldLR = api->find_object("Function", "K2_SetWorldLocationAndRotation", "SceneComponent");
    if (oGarageCam < 0 || !fActBounds || !fActFwd || !fActLoc || !fSetWorldLR) MT_LOG("garage camera: not found -- ship garages keep the car camera");
    cVeh = api->find_object("Class", "MTVehicle", "/Script/MotorTown");
    cPlayerCtrl = api->find_object("Class", "PlayerController", "/Script/Engine");
    fIsLocalCtrl = api->find_object("Function", "IsLocalController", "Controller");
    // 19 Nov 2026: was ("GetPawn", "Pawn") -- no such function, so no pawn was ever found and nothing (seller, garages)
    // was placed after 17 Nov. A controller's pawn is Controller.K2_GetPawn ("Get Controlled Pawn").
    fGetPawn = api->find_object("Function", "K2_GetPawn", "Controller");
    if (!fGetPawn || !fIsLocalCtrl) MT_LOG("player lookup missing: K2_GetPawn %s, IsLocalController %s -- nothing will be placed", fGetPawn ? "ok" : "MISSING", fIsLocalCtrl ? "ok" : "MISSING");
    sDemand = api->find_object("ScriptStruct", "MTDeliveryDemandConfig", "/Script/MotorTown");
    sSupply = api->find_object("ScriptStruct", "MTDeliveryPassiveSupply", "/Script/MotorTown");
    if (sDemand) {
        oDemKey = off(sDemand, "CargoKey");
        oDemType = off(sDemand, "CargoType");
        oDemMax = off(sDemand, "MaxStorage");
        oDemOff = off(cDP, "DemandConfigs");
        oDemSize = oDemMax >= 0 ? ((oDemMax + 4 + 7) & ~7) : 0;   // the struct holds a tag query: 8 bytes
    }
    if (sSupply) {
        oSupKey = off(sSupply, "CargoKey");
        oSupType = off(sSupply, "CargoType");
        oSupMaxN = off(sSupply, "MaxNumCargoPerDelivery");
        oSupDel = off(sSupply, "MaxDeliveries");
        oSupOff = off(cDP, "PassiveSupplies");
        oSupSize = oSupDel >= 0 ? ((oSupDel + 4 + 3) & ~3) : 0;     // no pointers in it: 4 bytes
    }
    {
        // [Points] Cargo: the cargo the points deal in, comma separated (the row names of the
        // Cargos table: SteelCoil_10t, Fuel, Oil, HempPallet ...)
        std::wstring list = data(L"Points", L"Cargo");
        std::string cur;
        for (wchar_t c : list + L",") {
            if (c == L',' || c == L' ') {
                if (!cur.empty()) cargoKeys.push_back(cur);
                cur.clear();
            } else cur += (char)c;
        }
    }
    fBegin = api->find_object("Function", "BeginDeferredActorSpawnFromClass", "GameplayStatics");
    fFinish = api->find_object("Function", "FinishSpawningActor", "GameplayStatics");
    fAuth = api->find_object("Function", "HasAuthority", "Actor");
    fSetMesh = api->find_object("Function", "SetStaticMesh", "StaticMeshComponent");
    fToText = api->find_object("Function", "Conv_StringToText", "KismetTextLibrary");
    textCDO = api->find_object("KismetTextLibrary", "Default__KismetTextLibrary", "/Script/Engine");
    gameplayCDO = api->find_object("GameplayStatics", "Default__GameplayStatics", "/Script/Engine");
    systemCDO = api->find_object("KismetSystemLibrary", "Default__KismetSystemLibrary", "/Script/Engine");
    fPath = api->find_object("Function", "MakeSoftObjectPath", "KismetSystemLibrary");
    fRef = api->find_object("Function", "Conv_SoftObjPathToSoftObjRef", "KismetSystemLibrary");
    fLoad = api->find_object("Function", "LoadAsset_Blocking", "KismetSystemLibrary");
    fExec = api->find_object("Function", "ExecuteConsoleCommand", "KismetSystemLibrary");
    if (cDP) {
        oGuid = off(cDP, "DeliveryPointGuid");
        oPointName = off(cDP, "PointName");
        oMission = off(cDP, "MissionPointName");
        oZoneVolume = off(cDP, "ZoneVolume");
        oMaxStorage = off(cDP, "MaxStorage");
        oMaxDeliveries = off(cDP, "MaxDeliveries");
        oMaxPassive = off(cDP, "MaxPassiveDeliveries");
        // How much a point takes in ONE delivery: the class default is 3, which is why a truckload
        // of steel coils stopped at three (the user, 2026-11-17).
        oMaxReceive = off(cDP, "MaxDeliveryReceiveCount");
    }
    if (cSMA) oSMC = off(cSMA, "StaticMeshComponent");
    if (fToText) { pTextIn = off(fToText, "InString"); pTextRet = off(fToText, "ReturnValue"); }
    uintptr_t need[] = {cBox, cPrimComp, fCompsByClass, fWorldScale, cGarage, fBoxExtent, cGS, cDP, cSMA, fBegin, fFinish, fAuth, fSetMesh, fToText, textCDO, gameplayCDO, systemCDO, fPath, fRef, fLoad};
    bool ok = oFlags >= 0 && oSizeBox >= 0 && oGuid >= 0 && oPointName >= 0 && oMission >= 0 && oSMC >= 0 && pTextIn >= 0 && pTextRet >= 0;
    for (uintptr_t p : need) ok = ok && p;
    if (!ok) { MT_LOG("FAILED: functions or fields not found -- no Boater Town points"); return 0; }
    if (num(L"Points", L"Count") <= 0 && num(L"Garages", L"Count") <= 0 && num(L"Sellers", L"Count") <= 0) { MT_LOG("no plugins\\boatertown_points.ini (or no points in it): nothing to place"); return 0; }
    shoplamps::init();
    MT_LOG("Boater Town ready: %d point(s), %d garage(s), %d seller(s) to place",
           (int)num(L"Points", L"Count"), (int)num(L"Garages", L"Count"), (int)num(L"Sellers", L"Count"));
    int gsIdx = -1;
    for (;;) {
        if (api->stopping()) return 0;   // the game is closing: this thread ends with it
        for (int i = 0; i < 8 && !api->stopping(); i++) {
            Sleep(250);
            if (api->game_thread_ready() && !InterlockedCompareExchange(&holdQueued, 1, 0)) api->run_on_game_thread(holdTick, nullptr);
        }
        // Which world are we in? The local player controller's pawn: the menu has none, and loading
        // a save makes a new one. The game state was the marker before, and it was the wrong one:
        // the harbour was placed in the menu's world and never in the save's, so the points and the
        // repair station were not there (2026-11-16). The pawn is also the world context for the
        // spawn, so the things land in the world the player is standing in.
        findControllers();   // the plugin thread: reading objects is safe here
        if (api->game_thread_ready() && !InterlockedCompareExchange(&queued, 1, 0))
            api->run_on_game_thread(placeAll, nullptr);
    }
}

static void demo() {
    uint32_t g[4];
    if (!parseGuid(L"8D744E7EDBE3BE014F1F0BEA1B95AB50", g) || g[0] != 0x8D744E7E || g[3] != 0x1B95AB50) MT_LOG("SELF-CHECK FAILED: guid");
    alignas(16) unsigned char t[96];
    transform(t, 1, 2, 3, 180);
    double q[4]; memcpy(q, t, 32);
    if (fabs(q[2] - 1) > 1e-9 || fabs(q[3]) > 1e-9) MT_LOG("SELF-CHECK FAILED: yaw quat");
}

}  // namespace boatertown

// Started from sea.cpp's PluginInit (the merged Boater Town plugin, 30 Nov 2026).
extern "C" int BoaterTownInit(const MtApi* a) {
    if (!attach(a)) return 1;
    if (iniDisabled(boatertown::INI)) return 0;
    boatertown::demo(); boatertown::loadwatch::demo();
    boatertown::crowd::start();
    policecells::start();    // 28 Dec 2026: only policemen open the station's cells ([PoliceCells] OfficersOnly)
    if (!boatertown::onServer()) policebar::start();   // 29 Dec 2026: the police car's roof bar lights the road ([PoliceBar])
    CloseHandle(CreateThread(nullptr, 0, boatertown::run, nullptr, 0, nullptr));
    return 0;
}
