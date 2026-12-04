import { Layout, Context } from "rive/host";
import { Renderer } from "rive/renderer";
import { Path } from "rive/path";
import { Paint } from "rive/paint";
import { Vector } from "rive/vector";

export class Game extends Layout {
    box: Path = new Path();

    override init(context: Context): bool {
        let box = this.box;
        box.moveTo(Vector.xy(0, 0));
        box.lineTo(Vector.xy(10, 0));
        box.lineTo(Vector.xy(10, 10));
        box.lineTo(Vector.xy(0, 10));
        box.close();
        return true;
    }

    override advance(seconds: f64): bool {
        return true;
    }

    override draw(renderer: Renderer): void {
        let paint = new Paint();
        paint.color = 0xFFFF0000;
        renderer.drawPath(this.box, paint);
    }
}
