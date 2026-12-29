// Rear Cam -- a backup camera on the dashboard screen while reversing, as plugins\mt_plugin_RearCam.dll.
//
// The user, 2026-11-12: the Cybertruck- and Roadster-style cars (SteelWedge, StaticBolt) "have reverse cameras ...
// whenever you're reversing you should see the camera of the back instead of the navigation, and back to navigation
// once you go forward". Arini's blueprints carry the parts; this plugin only switches them, for any vehicle that has:
//   QX_RearCam        SceneCaptureComponent2D at the tailgate, capture off (bCaptureEveryFrame=0)
//   QX_RearCamScreen  a hidden quad over the map screen showing the capture's render target
// Driving one in a reverse gear: the screen is shown and the camera captured ~30 times a second; otherwise the screen
// is hidden and nothing is captured, so it costs nothing going forwards. Only the vehicle the local player drives.
//
// Settings: plugins\rear_cam.ini, [General] Disabled; [RearCam] Fps (30).

#include <string>
#include <vector>
#include "../include/mt_plugin.hpp"

using namespace mt;

namespace rearcam {   // Boater Town links this file in too: its generic struct names must not meet the boats code's

static const wchar_t* INI = L"rear_cam.ini";
static uintptr_t cVeh, cScene, fPawn, gameplayCDO, fCompsByClass, fCapture, fSetVis;
static int oTrans = -1, oGear = -1, oGears = -1;
static volatile LONG queued;

struct Ref { uintptr_t o; int idx; };
static bool alive(Ref r) { return r.o && api->object(r.idx) == r.o; }
static Ref refOf(uintptr_t o) {
    if (!o) return {0, -1};
    return {o, get<int>(o + L().obj_index)};
}

static bool reversing(uintptr_t v) {
    uintptr_t t = oTrans >= 0 ? get<uintptr_t>(v + oTrans) : 0;
    if (!t) return false;
    int i = get<int>(t + oGear);
    uintptr_t arr = get<uintptr_t>(t + oGears);
    int n = get<int>(t + oGears + 8);
    if (!arr || i < 0 || i >= n) return false;
    return get<float>(arr + 24ull * i) < 0;  // MHTransmissionGear: GearRatio at 0, 24 bytes (as the Boats plugin reads it)
}

static Ref car, cam, screen;
// Navigation cameras (Arini's QX_BoatCam_Front/Back/RearLeft/RearRight on the tug and the ship, 2026-11-13, Overlord
// style): their screens are always on; the cameras are captured while the player is aboard (driving or seated) and the
// engine runs, two per tick in turn, so four cameras get ~15 fps each at a 30 fps tick.
static std::vector<Ref> navCams;
static size_t navNext;
static uintptr_t fParent, fIgnition;
static int oEngComp = -1, oIgnRet = -1, oTarget = -1, oSource = -1;
static bool engineOn(uintptr_t v) {
    uintptr_t e = oEngComp >= 0 ? get<uintptr_t>(v + oEngComp) : 0;
    if (!e || !fIgnition) return false;
    unsigned char r[0x10] = {0};
    api->process_event(e, fIgnition, r);
    return r[oIgnRet < 0 ? 0 : oIgnRet] != 0;
}
static bool shown;

static void show(bool on) {
    if (!alive(screen) || on == shown) return;
    struct { bool vis, kids; } p = {on, false};
    api->process_event(screen.o, fSetVis, &p);
    shown = on;
    if (on && alive(cam)) api->process_event(cam.o, fCapture, nullptr);  // no black first frame
}

static void tick(void*) {
    InterlockedExchange(&queued, 0);
    // GetPlayerPawn needs a world object as context, found at most every 5 s. 11-29: a player controller, not a vehicle --
    // vehicles stream out all the time, and each rescan of ~580k objects was a 20-27 ms frame
    static Ref ctx;
    static ULONGLONG lastScan;
    static uintptr_t cPC = api->find_object("Class", "PlayerController", "/Script/Engine");
    if (!alive(ctx) && GetTickCount64() - lastScan > 5000) {
        lastScan = GetTickCount64();
        for (int i = 0, n = api->num_objects(); i < n; i++) {
            uintptr_t o = api->object(i);
            if (o && !isCDO(o) && api->is_a(classOf(o), cPC ? cPC : cVeh)) { ctx = {o, i}; break; }
        }
    }
    if (!alive(ctx)) return;
    struct { uintptr_t ctx; int i; uintptr_t ret; } p = {ctx.o, 0, 0};
    api->process_event(gameplayCDO, fPawn, &p);
    uintptr_t v = p.ret && api->is_a(classOf(p.ret), cVeh) ? p.ret : 0;
    bool driving = v != 0;
    if (!v && p.ret && fParent) {  // a passenger: the pawn is the character, seated on the vehicle
        uintptr_t a = 0;
        api->process_event(p.ret, fParent, &a);
        if (a && api->is_a(classOf(a), cVeh)) v = a;
    }
    if (!v || v != car.o || !alive(car)) {  // got out or changed car: leave the old one as it was built
        show(false);
        car = refOf(v); cam = screen = {0, -1}; shown = false; navCams.clear(); navNext = 0;
        if (!v) return;
        struct { uintptr_t cls; uintptr_t data; int num, max; } q = {cScene, 0, 0, 0};
        api->process_event(v, fCompsByClass, &q);
        for (int i = 0; q.data && i < q.num && i < 512; i++) {
            uintptr_t c = get<uintptr_t>(q.data + 8ull * i);
            if (!c) continue;
            std::string n = objName(c);
            if (n.rfind("QX_BoatCamScreen", 0) == 0) continue;
            if (n.rfind("QX_BoatCam_", 0) == 0) { navCams.push_back(refOf(c)); continue; }
            if (n.rfind("QX_RearCamScreen", 0) == 0) screen = refOf(c);
            else if (n.rfind("QX_RearCam", 0) == 0) cam = refOf(c);
        }
        if (alive(cam) && oSource >= 0) *(uint8_t*)(cam.o + oSource) = 1;   // SCS_SceneColorHDRNoAlpha: the raw light, exposed with the driver's own view (the finished picture is white by day)
        if (alive(cam) && alive(screen)) MT_LOG("rear camera on %s", objName(classOf(v)).c_str());
        if (!navCams.empty()) MT_LOG("%zu navigation camera(s) on %s", navCams.size(), objName(classOf(v)).c_str());
        for (auto& c : navCams) {  // 2026-11-13: the ship's monitor bar showed nothing after the cameras moved -- which target each draws into
            uintptr_t rt = oTarget >= 0 ? get<uintptr_t>(c.o + oTarget) : 0;
            MT_LOG("  %s -> %s", objName(c.o).c_str(), rt ? objName(rt).c_str() : "NO TextureTarget: it draws nowhere");
        }
    }
    bool navOn = !navCams.empty() && engineOn(v);
    static int navWas = -1;
    if ((int)navOn != navWas && !navCams.empty()) { navWas = navOn; MT_LOG("navigation cameras %s", navOn ? "capturing (engine on)" : "stopped (engine off)"); }
    if (navOn)
        for (int k = 0; k < 2 && k < (int)navCams.size(); k++) {
            Ref& c = navCams[navNext++ % navCams.size()];
            if (alive(c)) api->process_event(c.o, fCapture, nullptr);
        }
    if (!driving || !alive(cam) || !alive(screen)) return;
    bool r = reversing(v);
    show(r);
    if (r) api->process_event(cam.o, fCapture, nullptr);
}

static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    cVeh = api->find_object("Class", "MTVehicle", "/Script/MotorTown");
    cScene = api->find_object("Class", "SceneComponent", "/Script/Engine");
    fPawn = api->find_object("Function", "GetPlayerPawn", "GameplayStatics");
    gameplayCDO = api->find_object("GameplayStatics", "Default__GameplayStatics", "/Script/Engine");
    fCompsByClass = api->find_object("Function", "K2_GetComponentsByClass", "Actor");
    fCapture = api->find_object("Function", "CaptureScene", "SceneCaptureComponent2D");
    if (uintptr_t cCap = api->find_object("Class", "SceneCaptureComponent2D", "/Script/Engine")) oTarget = off(cCap, "TextureTarget");
    if (uintptr_t cBase = api->find_object("Class", "SceneCaptureComponent", "/Script/Engine")) oSource = off(cBase, "CaptureSource");
    fSetVis = api->find_object("Function", "SetVisibility", "SceneComponent");
    fParent = api->find_object("Function", "GetAttachParentActor", "Actor");
    fIgnition = api->find_object("Function", "IsIgnitionOn", "MTEngineComponent");
    if (fIgnition) oIgnRet = off(fIgnition, "ReturnValue");
    uintptr_t cT = api->find_object("Class", "MHTransmissionComponent", "/Script/MotorTown");
    uintptr_t sP = api->find_object("ScriptStruct", "MHTransmissionProperty", "/Script/MotorTown");
    if (cVeh) { oTrans = off(cVeh, "TransmissionComponent"); oEngComp = off(cVeh, "EngineComponent"); }
    if (cT && sP) { oGear = off(cT, "CurrentGear"); int tp = off(cT, "TransmissionProperty"), g = off(sP, "Gears"); oGears = tp >= 0 && g >= 0 ? tp + g : -1; }
    if (!cVeh || !cScene || !fPawn || !gameplayCDO || !fCompsByClass || !fCapture || !fSetVis || oTrans < 0 || oGear < 0 || oGears < 0) {
        MT_LOG("FAILED: functions or fields not found -- no rear camera");
        return 0;
    }
    int fps = (int)iniNum(INI, L"RearCam", L"Fps", 30);
    DWORD wait = 1000 / (fps < 5 ? 5 : fps > 60 ? 60 : fps);
    MT_LOG("Rear Cam ready (%d fps while reversing)", 1000 / (int)wait);
    for (;;) {
        if (api->stopping()) return 0;   // the game is closing: this thread ends with it
        if (api->game_thread_ready() && !InterlockedCompareExchange(&queued, 1, 0)) api->run_on_game_thread(tick, nullptr);
        Sleep(wait);
    }
}

#ifdef REARCAM_PART   // built into mt_plugin_BoaterTown.dll (23 Dec 2026, the user): sea.cpp calls this
extern "C" int RearCamInit(const MtApi* a) {
#else
extern "C" __declspec(dllexport) int PluginInit(const MtApi* a) {
#endif
    if (!attach(a)) return 1;
    if (iniDisabled(INI)) return 0;
    CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr));
    return 0;
}
}  // namespace rearcam
