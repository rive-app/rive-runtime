-- A list row's script. Its init takes the item the row shows and writes into
-- it: `seen` gets the item's `id`, `cached` the value its `label` input (bound
-- to `id`) holds at init, and `inits` how many inits this instance has run. A
-- row that starts its script over for each item it shows, once bound to it,
-- leaves seen == id, cached == id and inits == 1 on every item it showed.
type Probe = {
    label: Input<number>,
    inits: number,
}

function init(self: Probe, context: Context): boolean
    self.inits += 1
    local vm = context:viewModel()
    if vm then
        local id = vm:getNumber('id')
        local seen = vm:getNumber('seen')
        local cached = vm:getNumber('cached')
        local inits = vm:getNumber('inits')
        if id and seen then
            seen.value = id.value
        end
        if cached then
            cached.value = self.label
        end
        if inits then
            inits.value = self.inits
        end
    end
    return true
end

function draw(self: Probe, renderer: Renderer) end

return function(): Node<Probe>
    return {
        label = 0,
        inits = 0,
        init = init,
        draw = draw,
    }
end
