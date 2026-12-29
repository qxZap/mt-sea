// #day / #night in chat (25 Dec 2026, explore3) -- part of mt_plugin_BoaterTown.dll, included by sea.cpp, started with
// chattime::ChatTimeInit(a). Settings: plugins\boater_town.ini [ChatTime] Disabled, DayHour (12), NightHour (0).
//
// The typed line is read where Coordinates proved it arrives on 0.7.21: the chat box's OnTextCommitted (W_Chat_C; every
// one of its 176 logged commands came that way). The clock is set the way Time Keys does it (tested 12 Nov):
// MotorTownPlayerController.ClientSetTimeOfDay(hour, Speed, Day) with the world's own Speed (MTTimeOfDayConfig) and Day
// (MTSunSky), so only the hour changes and the clock runs on. Queued to the next game tick, never run inside the chat
// callback (a ProcessEvent: the re-entrancy that crashed Suspension Tuning, 17 Nov). The line is kept off the server
// (ServerSendChat blocked for exactly these two words), so nobody else sees it.
// shortcut: sets this machine's clock; single player and a listen host set the real one, a client on someone else's server
// gets the server's clock back with its next sync. A server-side command would need the server's plugin.
#pragma once
#include <cwctype>
#include <string>
#include "../include/mt_plugin.hpp"

