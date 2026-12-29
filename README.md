# Sea

This is the source of the whole Boater Town plugin: swimming, boats and ships, waves, wakes, fishing, anchors,
diving suits, water physics for cars and the ship's helm.

Swimming on foot, and boats that float.

**Swimming.** The character floats in the water instead of walking on the bottom:
it rides the sea's own waves, leans with them, swims with the arms, dives, runs
out of air and comes up. The water it floats on is the water you can see -- the
ocean mesh's own level, not the water body's collision surface, which the game
keeps above the mesh so the wave crests cannot poke through it. The float line
is a height on the body (a chest deep), measured off the character's own mesh, so
a short character and a tall one both sit right.

**Boats.** The tug and the ferries float, steer and move under their own power;
they ride the same waves the swimmer does. A boat that rolls over floods, sinks
and stays down until it is pulled out of the water, where it drains and floats
again.

The two halves share one sea model (`plugins/sea_waves.hpp`): one wave list, one
clock, one drawn water level, one scan. They are also two plugins in one DLL --
`mt_plugin_Sea.dll` -- so the sea state is one, not one per plugin.

Settings: `Binaries\Win64\plugins\swim.ini` (`[Swim]`), `boats.ini` (`[Boats]`)
and `sea.ini` (`[Sea]`, the wave set the mod wants). Either half can be switched
off on its own.

## Install

Needs [Plugin Loader](https://github.com/qxZap/mt-plugin-loader) (`version.dll`) in
`MotorTown\Binaries\Win64\`. Put `mt_plugin_Sea.dll` in `MotorTown\Binaries\Win64\plugins\`.

The swim animation is the pak `qxZap_Swim_P`; without it the character glides
upright. The boats themselves are vehicles -- the tug and the ferries come from
the [BoaterTown](https://github.com/qxZap/BoaterTown) map pak.

## Build

`build.bat` (MSVC 2022, x64) writes `out\mt_plugin_Sea.dll`.
