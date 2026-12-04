Source of `assets/threaded_game.riv`, the game `threaded_scene_test.cpp` runs
on a thread of its own. Rebuild with `rive . --unsigned-riv` here, copy
`build/threaded_game.riv` into `assets/` and delete `build/`.

`game.as` draws a box one step further right each advance, red until a press
and blue after. Each press adds one to `score`, the third fires `finished`,
an advance holds for `stall` milliseconds, and the script holds `hog`
megabytes of memory.
