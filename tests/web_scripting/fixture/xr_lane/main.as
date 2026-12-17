import { Artboard } from "rive/artboard";
import { Layout, Context } from "rive/host";
import { RiveFile, Isolation } from "rive/file";
import { Renderer } from "rive/renderer";
import { Quat } from "rive/quat";
import { Vector } from "rive/vector";

// Decodes game.bin, which is xr_panel.riv, onto a lane of its own and lets
// it use the headset. Places the panel itself, since only this file may.
export class Main extends Layout {
    game: Artboard? = null;

    override init(context: Context): bool {
        let views = context.xrViews();
        if (views != null) {
            views.panel.resize(1.5, 1.5);
            views.panel.place(Vector(0, 1.6, -1.5), Quat());
        }
        let asset = context.blob("game");
        if (asset == null) {
            context.log("lane has no game");
            return true;
        }
        context.decodeFile(asset, Isolation.process, 5000).andThen((file: RiveFile): void => {
            file.grantXR();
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
