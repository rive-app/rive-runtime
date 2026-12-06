import { Layout, Context } from "rive/host";
import { RiveFile, Isolation } from "rive/file";
import { Artboard } from "rive/artboard";
import { LaneState } from "rive/lanes";
import { PointerEvent } from "rive/events";
import { Renderer } from "rive/renderer";
import { Vector } from "rive/vector";

// Decodes game.bin, which is tests/unit_tests/assets/threaded_game.riv, onto
// a lane of its own, and says what it sees of it.
export class Main extends Layout {
    context: Context? = null;
    game: Artboard? = null;
    step: i32 = 0;

    override init(context: Context): bool {
        this.context = context;
        let asset = context.blob("game");
        if (asset == null) {
            context.log("lane has no game");
            return true;
        }
        context.decodeFile(asset, Isolation.process, 5000).andThen((file: RiveFile): void => {
            context.log("lane isolation " + file.isolation.name);
            this.game = file.artboard();
            context.markNeedsUpdate();
        }, (error: string): void => {
            context.log("lane failed " + error);
        });
        return true;
    }

    override advance(seconds: f64): bool {
        let context = this.context;
        let game = this.game;
        if (context == null || game == null) {
            return true;
        }
        game.advance(seconds);
        let data = game.data();
        let score = data != null ? data.getNumber("score") : null;
        if (score == null) {
            return true;
        }
        if (this.step == 0) {
            game.pointerDown(new PointerEvent(0, Vector.xy(5, 5)));
            this.step = 1;
        } else if (this.step == 1 && score.value == 1) {
            // The game heard the press and its score came back.
            context.log("lane score 1");
            let ask = data != null ? data.getString("ask") : null;
            if (ask != null) {
                ask.value = "https://lane.example/echo";
            }
            this.step = 2;
        } else if (this.step == 2) {
            let got = data != null ? data.getNumber("got") : null;
            let said = data != null ? data.getString("said") : null;
            if (got == null || said == null || got.value == 0) {
                return true;
            }
            let text = said.value;
            // As text a long body would swamp the log: its length and a hash
            // that tells its characters' order say as much.
            if (got.value == 200 && text.length > 256) {
                let hash: u32 = 0;
                for (let i = 0; i < text.length; i++) {
                    hash = (hash * 31 + text.charCodeAt(i)) % 1000003;
                }
                text = text.length.toString() + " chars hash " + hash.toString();
            }
            context.log("lane fetched " + (<i32>got.value).toString() + " " + text);
            let lane = game.lane;
            context.log("lane stoppable " + (lane.stoppable ? "yes" : "no"));
            lane.stop();
            context.log("lane stopped " + (lane.state == LaneState.stopped ? "yes" : "no"));
            this.step = 3;
        }
        return true;
    }

    override draw(renderer: Renderer): void {
        let game = this.game;
        if (game != null) {
            game.draw(renderer);
        }
    }
}
