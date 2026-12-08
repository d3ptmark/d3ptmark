# Doom 3 GPU Path Tracer

GPU path tracing replaces OpenGL for 3D views. The HUD, menus and subviews still
use OpenGL.

- **d3ptmark-pt**: experimental physical renderer.
- **d3ptmark-le**: legacy rendering model, with PT when a backend is available.
- `r_ptDraw 0` returns either binary to OpenGL.

## Building

See the [README](../README.md#building) for dependencies and build commands.
Doom 3 game data is required and is not included. Building d3ptmark-pt requires
at least one compute backend toolchain.

### CUDA

Requires the NVIDIA CUDA Toolkit, a supported host compiler and an NVIDIA GPU
(SM 75 or newer). Default targets are SM 75, 80, 86, 89 and 90.
`-DCMAKE_CUDA_ARCHITECTURES=75` builds only one generation.
If the host compiler is too new for nvcc, select a supported compiler with
`-DCMAKE_CUDA_HOST_COMPILER=/path/to/compiler` and reconfigure a clean build.

### OpenCL

Requires OpenCL headers and a GPU driver with OpenCL 1.2 and an online compiler.
It is enabled by default; `-DOPENCL=OFF` disables it. macOS uses the system
OpenCL framework.

Kernels compile on first use and are cached in `<fs_savepath>/<game>/ptcache/`.
First startup can take tens of seconds. `r_ptOpenCLCache 0` disables caching.
Missing or failed compute backends fall back to OpenGL.

## Quick start

```sh
./build/d3ptmark-pt +set fs_basepath /path/to/doom3 \
    +set r_ptBackend auto +set r_ptPreset med
```

In the console:

```text
r_ptInfo
r_ptUI
```

`r_ptBackend` accepts `auto`, `cuda` or `opencl`; `auto` prefers CUDA.
`r_ptInfo` lists devices and reports the active backend.

## Quality presets

Start with `r_ptPreset gameplay_med`. Bare names (`low`, `med`, `high`, `ultra`)
alias the gameplay budgets; `med` is the default.

| Tier | Render scale | Samples/frame | Max bounces |
|------|--------------|---------------|-------------|
| low | 0.50 | 1 | 2 |
| med | 0.58 | 1 | 2 |
| high | 0.67 | 1 | 2 |
| ultra | 0.75 | 1 | 3 |

Use `gameplay_<tier>` for live play or `cinematic_<tier>` for quality-focused
profiles that may cost more. These are starting points, not FPS guarantees.
Drawable resolution, especially Retina/high-DPI, strongly affects cost and memory.

Editing a preset-owned setting selects the corresponding Custom profile.
Exposure, effect switches and material calibration remain independent.
Capture sample targets are separate from live samples/frame.

## Tuning panel

`r_ptUI` opens **Quality**, **Effects**, **All CVars**, **Telemetry**, and
**Physical** in d3ptmark-pt. Use `r_ptUI physical` or `r_ptUI telemetry` directly.

- Hover controls for the original CVar name and description.
- Quality, Effects and All CVars share **Advanced**, **Show inactive** and
  **Changed only** filters. An asterisk marks a non-default value.
- Per-setting **Reset** restores the registered default, including Physical
  controls. Effect parameters can be reset while the effect is off.
- **Reset to defaults** confirms before resetting editable PT settings and
  High DPI. Material overrides and read-only/startup settings are kept.
- The header shows the last completed frame's actual trace size, samples and
  reconstruction state. Tuning and resets are locked during captures.

Effect switches are booleans; switching one off retains its numeric settings.
An enabled effect with zero strength/density is **Inactive**, not contributing.
Bloom, lens ghosts and physical fog have zero default strength/density.

## Console variables

Use All CVars for the complete list, limits and defaults.

| CVar | Purpose |
|------|---------|
| `r_ptDraw` | PT on/off |
| `r_ptMode` | 0 path tracing, 1 BVH debug, 2-6 material debug, 7 Whitted |
| `r_ptPreset` | Quality profile |
| `r_ptRenderScale` | Trace resolution relative to drawable size |
| `r_ptSamplesPerPixel` | Live samples per frame |
| `r_ptMaxDepth` / `r_ptMaxLightSamples` | Transport budgets |
| `r_ptDenoise` | SVGF denoising |
| `r_ptDenoiseTAA` / `r_ptDenoiseMotion` | Final TAA / surface-motion history |
| `r_ptDenoiseDebug` | Diagnostic view; 0 returns to Beauty |
| `r_ptToneMapMode` | 0 Reinhard, 1 ACES, 2 Uncharted 2 |

SVGF, final TAA and surface-motion history default on. Diagnostic views can force
SVGF even when its switch is off. Captures use progressive accumulation and
spatial denoising, without final TAA. For an unfiltered reference, set
`r_ptDenoise 0` and `r_ptDenoiseDebug 0`.
This is not full Q2VKPT A-SVGF. Sharp reflections, transparency and silhouettes
can remain noisy or shimmer at low sample counts.

## Physical renderer (`PT_PHYSICAL`, d3ptmark-pt only)

This is a build-time rendering model, not a quality preset. It uses photographic
exposure and physical light units, but Doom 3 assets are not measured PBR data.
Legacy exposure, volume, light/specular/emission boosts and radiance clamps are ignored.

- Adjust ISO, shutter, aperture and compensation in **Physical**.
- The lens overrides gameplay FOV; shutter affects exposure, not motion blur.
- `r_ptPhysicalDOF 0` is the default. Enabling DOF disables surface temporal
  history; spatial denoising remains available.
- Physical fog has separate controls: `r_ptPhysicalFogEnabled` and
  `r_ptPhysicalFogDensity`. Legacy `r_ptVolumetric` does not control it.

For materials, aim at a surface and choose **Pick center material**. Edits preview
on every instance of that material. **Save material** persists the selection to
`pt_materials.cfg` in `fs_configpath`; assets are not rewritten.
Material-local Reset/Revert actions are separate from global CVar resets.
Save after resetting a material to remove its saved override.

Automatic calibration is approximate; authored `ptMaterial` blocks and inspector
overrides take precedence. Solid glass needs closed meshes and enough bounces
for each interface. Rough refraction, caustics and multiple-scattering fog are
not supported. Use `r_ptReset` after reloading materials.

## Capture and benchmark tools

| Command | Purpose |
|---------|---------|
| `r_ptCompare [spp]` | OpenGL/PT screenshots of the current view; default 64 spp |
| `r_ptSequence <start> <end> [spp]` | Inclusive live-tick sequence; default 256 spp |
| `r_glSequence <start> <end>` | OpenGL live-tick sequence |
| `r_ptBenchmark <demo> <spp> [uncapped] [save_image 0\|1]` | PT render-demo replay |
| `r_glBenchmark <demo> [uncapped] [save_image 0\|1]` | OpenGL render-demo replay |
| `r_ptAbort` / `r_glAbort` | Cancel, keeping completed output |
| `r_ptReset` | Reset accumulation and cached materials/textures, not CVars |

PT captures converge to the exact sample target and cannot overlap.
Benchmark playback is capped at 30 Hz by default. Use `uncapped save_image 0`
for throughput measurements without image-writing overhead.
See [Benchmark.md](../Benchmark.md) for timing and comparison details.

```sh
./build/d3ptmark-pt --headless +set fs_basepath /path/to/doom3 \
    +set r_ptPreset gameplay_med +r_ptBenchmark demo1 16 uncapped save_image 0
```

Do not append `quit`: benchmark startup runs exit automatically with code
0 (completed), 1 (aborted/failed) or 2 (did not start).
macOS and Windows hidden-window runs still require a graphical desktop session.
`r_windowHighDPI 0` makes windowed dimensions physical pixels and requires
`vid_restart`. Compare equal drawable sizes and use `r_ptRenderScale 1` for
full-resolution frame pairs.

For a batch matrix, run [benchmark.sh](../benchmark.sh):

```sh
D3_BASEPATH=/path/to/doom3 ./benchmark.sh demo1
```

Override `D3_PRESETS`, `D3_BACKENDS` or `D3_RESOLUTION` as needed.
After an interrupted live sequence, restore `com_fixedTic 0` for normal play.

## Reports and telemetry

Reports are local, below `screenshots/ptreports/` or `screenshots/glreports/`
in `fs_savepath`: `metadata.json`, `frames.csv`, `settings.csv`, `telemetry.csv`.
`r_ptCaptureReport 0` disables reports; `r_ptCaptureTelemetry 0` disables sensors.
GPU stage timings exclude scene uploads, BVH building and readback; use wall
timings for total cost. Review reports before sharing: local paths are recorded.

Live telemetry runs independently via `r_ptUI telemetry`.
Unsupported or failed readings stay blank/gapped, never fabricated zeros.
Platform providers use the same sensor/CSV schema. Apple GPU memory is
driver-reported in-use unified memory, not dedicated VRAM or process memory.

Optional Apple power/clocks require the external
[collector](../scripts/apple-powermetrics.sh) and an absolute snapshot path in
`r_ptApplePowerSnapshot`. It requires separately authorized sudo for Apple's
tool; run the writer and game as your normal user. The engine never runs sudo.

## Development

- PT sources share [clang-format settings](../neo/renderer_pt/.clang-format),
  validated with clang-format 17. Preserve GPU layouts, include order and math.
- Regression sources are local-only and ignored by Git. Keep `TESTS=OFF`
  unless local test sources are present.
