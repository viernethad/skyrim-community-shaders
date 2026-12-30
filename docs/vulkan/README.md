# Vulkan in CSX: a working reference

This branch shows how Vulkan work can run inside Community Shaders Expanded (CSX) for Skyrim VR while the game itself keeps drawing with Direct3D 11. Use it as a reference when you bring a Vulkan feature, or Community Shaders' (CS) render graph, into CSX.

It is an experiment, not a release. Everything is off unless you build it in and switch it on, and the Direct3D 11 path stays as the fallback.

## The idea

Skyrim VR draws with Direct3D 11. DXVK carries those calls out on a Vulkan device. CSX asks DXVK for that device and records Vulkan work of its own on the same textures, in the same frame. Nothing is copied to another API and back.

```
Skyrim VR ──D3D11──> DXVK ──> Vulkan device <── CSX: compute passes, render graph, FSR
```

## Branches

| Branch | What it adds |
|---|---|
| `vulkan/render-graph` | DXVK loader, access to DXVK's device, CS's render graph, six effects on it |
| `vulkan/fsr` | DXVK loader, access to DXVK's device, AMD FSR 4.1.2 on Vulkan. Without the render graph |

Both start from CSX `refactor/vr-only` at 4721da680 (3.22.0 in development). They also carry a few fixes that are not about Vulkan, such as smaller render targets at startup.

## What works

Tested in Skyrim VR with a simulated headset at 2940 x 2940 per eye, on Linux with Proton and one AMD RDNA 4 card. Outside the game each graph effect was compared with its Direct3D 11 shader, value by value.

| Effect on the graph | Against Direct3D 11, outside the game | Ran in the game |
|---|---|---|
| Terrain Shadows, Image Based Lighting | equal | yes |
| Screen Space Shadows, Skylighting, Dynamic Cubemaps | equal within rounding | yes |
| Screen Space GI: occlusion, indirect light, denoiser, blur, stereo sync | equal within rounding | yes |
| Screen Space GI: specular light, stereo reprojection, centre mask | equal within rounding | no |

**Speed:** the graph is not faster. Five effects on it cost at most about 0.1 ms more per frame, which is near the noise of the measurement.

**FSR 4.1.2 on Vulkan** (branch `vulkan/fsr`), against CSX's way through Direct3D 12, one or two sessions each, whole frames without a frame limit:

| | Typical frame, two places | Slowest 1 %, two places | Highest graphics memory |
|---|---|---|---|
| Direct3D 12 | 8.64 and 11.66 ms | 9.3 and 14.0 ms | 13.0 GB |
| Vulkan | 8.56 and 11.65 ms | 9.2 and 12.0 ms | 13.8 GB |

The main menu was 1.7 ms slower with Vulkan. Neither that nor the extra memory is explained.

**Not tested:** Windows, NVIDIA and Intel cards, a real headset, the picture in motion.

**Still on Direct3D 11:** everything else, among it the game's own draws. In Screen Space GI also foveated sampling through OpenComposite Unleashed, and specular light together with stereo reprojection.

## Where to look

Files under `src/RenderGraph` and the `ORG*` files exist only on `vulkan/render-graph`.

| File | Purpose |
|---|---|
| `src/BundledDxvk` | Loads a DXVK that lies beside the plugin, before any other hook |
| `src/Vulkan/DxvkInterop` | DXVK's device, the Vulkan image behind a D3D11 texture, submitting commands |
| `src/Vulkan/DxvkInteropSelfTest` | Copies a texture on Vulkan every frame and checks its colour. The smallest example |
| `src/Vulkan/VulkanFsr` (`vulkan/fsr`) | FSR for two eyes on DXVK's device |
| `src/RenderGraph/RenderGraphRuntime*` | Starts the graph on DXVK's device and runs its epochs in DXVK's command list |
| `src/RenderGraph/DxvkImageImport` | D3D11 textures as graph resources |
| `src/RenderGraph/SharedConstants`, `RunGate`, `PassRevision` | Constant buffers for graph passes, switching passes per frame, reusing recordings |
| `src/Features/*/ORG*` | One effect each. `ORGTerrainShadows` is the easiest to read, `ORGScreenSpaceGI` the largest |
| `package/Shaders/Common/OrgResources.hlsli` | Lets one shader file compile for both D3D11 and the graph |

## Build

Without the options below nothing of this is compiled in, except the DXVK loader, which does nothing without its files.

| CMake option | Effect |
|---|---|
| `CSX_VULKAN_HEADERS` | Folder with `vulkan/vulkan_core.h`. Turns on the access to DXVK's device and FSR |
| `CS_ORG_ROOT` (`vulkan/render-graph`) | Folder with BasicRHI, BasicTelemetry, OpenRenderGraph and ORGModuleServices side by side. Turns on the graph |

