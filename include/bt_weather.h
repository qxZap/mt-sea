// BT_WeatherAt -- the wind and the weather at a place, from mt_plugin_StormWeather.dll (26 Dec 2026), for any other plugin.
// No link dependency: btWeather() finds the export at run time and returns false when that plugin is not installed or is off.
//     BtWeather w; if (btWeather(x, y, z, w)) { velocity -= w.wind; heading += w.compassErr; }
// Thread-safe, no engine calls, about 1 us. Positions in world cm; north = -Y, east = +X.
#pragma once
#include <windows.h>

struct BtWeather {
    unsigned size;        // sizeof(BtWeather), filled by the caller
    double wind[3];       // cm/s, the direction the air moves (gusts and turbulence included)
    double speed;         // m/s, horizontal, now
    double mean;          // m/s without the gusts
    double gust;          // m/s, the strongest gusts now
    double fromDeg;       // compass bearing the wind comes FROM (0 = north, 90 = east)
    double turbulence;    // m/s, size of the bumps
    double storm;         // 0..1 how deep in a thunderstorm
    double fog;           // 0..1 how deep in a fog bank
    double jam;           // 0..1 instruments unreliable: 0 fine, 1 useless (compass, radar, maps, GPS)
    double compassErr;    // degrees to ADD to any compass heading (0 while jam is 0)
    double upset[3];      // deg/s the air rolls (right +), pitches (nose up +), yaws (right +) an aircraft; 0 outside storms (27 Dec 2026)
    double rain;          // 0..1 how hard it rains: under 0.45 the light to medium rain round a storm, over it a storm's core (29 Dec 2026)
};
struct BtStorm { double x, y, radius, strength, toward; };   // world cm, m, 0..1, radians: travels (sin, -cos)
typedef int (*BtStormsFn)(BtStorm* out, int cap);             // export BT_Storms: the storms' violent cores alive now, the nearest to the player first
typedef int (*BtWeatherAtFn)(double x, double y, double z, BtWeather* out);

inline bool btWeather(double x, double y, double z, BtWeather& w) {
    static BtWeatherAtFn fn = nullptr; static ULONGLONG at = 0;
    if (!fn) {   // plugins load in any order: look again every 5 s
        const ULONGLONG t = GetTickCount64();
        if (at && t - at < 5000) return false;
        at = t;
        if (HMODULE m = GetModuleHandleW(L"mt_plugin_StormWeather.dll")) fn = (BtWeatherAtFn)GetProcAddress(m, "BT_WeatherAt");
        if (!fn) return false;
    }
    w.upset[0] = w.upset[1] = w.upset[2] = 0;   // an older Storm Weather leaves them alone
    w.rain = 0; w.size = sizeof w;
    return fn(x, y, z, &w) != 0;
}
