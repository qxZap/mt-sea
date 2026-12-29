// Owner Share -- the boats' owner profit share (24 Nov 2026, the user: every boat at 80%).
//
// The vehicle HUD (VehicleInfoWidget's OwnerProfitShare) shows the vehicle's OWN profit share: the part
// of the earnings that goes to the vehicle's owner. The game computes it from its balance table --
// base by vehicle type plus the price x 1e-6 (a Truck is 0.3 + price/1e6, so 40% at a price of
// 100,000) -- and keeps it in the vehicle's owner setting (MTVehicleOwnerSetting), which is what the
// HUD reads and what the save stores. There is no row field for it: the number is the game's, from
// the price.
//
// Here that float is written to 0.8 on every boat the player owns or rents, so the HUD reads 80%.
// The write is repeated, because the game recomputes the value whenever it saves the vehicle.
//
// Its own file and its own scan: boats.cpp belongs to the crash agent (24 Nov 2026), and this file
// touches none of it. sea.cpp starts it, in two lines:
//
//     extern "C" int OwnerShareInit(const MtApi* a);   // above PluginInit
//     OwnerShareInit(a);                               // in PluginInit
//
// Settings: plugins\boats.ini, [OwnerShare] Disabled (1 = off), Share (0..1, default 0.8).
// The log (plugins\mt_plugin_Sea.log) says what it found: one line per boat with the owner state
// and the share the game holds, and one line when it writes 80%.

#include <string>
#include <unordered_map>
#include <vector>
#include "../include/mt_plugin.hpp"

using namespace mt;

namespace {

const wchar_t* INI = L"boats.ini";
float kShare = 0.8f;

uintptr_t cVeh = 0;
int oSet = -1;      // MTVehicle::Net_VehicleOwnerSetting
int oShare = -1;    // MTVehicleOwnerSetting::VehicleOwnerProfitShare
int oOwner = -1;    // MTVehicle::Net_OwnerCharacterId
int oOwnPS = -1;    // MTVehicle::Net_OwnerPlayerState
int oRental = -1;   // MTVehicle::RentalComponent

std::vector<std::string> words;   // the boat class-name words (the Boats plugin's own list)
std::unordered_map<uintptr_t, bool> isBoatCls;   // class -> is it a boat?

std::string lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }

// The class-name words the Boats plugin uses ([Boats] Vehicles): a class whose name holds one of them
// is a boat. Read from the same ini, so one list rules both halves.
void readWords() {
    std::wstring buf = iniGet(INI, L"Boats", L"Vehicles");
    if (buf.empty()) buf = L"tugboat|ferry|boat_|ship_|containership|grain|tanker|sub_";
    std::string w;
    for (const wchar_t* c = buf.c_str();; c++) {
        if (!*c || *c == L'|') { if (!w.empty()) words.push_back(lower(w)); w.clear(); if (!*c) break; }
        else w += (char)*c;
    }
}

bool boatClass(uintptr_t cls) {
    auto it = isBoatCls.find(cls);
    if (it != isBoatCls.end()) return it->second;
    std::string n = lower(objName(cls));
    bool boat = false;
    for (auto& w : words) if (!w.empty() && n.find(w) != std::string::npos) { boat = true; break; }
    isBoatCls[cls] = boat;
    return boat;
}

// The player owns the vehicle (a character id or a player state is set) or rents it (a rental
// component). A boat at a dealer bay has none of them and is left alone.
bool ownedByPlayer(uintptr_t v) {
    if (oOwnPS >= 0 && get<uintptr_t>(v + oOwnPS)) return true;
    if (oOwner >= 0) {
        unsigned char id[16] = {0};
        if (rd(v + oOwner, id, 16)) {
            for (int i = 0; i < 16; i++) if (id[i]) return true;
        }
    }
    if (oRental >= 0 && get<uintptr_t>(v + oRental)) return true;
    return false;
}