Versions used, all from <https://github.com/panthuncia>: BasicRHI 300a879, BasicTelemetry 617c09d, OpenRenderGraph b018b3d, ORGModuleServices ce196dc.

> **Licences:** only OpenRenderGraph comes with a licence file. The other three state none, so they are not part of this repository, and programs built with them should not be passed on until their author has clarified it.

Files needed at run time:
- The graph needs CS's DXVK fork as `dxvk_d3d11.dll` and `dxvk_dxgi.dll` (tested: 2907fed8e, b926a24c6) in `SKSE/Plugins/CommunityShaders/bin`, and the DirectX shader compiler. Plain DXVK lacks the functions the graph uses.
- The device access alone, and so the self-test, also works with an unchanged DXVK such as Proton's.
- FSR needs AMD's signed Vulkan libraries from the FSR SDK 2.4 in `Data/Shaders/Upscaling/FidelityFX`.

## Switches

Environment variables, read once at start:

| Variable | Effect |
|---|---|
| `CS_ORG=1` | Effects run on the render graph |
| `CSX_FSR_VULKAN=1` | FSR runs on Vulkan |
| `CSX_SYSTEM_D3D11=1` | Do not load the DXVK beside the plugin |
| `CSX_VULKAN_SELFTEST=1`, `CSX_GRAPH_SELFTEST=1` | Self-tests; one log line per 1,000 frames |
| `CS_ORG_STREAM=0` | Submit epochs on their own instead of inside DXVK's command list |
| `CS_ORG_REUSE=0` | Record every epoch anew |
| `CS_ORG_PASS_STATISTICS=1` | Time every pass. Costs more than a small pass itself |

`CSX.log` names each effect that is on the graph. Without that line the effect is on Direct3D 11, and a measurement says nothing about Vulkan.

## Moving one more effect

1. Read CS's version, `ORG*.cpp` on its branch `rtgi-vulkan`, if there is one.
2. Make the shader compile for both targets behind `CS_ORG_BINDLESS`. The Direct3D 11 bytecode must stay the same.
3. Write the pass after an existing `ORG*` file, add a `Segment` in frame order, and keep the D3D11 call as the fallback.
4. Give the pass a `Revision`. All that `Record` reads must be fixed with the pass, or lie in a latch or a run gate.
5. Compare the results with Direct3D 11 outside the game, including a case that must fail, before measuring in the game.

## Traps

**DXVK**
- DXVK holds back a `ClearRenderTargetView` until D3D11 uses the texture. A Vulkan pass then reads old content, and the late clear wipes what Vulkan wrote, without any error. `DxvkInterop::Submit` calls `TransitionSurfaceLayout` with equal layouts for every texture to prevent it.
- In DXVK's teardown callback the D3D11 context may be gone. Make no D3D11 call there.

**Render graph**
- Epochs are prepared ahead, on another thread, before the frame's values are known.
- Close a run gate at the start of every run, or its open bits outlive the run.
- Closed passes still cost barriers. Give work of different frames a segment of its own.
- Skyrim VR sets up and renders on different threads; see `MoveOwnerThread`.

**Shaders and textures**
- The shader compilers for D3D11 and Vulkan round differently. Compare against a D3D11 run with inputs one bit off, not against zero.
- The compiler for Vulkan follows HLSL 2021: no `?:` on vectors.
- Import a cubemap as six slices (`ImportD3D11CubeFaces`); as a cube it has no array view.
- Mips made by compute in R11G11B10 lose brightness at each step. Make them in half floats.

**FSR**
- CSX upscales through two functions: both eyes at once, or one at a time (`UpscaleRegion`) after a save is loaded. Both must go to Vulkan, or Direct3D 12 quietly does the work.
- A log line that something started does not prove that it does the work. `VulkanFsr` therefore counts its upscales, and those that Direct3D 12 did instead.

## Credits

- **[Community Shaders](https://github.com/community-shaders/skyrim-community-shaders) team**: the loader, the access to DXVK's device, the graph runtime and the effects' graph versions are ported from their branches `codex/vulkan-clean` (29726c766) and `rtgi-vulkan` (1277c1fa8), and their [DXVK fork](https://github.com/community-shaders/dxvk). GPL-3.0. Their AI policy: "AI-assisted work is accepted by this project, but vibecoding is not."
- **[CSX](https://github.com/ParticleTroned/skyrim-community-shaders) and its contributors**: the base of these branches, GPL-3.0-or-later with exceptions.
- **Panthuncia**: BasicRHI, BasicTelemetry, OpenRenderGraph and ORGModuleServices, used unchanged. No AI policy found.
- **[DXVK](https://github.com/doitsujin/dxvk)** by Philip Rebohle and contributors, zlib licence.
- **AMD**: FSR SDK 2.4. `ffx_api_vk.h` is MIT licensed.
- The code and this text were written with Claude (Anthropic, Opus 5.6) and tested as described above.
