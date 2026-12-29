// Boater Town -- everything boat- and water-related in one plugin, as plugins\mt_plugin_BoaterTown.dll (30 Nov 2026,
// the user: ONE plugin): the Sea half (swim, boats, subs, the dash, sea life, wave zones, wakes, owner share), Boater
// Town (delivery points, pontoons, water garages: boater_town.cpp) and Water Physics (ordinary cars: water_physics.cpp).
// Each keeps its own ini file and sections (swim.ini, boats.ini, boater_town.ini + boatertown_points.ini,
// water_physics.ini) and can be switched off on its own. The log is one: plugins\logs\BoaterTown\.
// The water materials stay in Crisp Sky.
//
// Until then: Sea -- swimming and boats in one plugin, as plugins\mt_plugin_Sea.dll.
//
// 2026-11-15, the user: merge the Swim and Boats plugins into one DLL. They share the sea's height model
// (plugins\sea_waves.hpp -- one wave list, one clock, one drawn water level), and in one DLL that state is one
// instead of two: the swim's waves and the boats' waves are the same numbers, and the sea is scanned once.
//
// The two halves keep their own settings files and their own ini sections: plugins\swim.ini [Swim] and
// plugins\boats.ini [Boats], exactly as before. Each half can still be switched off on its own.

#include "../include/mt_plugin.hpp"
#include "suits.hpp"   // the Boater Town wetsuit and diving suit (22 Dec 2026)
// climb_winch.hpp moved to mt_plugin_Explore.dll (25 Dec 2026: Explorer content is self-contained)
#include "chat_time.hpp"     // 25 Dec 2026: #day / #night typed in chat ([ChatTime] in boater_town.ini)
#include "sea_export.hpp"    // 29 Dec 2026: BT_SeaAt, wave height and drift at a place, for the weather radar
#include "exhaust_follow.hpp"   // 28 Dec 2026: smoke, flames and sound leave by the fitted part's pipes (boater_town.ini [ExhaustFollow])

namespace swim {
int SwimInit(const MtApi* a);
}
namespace boats {
int BoatsInit(const MtApi* a);
}
extern "C" int OwnerShareInit(const MtApi* a);   // plugins\owner_share.cpp: the boats' owner profit share
extern "C" int BoaterTownInit(const MtApi* a);   // plugins\boater_town.cpp: delivery points, pontoons, water garages
extern "C" int WaterPhysicsInit(const MtApi* a); // plugins\water_physics.cpp: ordinary cars in the water
extern "C" int RentalGraceInit(const MtApi* a);  // plugins\rental_grace.cpp: rentals at sea are not ended under you
extern "C" int PerformanceTownInit(const MtApi* a);   // plugins\performance.cpp (/DPERFORMANCE_PART): off when mt_plugin_PerformanceTown.dll is installed
extern "C" int RearCamInit(const MtApi* a);   // plugins\rear_cam.cpp (/DREARCAM_PART): off when mt_plugin_RearCam.dll is installed

// 15 Dec 2026, the user: ONE plugin. The DLLs these parts used to ship as may still sit in plugins\; the loader would run
// them too and every watch and detour would fire twice. A part whose old DLL is there stays off and says so.
static bool oldDllThere(const wchar_t* name) {
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCWSTR)&oldDllThere, &self);
    wchar_t p[MAX_PATH];
    DWORD n = GetModuleFileNameW(self, p, MAX_PATH);
    while (n && p[n - 1] != L'\\') n--;
    if (!n || n + wcslen(name) >= MAX_PATH) return false;
    wcscpy_s(p + n, MAX_PATH - n, name);
    if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES) return false;
    MT_LOG("%ls is still in plugins\\: its part stays off here (delete that file, it is inside this plugin now)", name);
    return true;
}

