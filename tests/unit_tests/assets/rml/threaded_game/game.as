import { Layout, Context } from "rive/host";
import { PropertyNumber, PropertyTrigger } from "rive/data";
import { PointerEvent } from "rive/events";
import { Renderer } from "rive/renderer";
import { Path } from "rive/path";
import { Paint } from "rive/paint";
import { Vector } from "rive/vector";
import { clock } from "rive/os";

export class Game extends Layout {
    box: Path = new Path();
    paint: Paint = new Paint();
    score: PropertyNumber? = null;
    stall: PropertyNumber? = null;
    hog: PropertyNumber? = null;
    held: Array<Uint8Array> = new Array<Uint8Array>();
    noise: Uint8Array? = null;
    finished: PropertyTrigger? = null;
    steps: i32 = 0;
    presses: i32 = 0;

    override init(context: Context): bool {
        this.paint.color = 0xFFFF0000;
        let data = context.viewModel();
        if (data != null) {
            this.score = data.getNumber("score");
            this.stall = data.getNumber("stall");
            this.hog = data.getNumber("hog");
            this.finished = data.getTrigger("finished");
        }
        return true;
    }

    override advance(seconds: f64): bool {
        this.steps++;
        let hog = this.hog;
        while (hog != null && <f64>this.held.length < hog.value) {
            // Written with noise, so the memory is really taken and the
            // system cannot squeeze it.
            let noise = this.noise;
            if (noise == null) {
                noise = new Uint8Array(1 << 20);
                let seed: u32 = 12345;
                for (let i = 0; i < noise.length; i++) {
                    seed = seed * 1664525 + 1013904223;
                    noise[i] = <u8>(seed >> 24);
                }
                this.noise = noise;
            }
            let chunk = new Uint8Array(1 << 20);
            chunk.set(noise);
            this.held.push(chunk);
        }
        let stall = this.stall;
        if (stall != null && stall.value > 0) {
            let until = clock() + stall.value / 1000;
            while (clock() < until) {}
        }
        return true;
    }

    override draw(renderer: Renderer): void {
        let x = <f32>this.steps;
        let box = this.box;
        box.reset();
        box.moveTo(Vector.xy(x, 0));
        box.lineTo(Vector.xy(x + 10, 0));
        box.lineTo(Vector.xy(x + 10, 10));
        box.lineTo(Vector.xy(x, 10));
        box.close();
        renderer.drawPath(box, this.paint);
    }

    override pointerDown(event: PointerEvent): void {
        this.presses++;
        this.paint.color = 0xFF0000FF;
        let score = this.score;
        if (score != null) {
            score.value = <f64>this.presses;
        }
        let finished = this.finished;
        if (finished != null && this.presses == 3) {
            finished.fire();
        }
        event.hit();
    }
}
