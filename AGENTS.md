# AGENTS.md -- Sea

A native Motor Town plugin: one DLL loaded by
[Plugin Loader](https://github.com/qxZap/mt-plugin-loader). Source is `plugins/sea.cpp`
(the entry point) with `plugins/swim.cpp` and `plugins/boats.cpp` as its two halves,
and `plugins/sea_waves.hpp` as the sea model they share. `include/` is a copy of the
loader's headers; refresh it from mt-plugin-loader when the api version changes.

## Build and test

`build.bat` (MSVC 2022 x64) writes `out\mt_plugin_Sea.dll`. Install to
`MotorTown\Binaries\Win64\plugins\` with the game closed. There is no test suite: the
log `plugins\logs\Sea\<timestamp>.log` in that folder is the check, so log what you
need to see in game.

## Rules

- The loader owns the ProcessEvent hook and engine discovery. Use `include/mt_plugin_api.h`,
  and never hook a vtable from a plugin.
- `process_event` only on the game thread (`run_on_game_thread`).
- A lookup (`find_object`) walks every object in the game -- two seconds of it. It
  belongs on the plugin's own thread, never on the game's.
- Find fields by reflection (`api->field_offset`) and code by signature (`find_sig`), never
  by address. A missing field or signature logs a line and leaves the game vanilla.
- Never look a field up inside the frame: the loader rebuilds a field map on each call.
- An object the game destroyed stays in the object table until a GC purges it. `api->object`
  hides those; a raw pointer does not. Keep the index, check the object, never trust a pointer.
- Hardcoded offsets are the exception and need a `shortcut:` comment naming the limit.
- A plugin rewriting game data affects the machine running the game: single player or the
  host. On someone else's server that server's rules apply -- so a vehicle's flight or
  buoyancy belongs on the machine that simulates its body.

## This plugin

Two halves in one DLL, so the sea is one thing: one wave list, one clock, one drawn water
level, one scan. The swimmer floats on the sea's own waves and leans with them; the boats
ride the same waves and are buoyed by them.

The water the plugins float on is the drawn water (the ocean mesh's own level), not the
water body's collision surface: the game keeps the collision surface above the mesh so
the crests cannot poke through it, and standing on that would leave everything floating
above the sea the player can see.

Each half keeps its own settings file and can be switched off on its own.
