-- A list row's script with no inputs, which builds what it draws in update:
-- its init keeps the item's `id`, and its update writes it into the item's
-- `painted`. A restarted instance has to update again for that to happen.
type Painter = {
    context: Context?,
    id: number,
}

function init(self: Painter, context: Context): boolean
    self.context = context
    local vm = context:viewModel()
    local id = if vm then vm:getNumber('id') else nil
    if id then
        self.id = id.value
    end
    return true
end

function update(self: Painter)
    local context = self.context
    local vm = if context then context:viewModel() else nil
    local painted = if vm then vm:getNumber('painted') else nil
    if painted then
        painted.value = self.id
    end
end

function draw(self: Painter, renderer: Renderer) end

return function(): Node<Painter>
    return {
        context = nil,
        id = 0,
        init = init,
        update = update,
        draw = draw,
    }
end
