// Sea -- swimming and boats in one plugin, as plugins\mt_plugin_Sea.dll.
//
// 2026-11-15, the user: merge the Swim and Boats plugins into one DLL. They share the sea's height model
// (plugins\sea_waves.hpp -- one wave list, one clock, one drawn water level), and in one DLL that state is one
// instead of two: the swim's waves and the boats' waves are the same numbers, and the sea is scanned once.
//
// The two halves keep their own settings files and their own ini sections: plugins\swim.ini [Swim] and
// plugins\boats.ini [Boats], exactly as before. Each half can still be switched off on its own.

#include "../include/mt_plugin.hpp"

namespace swim {
int SwimInit(const MtApi* a);
}
namespace boats {
int BoatsInit(const MtApi* a);
}

extern "C" __declspec(dllexport) int PluginInit(const MtApi* a) {
    int s = swim::SwimInit(a);
    int b = boats::BoatsInit(a);
    // A half that is switched off returns 0 (nothing to start); a half that could not start returns 1. One half
    // failing must not take the other down with it.
    if (s || b) MT_LOG("sea: a part of the plugin could not start (swim %d, boats %d)", s, b);
    return 0;
}
