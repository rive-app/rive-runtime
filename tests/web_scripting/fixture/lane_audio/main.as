import { Layout, Context } from "rive/host";
import { RiveFile, Isolation } from "rive/file";
import { Artboard } from "rive/artboard";
import { LaneState } from "rive/lanes";
import { Renderer } from "rive/renderer";
import { PointerEvent } from "rive/events";

// Plays game.bin on a lane of its own until its corner is pressed: here
// determinism.riv. The other lane fixtures link this beside a game of theirs.
export class Main extends Layout {
    context: Context? = null;
    game: Artboard? = null;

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
        let game = this.game;
        if (game != null) {
            game.advance(seconds);
        }
        return true;
    }

    // The harness presses there once the page heard the game. A page's click
    // lands elsewhere.
    override pointerDown(event: PointerEvent): void {
        let context = this.context;
        let game = this.game;
        if (context == null || game == null || event.position.x > 2 || event.position.y > 2) {
            return;
        }
        let lane = game.lane;
        lane.stop();
        context.log("lane stopped " + (lane.state == LaneState.stopped ? "yes" : "no"));
    }

    override draw(renderer: Renderer): void {
        let game = this.game;
        if (game != null) {
            game.draw(renderer);
        }
    }
}
