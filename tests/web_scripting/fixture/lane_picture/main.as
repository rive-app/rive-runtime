import { Layout, Context } from "rive/host";
import { Image, ImageSampler, ImageWrap, ImageFilter } from "rive/image";
import { Renderer } from "rive/renderer";
import { BlendMode } from "rive/paint";

// Draws picture.png, 256 by 256 pixels of one magenta, from its artboard's corner.
export class Main extends Layout {
    picture: Image? = null;
    sampler: ImageSampler = ImageSampler(ImageWrap.clamp, ImageWrap.clamp, ImageFilter.nearest);

    override init(context: Context): bool {
        this.picture = context.image("picture");
        return true;
    }

    override draw(renderer: Renderer): void {
        let picture = this.picture;
        if (picture != null) {
            renderer.drawImage(picture, this.sampler, BlendMode.srcOver, 1);
        }
    }
}
