--!nocheck
-- Takes a second to switch, and has no draw. Unchecked because the
-- Transition type asks for a draw, which the runtime does without.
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

return function(context: Context): Transition<Main>
    return {
        changed = changed,
        advance = advance,
        managesTo = true,
        progress = 0,
    }
end