// The boats the Boats half lists (its 5 s scan of the object array, the same [Boats] Vehicles words). Until 28 Nov
// 2026 this walked 8,192 objects of the array every call (50 a second) to find them itself: ~1.1% of the game thread
// (moretuning-1e's sampler, Sea+0x5980 under this function). The game thread only: the objects are the game's.
}  // namespace
extern "C" int SeaListedBoats(uintptr_t* out, int cap);   // boats.cpp
namespace {
void apply(void*) {
    static std::unordered_map<uintptr_t, int> said;   // vehicle -> the share we last set
    if (!cVeh || oSet < 0 || oShare < 0) return;
    uintptr_t boats[256];
    const int nb = SeaListedBoats(boats, 256);
    for (int i = 0; i < nb; i++) {
        uintptr_t o = boats[i];
        uintptr_t c = classOf(o);
        if (!c || !api->is_a(c, cVeh)) continue;
        if (!boatClass(c)) continue;
        // once per boat: what the game says about its owner, and the share it holds
        if (!said.count(o)) {
            said[o] = -1;   // logged once; -1 = "seen, nothing set yet"
            unsigned char id[16] = {0};
            bool hasId = oOwner >= 0 && rd(o + oOwner, id, 16) != 0;
            for (int k = 0; k < 16; k++) hasId = hasId && id[k] != 0;
            MT_LOG("owner share %s: owner-char %s owner-PS %s rental %s share now %.0f%%",
                   objName(c).c_str(), hasId ? "yes" : "no",
                   oOwnPS >= 0 && get<uintptr_t>(o + oOwnPS) ? "yes" : "no",
                   oRental >= 0 && get<uintptr_t>(o + oRental) ? "yes" : "no",
                   get<float>(o + oSet + oShare, -1.f) * 100);
        }
        if (!ownedByPlayer(o)) continue;
        uintptr_t at = o + oSet + oShare;
        float now = get<float>(at, -1.f);
        if (now == kShare) continue;
        float want = kShare;
        if (!wr(at, &want, sizeof want)) continue;
        int& was = said[o];
        if (was != (int)(kShare * 1000)) {
            was = (int)(kShare * 1000);
            MT_LOG("owner share %s: %.0f%% -> %.0f%%", objName(c).c_str(), now * 100, kShare * 100);
        }
    }
}

DWORD WINAPI pump(LPVOID) {
    for (;;) {
        if (api->stopping()) return 0;
        if (api->game_thread_ready()) api->run_on_game_thread(apply, nullptr);
        Sleep(20);
    }
}

DWORD WINAPI setup(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    for (int i = 0; i < 300 && !cVeh; i++) {
        cVeh = api->find_object("Class", "MTVehicle", "/Script/MotorTown");
        if (!cVeh) Sleep(500);
    }
    if (!cVeh) { MT_LOG("owner share: no MTVehicle class -- off"); return 0; }
    oSet = off(cVeh, "Net_VehicleOwnerSetting");
    oOwner = off(cVeh, "Net_OwnerCharacterId");
    oOwnPS = off(cVeh, "Net_OwnerPlayerState");
    oRental = off(cVeh, "RentalComponent");
    // the float inside the owner setting: resolved through the struct's own reflection
    uintptr_t st = api->find_object("ScriptStruct", "MTVehicleOwnerSetting", "/Script/MotorTown");
    if (st) oShare = off(st, "VehicleOwnerProfitShare");
    if (oShare < 0) {
        // shortcut: {bool bLocked; TEnumAsByte DriveAllowedPlayers; TArray LevelRequirementsToDrive;
        // float VehicleOwnerProfitShare} -> the float sits at +24. Upgrade when the struct is found.
        oShare = 24;
        MT_LOG("owner share: the struct was not found, using the assumed offset 24");
    }
    readWords();
    MT_LOG("owner share: ready (share %.0f%%, set %d, float %d, %zu class word(s))", kShare * 100, oSet, oShare, words.size());
    if (oSet < 0) { MT_LOG("owner share: no Net_VehicleOwnerSetting -- off"); return 0; }
    CloseHandle(CreateThread(nullptr, 0, pump, nullptr, 0, nullptr));
    return 0;
}

}  // namespace

// Started from sea.cpp's PluginInit: one line, in a file the crash agent does not own.
extern "C" int OwnerShareInit(const MtApi* a) {
    if (!attach(a)) return 1;
    if (iniDisabled(INI)) return 0;
    if (iniInt(INI, L"OwnerShare", L"Disabled", 0) != 0) return 0;
    kShare = (float)iniNum(INI, L"OwnerShare", L"Share", 0.8);
    if (kShare < 0 || kShare > 1) kShare = 0.8f;
    CloseHandle(CreateThread(nullptr, 0, setup, nullptr, 0, nullptr));
    return 0;
}
