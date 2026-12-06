Source of `assets/threaded_game.riv`, the game `threaded_scene_test.cpp` runs
on a thread of its own. Rebuild with `rive . --unsigned-riv` here, copy
`build/threaded_game.riv` into `assets/` and delete `build/`.

`game.as` draws a box one step further right each advance, red until a press
and blue after. Each press adds one to `score`, the third fires `finished`,
an advance holds for `stall` milliseconds, and the script holds `hog`
megabytes of memory. A new `ask` is fetched: `got` is its status and `said`
its body, or -1 and why it failed. While it holds for `stall` it fetches the
last `ask` and gives it up, ten times a second. `burst` makes one advance
ask 72 times, and `got` then counts the requests refused as too many at once.
With `burst` at 2 a press asks once first, and the advance after it asks the
72.
