Source of `assets/churn_game.riv`, a game `threaded_scene_test.cpp` runs on a
thread of its own. Rebuild with `rive . --unsigned-riv` here, copy
`build/churn_game.riv` into `assets/` and delete `build/`.

`game.as` draws a box with a paint it makes anew each frame and then lets go
of, so its paints go only as its script heap is collected.
