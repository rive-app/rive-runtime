import { Layout, Context } from "rive/host";
import { Audio, AudioSound } from "rive/audio";

// Plays tone.wav, a quarter second of two sines, once through the audio
// engine: from its first advance, by when a host with tools is playing.
export class Main extends Layout {
    context: Context? = null;
    sound: AudioSound? = null;
    played: bool = false;

    override init(context: Context): bool {
        this.context = context;
        return true;
    }

    override advance(seconds: f64): bool {
        let context = this.context;
        if (this.played || context == null) {
            return true;
        }
        this.played = true;
        let source = context.audio("tone");
        if (source == null) {
            context.log("sound has no source");
            return true;
        }
        this.sound = Audio.play(source);
        context.log("sound " + (this.sound != null ? "played" : "refused"));
        return true;
    }
}
