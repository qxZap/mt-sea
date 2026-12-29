// The weather radar's page, from mt_plugin_StormWeather.dll (29 Dec 2026), so another panel can show it as one of its pages.
// Call it once a frame from inside AHUD.ReceiveDrawHUD, only while the page is on screen, with the cursor already shown:
//     const int r = btRadarPage(canvas, hud, W, H, vehicle);   // -1 = that plugin is not there
//     if (r & BT_RADAR_CLOSE) ...  if (r & BT_RADAR_BACK) ...
// The page draws its own window (title bar with Back and X), reads the mouse and the wheel itself, and can be dragged by its title bar.
#pragma once
#include <windows.h>
#include <cstdint>
enum { BT_RADAR_CLOSE = 1, BT_RADAR_BACK = 2 };
typedef int (*BtRadarPageFn)(uintptr_t canvas, uintptr_t hud, double W, double H, uintptr_t vehicle);

inline BtRadarPageFn btRadarFn() {
    static BtRadarPageFn fn = nullptr; static ULONGLONG at = 0; const ULONGLONG t = GetTickCount64();
    if (!fn && (!at || t - at > 5000)) { at = t; if (HMODULE m = GetModuleHandleW(L"mt_plugin_StormWeather.dll")) fn = (BtRadarPageFn)GetProcAddress(m, "BT_RadarPage"); }
    return fn;
}
