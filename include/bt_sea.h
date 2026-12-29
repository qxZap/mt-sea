// BT_SeaAt -- the sea at a place, from mt_plugin_BoaterTown.dll (29 Dec 2026), for any other plugin: how high the waves are and
// where the water moves. The numbers are the ones the water is drawn with and boats float on (sea_waves.hpp).
//     BtSea s; if (btSea(x, y, s) && !s.land) ... s.height, s.driftX, s.driftY
// No link dependency; false while Boater Town is not installed or its sea maps are not loaded. GAME THREAD only. x, y in world cm; north = -Y.
#pragma once
#include <windows.h>

struct BtSea {
    unsigned size;           // sizeof(BtSea), filled by the caller
    int land;                // 1 = land here (no water)
    double height;           // m, crest to trough of the bigger waves (the mean of the highest third), storms included
    double driftX, driftY;   // cm/s, where the water itself moves at the surface (east, south)
};
typedef int (*BtSeaAtFn)(double x, double y, BtSea* out);

inline bool btSea(double x, double y, BtSea& s) {
    static BtSeaAtFn fn = nullptr; static ULONGLONG at = 0;
    if (!fn) {
        const ULONGLONG t = GetTickCount64(); if (at && t - at < 5000) return false;
        at = t;
        if (HMODULE m = GetModuleHandleW(L"mt_plugin_BoaterTown.dll")) fn = (BtSeaAtFn)GetProcAddress(m, "BT_SeaAt");
        if (!fn) return false;
    }
    s.size = sizeof s; return fn(x, y, &s) != 0;
}
