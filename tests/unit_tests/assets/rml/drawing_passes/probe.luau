-- Draws an instance of its artboard input in its own slot.
type Main = { inner: Input<Artboard>, instance: Artboard? }

function init(self: Main, context: Context): boolean
    local instance = self.inner:instance()
    instance:advance(0)
    self.instance = instance
    return true
end

function draw(self: Main, renderer: Renderer)
    local instance = self.instance
    if instance ~= nil then
        instance:draw(renderer)
    end
end

return function(): Node<Main>
    return {
        inner = late(),
        instance = nil,
        init = init,
        draw = draw,
    }
end
