import { Layout, Context } from "rive/host";
import {
    GPUColorAttachment,
    GPUColorTargetDesc,
    GPUPassDesc,
    GPUPipeline,
    GPUPipelineDesc,
    GPUShaderModule,
    gpuFeatures,
} from "rive/gpu";
import { TextureFormat } from "rive/gpu_enums";
import { XRViews } from "rive/xr";

// Fills the left eye red and the right green in one multiview pass, with the
// panel hidden so nothing else is in the views. Over that, in the same pass,
// the top left quarter from a shader that knows nothing of views and the top
// right from one whose fragment stage alone reads the view.
export class Main extends Layout {
    context: Context? = null;
    shader: GPUShaderModule? = null;
    plain: GPUShaderModule? = null;
    pipeline: GPUPipeline? = null;
    plainPipeline: GPUPipeline? = null;
    fragmentPipeline: GPUPipeline? = null;
    passDesc: GPUPassDesc = new GPUPassDesc();
    said: bool = false;

    override init(context: Context): bool {
        this.context = context;
        this.shader = context.shader("eyes");
        this.plain = context.shader("plain");
        this.passDesc.color = [new GPUColorAttachment()];
        this.passDesc.multiview = 2;
        let views = context.xrViews();
        if (views != null) {
            views.panel.visible = false;
        }
        context.log(`xr ready multiview ${gpuFeatures().multiview}`);
        return true;
    }

    override xrDraw(views: XRViews): void {
        let both = views.multiview;
        let shader = this.shader;
        let plain = this.plain;
        if (both == null || shader == null || plain == null) {
            return;
        }
        if (this.pipeline == null) {
            let target = new GPUColorTargetDesc();
            target.format = <TextureFormat>both.target.format;
            let desc = new GPUPipelineDesc();
            desc.vertexModule = shader;
            desc.fragmentModule = shader;
            desc.colorTargets = [target];
            desc.multiview = 2;
            this.pipeline = new GPUPipeline(desc);
            desc.vertexModule = plain;
            desc.fragmentModule = plain;
            this.plainPipeline = new GPUPipeline(desc);
            desc.fragmentEntryPoint = "fs_view";
            this.fragmentPipeline = new GPUPipeline(desc);
            // The same shader draws an ordinary pass, where it reads view 0.
            desc.vertexModule = shader;
            desc.fragmentModule = shader;
            desc.fragmentEntryPoint = "fs_main";
            desc.multiview = 0;
            new GPUPipeline(desc);
        }
        let half = both.target.width / 2;
        let pass = both.target.beginRenderPass(this.passDesc);
        pass.setPipeline(this.pipeline!);
        pass.draw(3);
        pass.setScissor(0, 0, half, half);
        pass.setPipeline(this.plainPipeline!);
        pass.draw(3);
        pass.setScissor(half, 0, half, half);
        pass.setPipeline(this.fragmentPipeline!);
        pass.draw(3);
        pass.finish();
        if (!this.said) {
            this.said = true;
            this.context!.log(`xr drew both ${both.target.width}x${both.target.height}`);
        }
    }
}
