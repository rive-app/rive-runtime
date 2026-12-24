-- An action on the row machine's Entry state, which entering runs. Its init
-- keeps the item's `id`; performing writes that into the item's `entered`,
-- and the value its `label` input (bound to `id`) holds into `enteredLabel`.
-- A reused row enters Entry once its scripts have started over for the new
-- item: entered == id and enteredLabel == id.
type Entry = {
    label: Input<number>,
    context: Context?,
    initId: number,
}

function init(self: Entry, context: Context): boolean
    self.context = context
    local vm = context:viewModel()
    local id = if vm then vm:getNumber('id') else nil
    if id then
        self.initId = id.value
    end
    return true
end

function performAction(self: Entry, listenerContext: ListenerContext)
    local context = self.context
    local vm = if context then context:viewModel() else nil
    if vm == nil then
        return
    end
    local entered = vm:getNumber('entered')
    local enteredLabel = vm:getNumber('enteredLabel')
    if entered then
        entered.value = self.initId
    end
    if enteredLabel then
        enteredLabel.value = self.label
    end
end

return function(): ListenerAction<Entry>
    return {
        label = 0,
        context = nil,
        initId = 0,
        init = init,
        performAction = performAction,
    }
end
