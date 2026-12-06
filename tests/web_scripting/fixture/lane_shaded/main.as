import { Layout, Context } from "rive/host";
import { ImageSampler, ImageWrap, ImageFilter } from "rive/image";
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

// Fills a GPU canvas with picture.png's one magenta, sampled through a view
// of the image taken in init, before whoever replays its frames decoded it.
export class Main extends Layout {
    canvas: GPUCanvas? = null;
    pipeline: GPUPipeline? = null;
    group: GPUBindGroup? = null;
    pass: GPUPassDesc = new GPUPassDesc();
    sampler: ImageSampler = ImageSampler(ImageWrap.clamp, ImageWrap.clamp, ImageFilter.nearest);

    override init(context: Context): bool {
        let canvas = context.gpuCanvas(256, 256);
        let shader = context.shader("view");
        let picture = context.image("picture");
        let view = picture != null ? picture.view() : null;
        if (canvas == null || shader == null || view == null) {
            context.log("shaded lane unavailable");
            return true;
        }
        let color = new GPUColorTargetDesc();
        color.format = <TextureFormat>canvas.format;
        let desc = new GPUPipelineDesc();
        desc.vertexModule = shader;
        desc.colorTargets = [color];
        let pipeline = new GPUPipeline(desc);
        let nearest = new GPUSampler(
            Filter.nearest, Filter.nearest, Filter.nearest, WrapMode.clampToEdge, WrapMode.clampToEdge);
        this.group = new GPUBindGroup(
            pipeline.getBindGroupLayout(0),
            [],
            [new GPUBindGroupTexture(0, view)],
            [new GPUBindGroupSampler(1, nearest)]);
        let attachment = new GPUColorAttachment();
        attachment.loadOp = LoadOp.clear;
        attachment.storeOp = StoreOp.store;
        this.pass.color = [attachment];
        this.canvas = canvas;
        this.pipeline = pipeline;
        return true;
    }

    override draw(renderer: Renderer): void {
        let canvas = this.canvas;
        let pipeline = this.pipeline;
        let group = this.group;
        if (canvas == null || pipeline == null || group == null) {
            return;
        }
        let pass = canvas.beginRenderPass(this.pass);
        pass.setPipeline(pipeline);
        pass.setBindGroup(0, group);
        pass.draw(3, 1, 0);
        pass.finish();
        renderer.drawImage(canvas.image, this.sampler, BlendMode.srcOver, 1);
    }
}
