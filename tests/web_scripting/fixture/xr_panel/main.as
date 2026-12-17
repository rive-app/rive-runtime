import { PointerEvent } from "rive/events";
import { Layout, Context } from "rive/host";
import { GPUColorAttachment, GPUPassDesc } from "rive/gpu";
import { Paint, PaintStyle } from "rive/paint";
import { Path } from "rive/path";
import { Quat } from "rive/quat";
import { Renderer } from "rive/renderer";
import { Vector } from "rive/vector";
import { XRBlendMode, XRJoint, XRViews, kXRJointCount, kXRJointFloats } from "rive/xr";

// A blue card with a red top left quarter, which a headset shows on its
// panel, so a test can tell where the panel landed and which way up.
export class Main extends Layout {
    context: Context? = null;
    card: Path = new Path();
    corner: Path = new Path();
    blue: Paint = new Paint();
    red: Paint = new Paint();
    drew: bool = false;
    sawHand: bool = false;
    joints: Float32Array = new Float32Array(kXRJointCount * kXRJointFloats);
    width: f64 = 1;
    height: f64 = 1;

    override init(context: Context): bool {
        this.context = context;
        this.blue.style = PaintStyle.fill;
        this.blue.color = 0xFF0000FF;
        this.red.style = PaintStyle.fill;
        this.red.color = 0xFFFF0000;
        let views = context.xrViews();
        if (views == null) {
            context.log("xr none");
            return true;
        }
        views.preferBlendMode(XRBlendMode.opaque);
        views.panel.resize(1.5, 1.5);
        views.panel.place(Vector(0, 1.6, -1.5), Quat());
        context.log(`xr ready ${views.length}`);
        return true;
    }

    override resize(width: f64, height: f64, scale: f64): void {
        this.width = width;
        this.height = height;
        rect(this.card, 0, 0, <f32>width, <f32>height);
        rect(this.corner, 0, 0, <f32>width / 2, <f32>height / 2);
    }

    override xrSessionChanged(views: XRViews): void {
        let context = this.context;
        if (context != null) {
            context.log(`xr session ${views.length} blend ${<i32>views.blendMode} space ${<i32>views.space}`);
        }
    }

    override xrDraw(views: XRViews): void {
        for (let i: u32 = 0; i < views.length; i++) {
            let desc = new GPUPassDesc();
            desc.color.push(new GPUColorAttachment());
            views.at(i).target.beginRenderPass(desc).finish();
        }
        let context = this.context;
        // A hand's index tip and its palm, in centimetres, the first time
        // one is seen.
        let inputs = views.inputs;
        for (let i: u32 = 0; i < inputs.length && !this.sawHand && context != null; i++) {
            if (inputs.at(i).joints(this.joints)) {
                this.sawHand = true;
                let tip = <i32>XRJoint.indexTip * kXRJointFloats;
                let x = <i32>Math.round(this.joints[tip] * 100);
                let palm = <i32>Math.round(this.joints[0] * 100);
                let size = <i32>Math.round(this.joints[tip + 7] * 1000);
                context.log(`xr hand ${i} index tip ${x} palm ${palm} radius ${size}`);
            }
        }
        if (!this.drew && context != null && views.length != 0) {
            this.drew = true;
            let target = views.at(0).target;
            context.log(`xr draw ${views.length} ${target.width}x${target.height} inputs ${views.inputs.length}`);
        }
    }

    override pointerDown(event: PointerEvent): void {
        this.say("down", event);
    }

    // Letting go takes the host's cursor away, as a file that draws its own
    // would.
    override pointerUp(event: PointerEvent): void {
        this.say("up", event);
        let context = this.context;
        let views = context != null ? context.xrViews() : null;
        if (views != null) {
            views.panel.cursor = false;
        }
    }

    // Where on the card, in tenths of its size, so the test need not know
    // the artboard's.
    private say(what: string, event: PointerEvent): void {
        let context = this.context;
        if (context != null) {
            let x = <i32>Math.round(event.position.x / this.width * 10);
            let y = <i32>Math.round(event.position.y / this.height * 10);
            context.log(`xr pointer ${what} ${x} ${y}`);
        }
    }

    override draw(renderer: Renderer): void {
        renderer.drawPath(this.card, this.blue);
        renderer.drawPath(this.corner, this.red);
    }
}

function rect(path: Path, left: f32, top: f32, right: f32, bottom: f32): void {
    path.reset();
    path.moveTo(Vector.xy(left, top));
    path.lineTo(Vector.xy(right, top));
    path.lineTo(Vector.xy(right, bottom));
    path.lineTo(Vector.xy(left, bottom));
    path.close();
}
