# gamepad_button_press_release

`scene.rml` is the source markup for `assets/gamepad_button_press_release.riv`,
which `command_queue_test.cpp` and `gamepad_test.cpp` load. Its header comment
says what the scene is for.

Rebuild the `.riv` with the CLI from this directory, then copy
`build/gamepad_button_press_release.riv` into `assets/`:

    rive . --publish=local

`--publish` needs `rive login`. Published files carry no animation names, so
the test tells the two states apart by their transitions rather than by name.