#include "map_join.hpp"
#include "mangalia_traffic.hpp"   // 23 Dec 2026: Mangalia's AI traffic stays in Mangalia (boater_town.ini [Traffic])
// 23 Dec 2026: a client with the island joins a vanilla server -- the island's MOD cells are not reported to a server that
// lacks them (map_join.hpp); a host with the island marks its server message so island clients report them there.
// The mod list (CustomPak.ini [CustomPakStateV2]) says this pak is switched off: PakN.StableKey=<...>/<pak>, PakN.UserEnabled=False
static bool pakSwitchedOff(const char* pak) {
    char la[MAX_PATH]; if (!GetEnvironmentVariableA("LOCALAPPDATA", la, MAX_PATH)) return false;
    FILE* f = fopen((std::string(la) + "\\MotorTown\\Saved\\Config\\Windows\\CustomPak.ini").c_str(), "r");
    if (!f) return false;
    char line[1024]; std::string key; bool off = false;
    while (fgets(line, sizeof line, f)) {
        std::string l(line); while (!l.empty() && (l.back() == '\n' || l.back() == '\r')) l.pop_back();
        size_t dot = l.find('.'), eq = l.find('=');
        if (l.rfind("Pak", 0) != 0 || dot == std::string::npos || eq == std::string::npos) continue;
        std::string id = l.substr(0, dot), field = l.substr(dot + 1, eq - dot - 1), v = l.substr(eq + 1);
        if (field == "StableKey" && v.size() >= strlen(pak) && v.compare(v.size() - strlen(pak), std::string::npos, pak) == 0) key = id;
        if (field == "UserEnabled" && id == key && v == "False") off = true;
    }
    fclose(f);
    return off;
}
static DWORD WINAPI mapThread(LPVOID) {
    // the island is loaded when its pak is in Content\Paks (client release pak or the server cook)
    wchar_t exe[MAX_PATH]; DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring d(exe, n); for (int up = 0; up < 3 && d.rfind(L'\\') != std::wstring::npos; up++) d.resize(d.rfind(L'\\'));
    d += L"\\Content\\Paks\\";   // <game>\MotorTown\Binaries\Win64\x.exe -> <game>\MotorTown\Content\Paks
    mapjoin::hostHasIsland = (GetFileAttributesW((d + L"qxZap_BoaterTown_P.pak").c_str()) != INVALID_FILE_ATTRIBUTES && !pakSwitchedOff("qxzap_boatertown_p.pak"))
                          || GetFileAttributesW((d + L"Arini_Server_P.pak").c_str()) != INVALID_FILE_ATTRIBUTES;
    MT_LOG("map: island pak %s", mapjoin::hostHasIsland ? "found -- a host marks its server" : "not found");
    if (!mt::api->wait_engine(INFINITE) || !mapjoin::start()) return 0;
    const bool server = wcsstr(exe, L"MotorTownServer") && mapjoin::hostHasIsland;
    for (;; Sleep(1000)) if (server || !mapjoin::held.empty()) mt::api->run_on_game_thread(server ? mapjoin::markServer : mapjoin::check, nullptr);
}

extern "C" __declspec(dllexport) int PluginInit(const MtApi* a) {
    if (!mt::attach(a)) return 1;   // an older loader: every part would refuse it anyway
    bool oldSea = oldDllThere(L"mt_plugin_Sea.dll");
    int s = oldSea || oldDllThere(L"mt_plugin_Swim.dll") ? 0 : swim::SwimInit(a);
    int b = oldSea || oldDllThere(L"mt_plugin_Boats.dll") ? 0 : boats::BoatsInit(a);
    if (!oldSea) OwnerShareInit(a);   // the boats' owner profit share
    int t = BoaterTownInit(a);
    int w = oldDllThere(L"mt_plugin_WaterPhysics.dll") ? 0 : WaterPhysicsInit(a);
    int r = oldDllThere(L"mt_plugin_RentalGrace.dll") ? 0 : RentalGraceInit(a);
    if (r) MT_LOG("rental grace: could not start");
    if (PerformanceTownInit(a)) MT_LOG("performance: could not start");
    if (!oldDllThere(L"mt_plugin_RearCam.dll") && RearCamInit(a)) MT_LOG("rear cam: could not start");
    if (suits::SuitsInit(a)) MT_LOG("suits: could not start");
    if (!oldDllThere(L"mt_plugin_MangaliaTraffic.dll")) mangtraffic::start();
    if (chattime::ChatTimeInit(a)) MT_LOG("chat time: could not start");
    if (exfollow::start()) MT_LOG("exhaust follow: could not start");
    if (mt::iniNum(L"boater_town.ini", L"MapJoin", L"HoldBackMapCells", 1) != 0) CreateThread(nullptr, 0, mapThread, nullptr, 0, nullptr);
    if (t || w) MT_LOG("boater town: a part could not start (boater town %d, water physics %d)", t, w);
    // A half that is switched off returns 0 (nothing to start); a half that could not start returns 1. One half
    // failing must not take the other down with it.
    if (s || b) MT_LOG("sea: a part of the plugin could not start (swim %d, boats %d)", s, b);
    return 0;
}
