import { Layout, Context } from "rive/host";
import { PropertyNumber, PropertyString, PropertyTrigger } from "rive/data";
import { fetch, Response } from "rive/net";
import { Promise } from "rive/promise";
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
    ask: PropertyString? = null;
    got: PropertyNumber? = null;
    said: PropertyString? = null;
    asked: string = "";
    burst: PropertyNumber? = null;
    burstDone: bool = false;
    refused: i32 = 0;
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
            this.ask = data.getString("ask");
            this.got = data.getNumber("got");
            this.said = data.getString("said");
            this.burst = data.getNumber("burst");
        }
        return true;
    }

    // What a fetch of `ask` came to: its status and body, or -1 and why.
    private tell(got: f64, said: string): void {
        let status = this.got;
        let text = this.said;
        if (status != null && text != null) {
            text.value = said;
            status.value = got;
        }
    }

    // Asks 64 times in one advance, giving each up so the next can start,
    // then 8 times more: `got` counts those refused as too many at once.
    private overAsk(): void {
        let url = "https://example.com/burst";
        for (let batch = 0; batch < 8; batch++) {
            let held = new Array<Promise<Response>>();
            for (let i = 0; i < 8; i++) {
                held.push(fetch(url));
            }
            for (let i = 0; i < held.length; i++) {
                held[i].cancel();
            }
        }
        for (let i = 0; i < 8; i++) {
            fetch(url).catch((error: string): void => {
                if (error.indexOf("rateLimited") == 0) {
                    this.refused++;
                    this.tell(<f64>this.refused, error);
                }
            });
        }
    }

    override advance(seconds: f64): bool {
        this.steps++;
        let ask = this.ask;
        if (ask != null && ask.value != this.asked) {
            this.asked = ask.value;
            fetch(this.asked).andThen((response: Response): void => {
                let status = <f64>response.status;
                response.text().andThen((body: string): void => {
                    this.tell(status, body);
                }, (error: string): void => {
                    this.tell(-1, error);
                });
            }, (error: string): void => {
                this.tell(-1, error);
            });
        }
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
        let burst = this.burst;
        // At 2 it waits for a press, which has asked once by then.
        if (burst != null && !this.burstDone && (burst.value == 1 || (burst.value == 2 && this.presses > 0))) {
            this.burstDone = true;
            this.overAsk();
        }
        let stall = this.stall;
        if (stall != null && stall.value > 0) {
            let until = clock() + stall.value / 1000;
            // With something to ask for, it asks ten times a second while it
            // holds.
            let next = clock();
            while (clock() < until) {
                if (this.asked.length > 0 && clock() >= next) {
                    fetch(this.asked).cancel();
                    next = clock() + 0.1;
                }
            }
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
        let burst = this.burst;
        if (burst != null && burst.value == 2) {
            fetch("https://example.com/press").cancel();
        }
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
