import { Layout, Context } from "rive/host";
import { RiveFile, Isolation } from "rive/file";
import { Artboard } from "rive/artboard";
import { Renderer } from "rive/renderer";

// Decodes game.bin, which is lane_picture.riv, onto a lane of its own and
// draws it, so the file's image is made by whoever replays its frames.
export class Main extends Layout {
    game: Artboard? = null;

    override init(context: Context): bool {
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

    override draw(renderer: Renderer): void {
        let game = this.game;
        if (game != null) {
            game.draw(renderer);
        }
    }
}