namespace chattime {
using namespace mt;

static const wchar_t* TINI = L"boater_town.ini";
static double kDayHour = 12, kNightHour = 0;
static uintptr_t fToStr, txtCDO, fOwner, fSet, cTod, cSky, cPC;
static int oCfg = -1, oSpeed = -1, oDay = -1;
static volatile LONG wantHour = -1;
static uintptr_t wantPC;
static ULONGLONG lastAt;

struct FStr { wchar_t* d; int n, m; };
// "#day" / "#night" (any case, spaces round it) -> the hour, else -1
static double hourOf(std::wstring t) {
    while (!t.empty() && iswspace(t.back())) t.pop_back();
    size_t s = 0; while (s < t.size() && iswspace(t[s])) s++;
    t = t.substr(s);
    for (auto& c : t) c = (wchar_t)towlower(c);
    return t == L"#day" ? kDayHour : t == L"#night" ? kNightHour : -1;
}
static std::wstring textOf(const unsigned char* ftext) {
    const int i = off(fToStr, "InText"), r = off(fToStr, "ReturnValue");
    if (!fToStr || !txtCDO || i < 0 || r <= i) return L"";
    alignas(16) unsigned char p[0x40] = {0};
    memcpy(p + i, ftext, r - i);
    api->process_event(txtCDO, fToStr, p);
    FStr s; memcpy(&s, p + r, sizeof s);
    if (!s.d || s.n < 1 || s.n > 200) return L"";
    return std::wstring(s.d, s.n - 1);   // shortcut: the returned FString's buffer is not freed (a few bytes per typed command)
}
static void setClock(void*) {
    const LONG h = InterlockedExchange(&wantHour, -1);
    if (h < 0 || !wantPC || !fSet) return;
    // the world's clock speed and day: one walk over the objects, only when a command is typed
    uintptr_t cfg = 0, sky = 0;
    for (int i = 0, n = api->num_objects(); i < n && !(cfg && sky); i++) {
        const uintptr_t o = api->object(i);
        if (!o || isCDO(o)) continue;
        const uintptr_t c = classOf(o);
        if (!cfg && cTod && api->is_a(c, cTod)) cfg = o; else if (!sky && cSky && api->is_a(c, cSky)) sky = o;
    }
    const float speed = cfg && oCfg >= 0 && oSpeed >= 0 ? get<float>(cfg + oCfg + oSpeed) : -1;
    if (speed < 0) { MT_LOG("chat time: the clock speed was not found -- nothing set (it would change how fast time runs)"); return; }
    const int day = sky && oDay >= 0 ? get<int>(sky + oDay) : 0;
    alignas(16) unsigned char p[0x40] = {0};
    const float tod = (float)h;
    const int aT = off(fSet, "TimeOfDay"), aS = off(fSet, "Speed"), aD = off(fSet, "Day");
    if (aT >= 0 && aS >= 0 && aD >= 0) { memcpy(p + aT, &tod, 4); memcpy(p + aS, &speed, 4); memcpy(p + aD, &day, 4); }
    else { struct { float tod, speed; int day; } q = {tod, speed, day}; memcpy(p, &q, sizeof q); }   // Time Keys' layout
    api->process_event(wantPC, fSet, p);
    MT_LOG("chat time: clock set to %02ld:00 (speed %.3f, day %d)", h, speed, day);
}
// the chat box: OnTextCommitted(Text, CommitMethod) on W_Chat_C
static int onCommit(uintptr_t self, uintptr_t func, void* parms, void*) {
    if (objName(classOf(self)).find("Chat") == std::string::npos) return 0;
    for (uintptr_t pr = get<uintptr_t>(func + L().struct_child_props); pr; pr = get<uintptr_t>(pr + L().field_next)) {
        if (name(get<uint32_t>(get<uintptr_t>(pr + 8))) != "TextProperty") continue;
        const double h = hourOf(textOf((const unsigned char*)parms + get<int32_t>(pr + L().field_offset)));
        if (h < 0) return 0;
        if (GetTickCount64() - lastAt < 1500) return 0;   // the same line through a second commit (focus lost after Enter)
        lastAt = GetTickCount64();
        uintptr_t pc = 0;
        if (fOwner) { alignas(16) unsigned char q[0x20] = {0}; api->process_event(self, fOwner, q); pc = get<uintptr_t>((uintptr_t)q + off(fOwner, "ReturnValue")); }
        if (!pc || !api->is_a(classOf(pc), cPC)) { MT_LOG("chat time: no player controller for the chat box"); return 0; }
        wantPC = pc; InterlockedExchange(&wantHour, (LONG)h);
        api->run_on_game_thread(setClock, nullptr);
        return 0;
    }
    return 0;
}
// keep the two words off the server
static int onSend(uintptr_t, uintptr_t func, void* parms, void*) {
    for (const char* n : {"Message", "Msg", "Text", "ChatMessage", "InMessage", "Str"}) {
        const int o = api->field_offset(func, n);
        if (o < 0) continue;
        FStr s; memcpy(&s, (char*)parms + o, sizeof s);
        if (!s.d || s.n < 2 || s.n > 200) return 0;
        return hourOf(std::wstring(s.d, s.n - 1)) >= 0 ? 1 : 0;
    }
    return 0;
}
static DWORD WINAPI run(LPVOID) {
    if (!api->wait_engine(INFINITE)) return 0;
    fToStr = api->find_object("Function", "Conv_TextToString", "KismetTextLibrary");
    txtCDO = api->find_object("KismetTextLibrary", "Default__KismetTextLibrary", "/Script/Engine");
    fOwner = api->find_object("Function", "GetOwningPlayer", "Widget");   // declared on UWidget; "UserWidget" never matched (26 Dec)
    fSet = api->find_object("Function", "ClientSetTimeOfDay", "MotorTownPlayerController");
    cPC = api->find_object("Class", "MotorTownPlayerController", "/Script/MotorTown");
    cTod = api->find_object("Class", "MTTimeOfDayConfig", "/Script/MotorTown");
    cSky = api->find_object("Class", "MTSunSky", "/Script/MotorTown");
    if (cTod) oCfg = off(cTod, "TimeOfDayConfig");
    if (uintptr_t sP = api->find_object("ScriptStruct", "MTTimeOfDayConfigParams", "/Script/MotorTown")) oSpeed = off(sP, "Speed");
    if (cSky) oDay = off(cSky, "Day");
    if (!fToStr || !txtCDO || !fOwner || !fSet || !cPC) { MT_LOG("chat time: FAILED, not found: %s%s%s%s%s-- no #day / #night", fToStr ? "" : "Conv_TextToString ", txtCDO ? "" : "KismetTextLibrary ", fOwner ? "" : "GetOwningPlayer ", fSet ? "" : "ClientSetTimeOfDay ", cPC ? "" : "PlayerController "); return 0; }
    // the chat widget's function exists only once its blueprint loaded: retry until it registers
    static const char* const commit[] = {"OnTextCommitted"}, *const send[] = {"ServerSendChat"};
    bool c = false, s = false;
    while (!api->stopping() && !(c && s)) {
        if (!c) c = api->watch_functions(commit, 1, onCommit, nullptr) != 0;
        if (!s) s = api->watch_functions(send, 1, onSend, nullptr) != 0;
        if (!(c && s)) Sleep(5000);
    }
    MT_LOG("chat time ready: #day = %02.0f:00, #night = %02.0f:00", kDayHour, kNightHour);
    return 0;
}
inline int ChatTimeInit(const MtApi* a) {
    if (!attach(a)) return 1;
    if (iniNum(TINI, L"ChatTime", L"Disabled", 0) != 0) return 0;
    kDayHour = iniNum(TINI, L"ChatTime", L"DayHour", kDayHour);
    kNightHour = iniNum(TINI, L"ChatTime", L"NightHour", kNightHour);
    CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr));
    return 0;
}

}  // namespace chattime
