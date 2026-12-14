# WebKit loses texture copies between a 3D texture and a 2D one

Why `ContextWGPU::copyTextureImpl` sends some copies through a buffer, how to check whether WebKit still needs it, and how to take it out.

## The bug

In Safari, `GPUCommandEncoder.copyTextureToTexture` mishandles a valid copy when exactly one of the two textures is 3D. Seen in Safari 26.5.2 on macOS and read in WebKit `main` at 8299083f4ccc, 2026-12-12: `CommandEncoder::copyTextureToTexture` in `Source/WebGPU/WebGPU/CommandEncoder.mm`, and the Swift version of it in `CommandEncoder.swift`, pick the Metal blit by the source's dimension alone.

- Into a 3D texture from a 2D texture or an array layer: only what goes to slice 0 lands, so of a deeper copy only its first layer. The rest is dropped with no error.
- Out of a 3D texture into a 2D texture or an array layer: only a copy to layer 0 with a depth of 1 lands. Any other raises a validation error, which invalidates the command encoder, so we lose the whole frame.

Copies between two 3D textures, between two 2D ones, and between a texture and a buffer were right in every case we tried. Chrome 158 gets all of it right. No WebKit bug number is recorded here yet; add it when there is one.

Wagyu on Vulkan loses these copies too. Copying directly, its CI lane (`google_streamer_vk`) drew the gm `ore_texture_copy_slices` with only the first layer of the output array written, 2026-12-13.

## What we do about it

In wasm builds, a copy with one 3D side that lands past the first slice or layer, or is deeper than one, goes texture to buffer to texture instead (`hostMayLoseCopy` and `copyThroughBuffer` in `ore_context_wgpu.cpp`). WebGPU reports neither the bug nor the engine, and our CI has no Safari lane, so every browser takes this route and the Chrome lane covers it. Wagyu, a wasm build too, takes it with them. Native Dawn copies directly.

The buffer is one the context keeps (`m_wgpuCopyBuffer`), at most 4 MiB. A larger slice goes through it in bands of rows. It is kept because our WebGPU bindings (emdawnwebgpu) leave a dropped buffer to the page's garbage collector.

Measured from a page making the same calls, in Chrome 158 on an M5 Max, per copy of one slice. Until the queue reports the work done: 4.4 against the direct copy's 2.6 microseconds at 256x256 rgba8unorm, and at 1024x1024 anywhere from no difference to twice (30 against 16), run to run. On the calling thread: about 0.3 microseconds more, plus up to about 1.5 for each band past the first.

## How to check whether WebKit has fixed it

The quick check needs no build. Serve this folder and open the repro page in the Safari under test, which for a fix not yet released is Safari Technology Preview (`open -a "Safari Technology Preview"`):

```
cd packages/runtime/renderer/src/ore/wgpu
python3 -m http.server 8000
```

Then, from another terminal:

```
open -a Safari http://localhost:8000/webkit_3d_copy_repro.html
```

It prints PASS or FAIL for eight copies. Safari 26.5.2 fails four of them; Chrome passes all eight. Eight passes mean that Safari is fixed. Check an iPhone too; there the page has to be served over https, as WebGPU is absent from an insecure page.

To confirm through our own build, make `hostMayLoseCopy` return false in your checkout, then from `packages/runtime/tests`:

```
RIVE_OUT=out/wasm_dawn_gms ../build/build_rive.sh ninja wasm release --with-webgpu --webgpu-version=2 --no-lto -- gms
RIVE_WEBCLIENT="open -g -a Safari" python3 deploy_tests.py gms -t webserver -b wgpu -r --no-rebuild -B out/wasm_dawn_gms -m ore_texture_copy_slices -o /tmp/copy_slices
```

The image arrives as `/tmp/copy_slices/ore_texture_copy_slices.png`. From a fixed Safari it is the one Chrome gives, the quadrants the gm's header describes. From a Safari that still has the bug it is the clear colour alone, as it was from 26.5.2, because the rejected copies take the frame with them. For Chrome's image, run the second command with `RIVE_WEBCLIENT` naming Chrome and its flags `--headless=new --enable-unsafe-webgpu`.

## How to remove it

Remove it once the oldest Safari with WebGPU that we support passes the repro page, not when the first fixed Safari ships, and once the Wagyu Vulkan lane draws the gm right with `hostMayLoseCopy` returning false. Either can go first by narrowing the `#ifdef` there.

1. In `ore_context_wgpu.cpp`, delete `hostMayLoseCopy` and `ContextWGPU::copyThroughBuffer`, and have `copyTextureImpl` call `encoder.CopyTextureToTexture` for every copy.
2. In `ore_context_wgpu.hpp`, delete the `copyThroughBuffer` declaration and `m_wgpuCopyBuffer`.
3. Keep the gm `ore_texture_copy_slices`: it is the only gm that copies textures, and its image does not change. Reword its comments that speak of bands and of the 4 MiB copy buffer (the header, `kBandRows` and the fill of `wide`), which describe this workaround. Taking out its two large textures (13 MB) would change the image, so that needs new goldens.
4. Run the gm in Safari and in Chrome, with the commands above, before landing.
5. Delete this note and `webkit_3d_copy_repro.html`.
