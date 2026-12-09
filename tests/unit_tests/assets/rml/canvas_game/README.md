Source of `assets/canvas_game.riv`, a game `threaded_scene_test.cpp` runs on a
thread of its own. Rebuild with `rive . --unsigned-riv` here, copy
`build/canvas_game.riv` into `assets/` and delete `build/`.

`game.as` draws a box into a canvas and the canvas onto its artboard, one
step further right each advance, and says in `elapsed` how many seconds it
has been advanced. With `rest` set it comes to rest after that many advances.
