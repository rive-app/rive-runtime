import { Layout, Context } from "rive/host";
import { PropertyNumber } from "rive/data";
import { Canvas } from "rive/canvas";
import { ImageSampler, ImageWrap, ImageFilter } from "rive/image";
import { Renderer } from "rive/renderer";
import { Path } from "rive/path";
import { Paint, BlendMode } from "rive/paint";
import { Vector } from "rive/vector";

export class Game extends Layout {
    box: Path = new Path();
    paint: Paint = new Paint();
    canvas: Canvas? = null;
    elapsed: PropertyNumber? = null;
    rest: PropertyNumber? = null;
    steps: i32 = 0;

    override init(context: Context): bool {
        this.paint.color = 0xFFFF0000;
        this.canvas = context.canvas(64, 32);
        let data = context.viewModel();
        if (data != null) {
            this.elapsed = data.getNumber("elapsed");
            this.rest = data.getNumber("rest");
        }
        return this.canvas != null;
    }

    override advance(seconds: f64): bool {
        this.steps++;
        let elapsed = this.elapsed;
        if (elapsed != null) {
            elapsed.value += seconds;
        }
        let rest = this.rest;
        return rest == null || rest.value == 0 || <f64>this.steps < rest.value;
    }

    override draw(renderer: Renderer): void {
        let canvas = this.canvas;
        if (canvas == null) {
            return;
        }
        let frame = canvas.beginFrame(0xFF102030);
        if (frame == null) {
            return;
        }
        let x = <f32>(this.steps % 32);
        let box = this.box;
        box.reset();
        box.moveTo(Vector.xy(x, 0));
        box.lineTo(Vector.xy(x + 10, 0));
        box.lineTo(Vector.xy(x + 10, 10));
        box.lineTo(Vector.xy(x, 10));
        box.close();
        frame.drawPath(box, this.paint);
        canvas.endFrame();
        renderer.drawImage(
            canvas.image,
            ImageSampler(ImageWrap.clamp, ImageWrap.clamp, ImageFilter.nearest),
            BlendMode.srcOver,
            1);
    }
}
