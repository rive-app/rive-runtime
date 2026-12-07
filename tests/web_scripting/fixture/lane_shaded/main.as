import { Layout, Context } from "rive/host";
import { Image, ImageSampler, ImageWrap, ImageFilter } from "rive/image";
import { Renderer } from "rive/renderer";
import { BlendMode } from "rive/paint";
import {
    GPUBindGroup,
    GPUBindGroupSampler,
    GPUBindGroupTexture,
    GPUCanvas,
    GPUColorAttachment,
    GPUColorTargetDesc,
    GPUPassDesc,
    GPUPipeline,
    GPUPipelineDesc,
    GPUSampler,
} from "rive/gpu";
import { Filter, LoadOp, StoreOp, TextureFormat, WrapMode } from "rive/gpu_enums";

// Fills a GPU canvas once with picture.png's one magenta, sampled through a
// view taken once the image reads a width, as Image.view says to.
export class Main extends Layout {
    context: Context? = null;
    picture: Image? = null;
    canvas: GPUCanvas? = null;
    pipeline: GPUPipeline? = null;
    baked: bool = false;
    pass: GPUPassDesc = new GPUPassDesc();
    sampler: ImageSampler = ImageSampler(ImageWrap.clamp, ImageWrap.clamp, ImageFilter.nearest);

    override init(context: Context): bool {
        let canvas = context.gpuCanvas(256, 256);
        let shader = context.shader("view");
        let picture = context.image("picture");
        if (canvas == null || shader == null || picture == null) {
            context.log("shaded lane unavailable");
            return true;
        }
        context.log("shaded lane width in init " + picture.width.toString());
        let color = new GPUColorTargetDesc();
        color.format = <TextureFormat>canvas.format;
        let desc = new GPUPipelineDesc();
        desc.vertexModule = shader;
        desc.colorTargets = [color];
        let attachment = new GPUColorAttachment();
        attachment.loadOp = LoadOp.clear;
        attachment.storeOp = StoreOp.store;
        this.pass.color = [attachment];
        this.context = context;
        this.picture = picture;
        this.canvas = canvas;
        this.pipeline = new GPUPipeline(desc);
        return true;
    }

    override advance(seconds: f64): bool {
        return true;
    }

    override draw(renderer: Renderer): void {
        let canvas = this.canvas;
        let pipeline = this.pipeline;
        let picture = this.picture;
        if (canvas == null || pipeline == null || picture == null) {
            return;
        }
        let view = !this.baked && picture.width > 0 ? picture.view() : null;
        if (view != null) {
            let nearest = new GPUSampler(
                Filter.nearest, Filter.nearest, Filter.nearest, WrapMode.clampToEdge, WrapMode.clampToEdge);
            let group = new GPUBindGroup(
                pipeline.getBindGroupLayout(0),
                [],
                [new GPUBindGroupTexture(0, view)],
                [new GPUBindGroupSampler(1, nearest)]);
            let pass = canvas.beginRenderPass(this.pass);
            pass.setPipeline(pipeline);
            pass.setBindGroup(0, group);
            pass.draw(3, 1, 0);
            pass.finish();
            this.baked = true;
            this.context!.log("shaded lane baked at width " + picture.width.toString());
        }
        renderer.drawImage(canvas.image, this.sampler, BlendMode.srcOver, 1);
    }
}
