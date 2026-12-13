# Texture upscaling (`mirage pack upscale`)

Makes a higher-resolution resource pack from the game's own textures. Offline only: it never runs in the game.

```
mirage assets --dump-textures dump            # every game texture + mirage-textures.json
mirage pack models --download espcn:2         # asks before each model file
mirage pack upscale dump dump-2x --scale 2    # builds OpenCV the first time (several minutes)
mirage pack build dump-2x my-pack.mrp         # encodes DXT1/3/5 as the originals use
mirage pack gui                               # the same steps in a window ("Upscale first")
```

`mirage pack upscale` runs `mirage_upscale` (`tools/sdkgen/upscale.cpp`, logic in `upscale_core.h`). It needs
`-DMIRAGE_OPENCV=ON`, which the command turns on for its build folder. OpenCV 4.12.0 and opencv_contrib's
`dnn_superres` are built from source: core, imgproc, imgcodecs, photo, dnn. CPU only, static CRT, 32-bit.

## What happens to each texture

The texture's kind comes from the dump manifest (`compression`, `lod_group`), then the name. `--kind` forces one,
`--only normal,diffuse` limits which are processed.

| Kind | Processing |
|---|---|
| diffuse | Neural network (`--backend dnn`), in 128 px tiles with 8 px of context, so memory stays bounded and tile seams do not show. Alpha is resized separately. `--denoise`, `--sharpen` are optional. |
| normal | Cubic resize, then every vector is brought back to length 1. Channel order is kept. |
| grayscale | Conventional resize (`--interp lanczos\|cubic\|linear\|nearest`). No invented detail. |
| mask | Nearest neighbour: hard edges stay hard. |
| ui | Conventional resize. |

`--backend resize` skips the network for everything. Scale 4 uses a 4x model, or a 2x model twice if only that is installed.
A run prints PSNR and SSIM per texture (the result shrunk back against the original) and `--report file.json` saves them:
a low value flags a texture the upscale changed a lot.

## Models

`mirage pack models` lists them. Files go in `build/upscale-models/` named `<MODEL>_x<scale>.pb`.

| Model | Scales | Source |
|---|---|---|
| ESPCN | 2 3 4 | https://github.com/fannymonori/TF-ESPCN |
| FSRCNN | 2 3 4 | https://github.com/Saafke/FSRCNN_Tensorflow |
| LapSRN | 2 4 | https://github.com/fannymonori/TF-LAPSRN |
| EDSR | 2 3 4 | https://github.com/Saafke/EDSR_Tensorflow |

Nothing is downloaded without your confirmation. Check each repository's licence before publishing a pack made with a model.

## Limits

- 8-bit images only. CPU inference: a 1024 px texture takes about a second with ESPCN, EDSR is much slower.
- The tool is 32-bit with `/LARGEADDRESSAWARE` (4 GB). Work is bounded by a memory budget and 2 workers by default, so a
  4096 px texture waits for room instead of failing. `--threads` overrides.
- Not built: Real-ESRGAN, GPU inference, OpenImageIO, DirectXTex, an in-game window. DDS output and block compression
  are the existing pack encoder's.
- Models are plain 2x/3x/4x networks: they sharpen, they do not repaint. Look at the result in game before sharing.
