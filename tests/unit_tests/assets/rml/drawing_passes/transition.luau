-- Composites the outgoing child, then the incoming one, for a second.
type Main = { progress: number }

function changed(
    self: Main,
    from: TransitionChild?,
    to: TransitionChild?,
    direction: number
)
    self.progress = 0
end

function advance(self: Main, seconds: number): boolean
    self.progress += seconds
    return self.progress < 1
end

function draw(
    self: Main,
    renderer: Renderer,
    from: TransitionChild?,
    to: TransitionChild?
)
    if from ~= nil then
        from:draw(renderer)
    end
    if to ~= nil then
        to:draw(renderer)
    end
end

return function(context: Context): Transition<Main>
    return {
        changed = changed,
        advance = advance,
        draw = draw,
        managesTo = true,
        progress = 0,
    }
end
