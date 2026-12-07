import { Node, Context } from "rive/host";
import { Audio, AudioSource } from "rive/audio";

// Plays the sound from its dispose hook, which runs with no caller, now and
// at a frame.
export class Leaver extends Node {
    source: AudioSource? = null;

    override init(context: Context): bool {
        this.source = context.audio("what");
        return true;
    }

    override dispose(): void {
        let source = this.source;
        if (source != null) {
            Audio.play(source);
            Audio.playInFrame(source, 100);
        }
    }
}
