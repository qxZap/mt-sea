// The weather map as a page of the Deck Control Unit panel (29 Dec 2026). mt_plugin_StormWeather.dll draws it (include/bt_radar.h);
// without that plugin, or while its pictures are not installed, the button is not there and nothing changes.
#pragma once
#include "../include/bt_radar.h"

namespace deckui {
static double radarNo = -1e9;   // when the page last said it cannot draw
static bool radarThere() { return btRadarFn() && fabs(now_s - radarNo) >= 10; }
static void radarButton(double x1, double y0, double sc = 0.8) {   // in the title bar, left of the X, or of Back on an attachment's page; screen px
    if (radarThere()) button(x1 - 104 * K, y0, x1, y0 + 38 * K, "Weather", 0, H_RADAR, 0, sc);
}
static bool radarDraw(uintptr_t cv, uintptr_t hud, double W, double H) {   // true = the page has drawn this frame
    if (!radarOn) return false;
    const BtRadarPageFn f = btRadarFn(); const int r = f ? f(cv, hud, W, H, boat.o) : -1;
    if (r < 0) { radarOn = false; radarNo = now_s; MT_LOG("deck controls: the weather page cannot be drawn%s", f ? " (see the StormWeather log)" : ""); return false; }
    if (r & BT_RADAR_BACK) radarOn = false;
    if (r & BT_RADAR_CLOSE) setOpen(false);
    return true;
}
}  // namespace deckui
