# virtualized_script_rows

Source of `assets/virtualized_script_rows.riv`, which
`virtualized_script_rows_test.cpp` loads. It is unsigned, so only tools builds
run its script. Rebuild it from this directory with a rive-cli built with its
dev tools, then copy `build/virtualized_script_rows.riv` into `assets/`:

    rive . --unsigned-riv

Main shows 30 items in a virtualized list of 60 tall rows, 300 tall. Each Row
runs two scripts. Probe's init writes into the item it shows: `seen` gets the
item's `id`, `cached` the value its `label` input (bound to `id`) holds at
init, and `inits` how many inits that script instance has run. Painter has no
inputs: its init keeps the item's `id`, and its update writes it into
`painted`. The row machine's Entry state runs the Entry action: its init keeps
the item's `id`, and performing writes it into `entered`, and its `label` input
(bound to `id`) into `enteredLabel`.
