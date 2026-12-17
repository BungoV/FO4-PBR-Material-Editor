# PBRM Editor

A standalone **OpenPBR 1.1 & legacy BGSM/BGEM** material editor, **Vulkan 1.2 / RTX Ray Query path-traced previewer**, **BC4/BC5/BC7 texture auto-packer**, and **CLI** for **Fallout 4 Fusion Shaders** and **Garden Engine**.

> **Full User & Format Guide:** See [`docs/DOCUMENTATION.md`](docs/DOCUMENTATION.md) for everything about the editor, `.pbrmsrc` / `.pbrm` v7 and `.bgsmsrc` / `.bgemsrc` formats, all 60+ OpenPBR + FO4 parameters, Link Mode, auto-packing, decompiling, drag-and-drop, portable data, and the `pbrm.exe` CLI.

An independent C++20 / Qt 6 / Vulkan 1.2 material authoring suite written from scratch with zero dependency on Bethesda's Material Editor. It supports full OpenPBR 1.1 authoring (`.pbrmsrc` ↔ `.pbrm` v7), native Fallout 4 legacy material editing and two-way conversion (`.bgsmsrc`/`.bgemsrc` ↔ `.bgsm`/`.bgem` ↔ `.pbrmsrc`), BA2 archive browsing, multi-submesh NIF/FBX/glTF/OBJ preview with a Scene Outliner, a `.hotspot` UV layout editor, geometry AO baking, and headless CLI/MCP batch automation.

## Current scope

- **Two-file `.pbrmsrc` ↔ `.pbrm` (v7) workflow:** Author loose textures (`.png`, `.tga`, `.tif`, `.exr`, `.psd`, `.jpg`/`.jpeg`, `.webp`, `.bmp`, `.dds`) and compile into GPU-optimal BC4/BC5/BC7/BC7 sRGB `.dds` + binary v7 `.pbrm` files, or decompile `.pbrm` back to editable `.pbrmsrc` + loose PNGs.
- **Native Legacy `.bgsm` / `.bgem` Support & Two-Way PBR Conversion:** Inspect, decompile, edit, and compile classic Fallout 4 `.bgsm`/`.bgem` materials (`.bgsmsrc`/`.bgemsrc`), browse directly inside `.ba2` archives, and convert to linked OpenPBR `.pbrmsrc` materials with per-input regeneration.
- **Vulkan 1.2 Raster & Hardware RTX Path-Traced Viewport:** Live OpenPBR 1.1 shading, 2D CDF HDRI importance sampling, hardware Ray Query path tracing with Vulkan A-Trous & NVIDIA OptiX RTX denoising, split-screen debug views, multi-submesh NIF/FBX/glTF/OBJ Scene Outliner, and interactive `.hotspot` layout editing.
- **Link Mode:** Share compiled `.dds` textures and channels across materials with zero VRAM duplication (drag `.pbrm`/`.pbrmsrc`/`.dds` directly onto any input card).
- **100% Portable:** Stores settings, preview environments, and caches in `data/` next to `PBRM Editor.exe` (zero Windows Registry writes).
- Nine focused shader families (`Standard`, `Hair`, `Eye`, `Landscape`, `Glass`,
  `Water`, `Unlit Effect`, `Simple Lit Effect`, `Physically Lit Effect`) plus
  the `Advanced` validation/authoring superset (10 total).
- Primary plus optional Secondary and Tertiary UV texture sets, including
  explicit overlay-to-UV0 layout mirroring and independently authored
  transforms/animation. The Tertiary layer can source either mesh UV channel
  and composites above the Secondary layer.
- A dedicated Landscape workflow: ordinary UV pages are hidden and terrain
  base-color, normal/height, RMAOS, height, and macro arrays live together.
- World-space resources such as the fallback environment cubemap remain outside
  both UV sets.
- Packed-channel enable/fallback controls, per-texture and page-wide
  texture/constant source controls, automatic fallback-field dependencies,
  and individual plus page-wide folding.
- Compact checked input toggles and a visibly muted inactive Secondary UV layer.
- Base color, tint masks, normal/height, RMAOS, emissive, subsurface,
  clearcoat, surface effects, gradients, dynamic normals, displacement,
  decals, landscape, hair, vegetation, eye, glass, water, and effect inputs.
- Standard-surface anisotropy (tangent map with rotation and strength), bent
  normals driving ambient diffuse direction and cavity-aware specular
  occlusion, retroreflection constants, a transmission-lobe tint, and a
  clearcoat authorable per UV layer with OpenPBR-style coat tint/absorption.
- Height Blend layer coverage compares Normal+Height blue channels so
  overlays settle into recesses; the preview BRDF applies Kulla-Conty
  multi-scatter energy compensation and optional screen-space specular
  anti-aliasing.
- Runtime-owned Surface States (PBRM v5): state behavior — behavior tags and
  interaction physics (liquids wash particulates, thermal dries liquids and
  melts frost into liquid), albedo/roughness/F0 responses, sparkle, blackbody
  glow, directionality, streaking, animated rain ripples and drips, gain/dry
  rates, retention, and map-guidance weights — lives in a
  `FO4.PBRM.SurfaceStateDefinitions` JSON defined once globally, never per
  material. The material contributes physical inputs only: porosity in RMAOS
  alpha (or a constant, or the `saturate(roughness × (1 − metallic))`
  heuristic), signed curvature in Normal alpha (edge shedding, cavity
  collection, cavity specular occlusion on direct light, subsurface scatter
  broadening), plus AO/height/roughness/metallic/emissive read directly, and
  the small Surface Response bindings (adhesion constant, shelter vertex
  channel, StateMasks name bindings for hero placement). Wetness / Dust /
  Frost / Heat / Blood ship as built-in defaults; Settings can export the
  starter definitions JSON or preview a modded set; the preview's States tab
  simulates amounts with a looping weather timeline (rain storm, dust storm,
  blizzard, heat wave). Legacy v4 materials migrate on load, with batch
  operations to extract authored states to a definitions JSON and strip the
  retired data; landscape materials additionally offer stochastic hex-tile
  anti-tiling.
- Multi-material asset preview: imported multi-submesh models can assign a
  saved .pbrm to each submesh (Scene tab → Materials…). Assigned submeshes
  render their material through the standard PBR path while the edited
  document keeps full fidelity on the rest; assignments persist next to the
  mesh in a .pbrmset sidecar.
- A Half-Life: Alyx-style bottle liquid for the glass families: a fill plane
  clips the container mesh into a liquid volume with depth absorption, a lit
  flat cap, a meniscus band, and a damped spring that sloshes the surface when
  the preview object is moved or rotated.
- UV1 overlay composition, vertex-painted layer selection, pattern reveal,
  gradient alpha, and independent UV transform/animation authoring fields.
- Per-layer oscillators for non-linear "breathing" animation: each UV layer
  gets a waveform (sine, triangle, pulse, eased breathing), frequency, and
  phase driving independent amplitudes for UV scale/offset/rotation, emissive
  pulse, coverage/opacity fade, and normal-strength swell — composing with
  the linear scroll/rotation animation and previewing on the scrubbable clock.
- World and Object Planar coordinate sources preview live, including true
  three-tap normal-weighted triplanar for the primary layer's core maps
  (secondary/tertiary triplanar and auxiliary samples use the dominant-axis
  projection).
- Channel-audit extras: bent normals carry a baked occlusion-cone channel for
  measured specular occlusion, six-way smoke gains an alpha fire mask with a
  blackbody self-illumination ramp, flipbooks accept an optional motion-vector
  map that advects frame cross-fades, a tiling detail normal covers close-range
  micro-surface, landscape layers pack surface-state porosity into the normal
  array's alpha, and single-channel inputs get BC4 bake suggestions plus
  validation when fed multi-channel textures. Packed-texture export generates
  mean-preserving per-channel mips; normal-map exports vector-average and
  renormalize each mip, and RMAOS exports can fold a paired normal map's
  variance into the roughness chain (Toksvig) so minified speculars stop
  aliasing without changing mip 0.
- A particle compositing stack for the effect families: per-layer flipbooks
  (grid, age/time/constant drivers, loop modes, frame cross-fade), polar
  coordinates, extended layer blends (Screen, Subtract, Min, Max, Overlay),
  modifier layers whose RG field distorts or flow-advects the primary layer
  and whose alpha erodes it over particle age with a glowing edge, palette
  remap through the Particle Gradient or a procedural blackbody ramp,
  per-particle start-frame/phase/hue variation, and edge-on plus camera-near
  fades. The viewport's Particle Simulation controls scrub or auto-loop age
  and seed.
- Blender-style numeric fields: hover to reveal arrows, then drag left/right.
  Hold Shift for fine movement or Ctrl for coarse movement.
- A project-native color picker matching the Wild Wasteland NifSkope visual
  language: previous/current swatches, HSV field, RGB/HSV/alpha controls, hex,
  preset and custom palettes, plus a multi-monitor screen eyedropper.
- DDS/BC1-BC7 and ordinary-image thumbnails with R/G/B/A isolation, resolution,
  compression, color-space, channel, mip-count, and file-size diagnostics,
  including inline mip/color-space/compression warnings and portable-path state.
- Texture drag-and-drop and optional discovery of matching base-color, normal,
  RMAOS, and emissive maps in the same directory.
- Ordered texture sources for loose mod folders, a Fallout 4 Data/Textures
  directory, and Fallout 4 DX10/GNRL BA2 archives. Loose files override archive
  entries, and selected files are authored relative to their `Textures` root.
- A searchable NifSkope-style texture browser merges configured loose and BA2
  assets, identifies their source, previews supported formats, and assigns the
  portable virtual path directly to a texture input.
- A live **Vulkan 1.2** OpenPBR 1.1 material preview on a camera-facing plane,
  cube, sphere, or imported static FBX / glTF / OBJ / Fallout 4 NIF mesh. It
  includes UV0/UV1/UV2/Combined and multi-submesh selection, perspective/orthographic
  and axis views, a generated studio cubemap, DDS cubemaps and floating-point
  2:1 OpenEXR preview environments, an independently rotatable key/fill/rim
  light rig, lighting presets (including Rim Backlight and Overhead Softbox
  studio rigs), exposure, selectable tonemap operators (ACES, AgX, Reinhard,
  Linear, GT7), backgrounds, a scalable ground plane, PCSS-style
  contact-hardening key-light shadows, depth-based SSAO, physical glare &
  separable compute bloom, a camera turntable, overlay-free PNG viewport
  screenshots, split-screen comparison, material debug views, and a
  Substance-style PBR Validation render mode that false-colors non-physical
  albedo/metallic values.
  A progressive hardware **Vulkan RTX Ray Query path-traced reference mode**
  (adaptive GPU batching with 2D CDF HDRI importance sampling, Vulkan A-Trous
  and NVIDIA OptiX RTX AI denoising) renders true soft area shadows,
  multi-bounce indirect light, transmission, and traced reflections for
  ground-truth material checks.
  Specular image-based lighting uses a GGX-prefiltered cubemap across its full
  roughness mip range and a generated split-sum BRDF lookup table; the sharp
  source cubemap remains separate for the background and mirror reflections.
  Navigation matches Wild Wasteland NifSkope: MMB orbit, Shift+MMB pan, RMB
  dolly, wheel zoom, Shift+LMB key-light rotation, F frame, Numpad 1/3/7 axis
  views, and Numpad 5 projection. Preview setup is an editor preference and is
  never serialized into `.pbrm`.
- The core preview evaluates UV transforms and animation, Primary/Secondary
  shader-space layering, packed-channel overrides, alpha-test and blend
  composition, material IBL scales/rotation, and Base/Gradient alpha sources.
  It no longer alpha-composites encoded normal or RMAOS images.
- Static FBX loading uses the vendored MIT-licensed `ufbx` importer, and the
  native Fallout 4 NIF path reads BSTriShape-family geometry and vertex colors.
  Meshes are
  triangulated, centered, normalized, and supplied with generated normals or
  tangents when missing. NIF skinning and mesh animation are deliberately ignored;
  skinned NIFs are shown in bind pose.
- The material preview covers the core Primary/Secondary base color, normal,
  RMAOS, emissive, gradients, coverage, and height inputs. It previews single-sample offset,
  parallax occlusion mapping, and key-light self-shadowed POM from Primary or
  Secondary Normal Blue / Separate Height sources, with adaptive quality
  presets, expert ray-step overrides, grazing fade, and optional UV clipping.
  Tessellated true displacement, dynamic normals, tint masks, surface fuzz (sheen),
  glints, iridescence, clearcoat, subsurface/transmission, hair lobes, glass,
  water/foam, eye/cornea, vegetation wind, projected-decal channel masks,
  distortion, and distinct unlit/simple-lit/full-PBR effect paths are evaluated
  in the standalone viewport. Landscape mode can select individual DDS array
  slices and applies the authored macro color/roughness variation. Scene-only
  integrations such as runtime LAND weights, scene color, shadows, fog, and
  motion-vector history use isolated-preview approximations where applicable.
- Per-channel source swaps on packed inputs: any channel of RMAOS, normal, or
  other packed textures can be redirected to a channel of another file (with
  inversion for gloss-to-roughness). Thumbnails and the preview show the
  composited result, and Export Packed Texture bakes it to a game-ready DDS —
  BC1/BC4/BC5/BC7 with generated mip chains via the vendored rgbcx/bc7enc
  encoders, plus uncompressed DDS and PNG.
- Global cross-page search with direct navigation; complete texture-input and UV
  layer copy/paste/reset; default/override/runtime/invalid state badges.
- Starting templates for metal, painted metal, plastic, glass, skin, vegetation,
  hair, water, physically lit effects, and landscape materials.
- Validation with quick-fixes: findings render as severity-ordered rows, and
  findings with a safe automatic remedy carry a Fix button (each fix is a
  single undo step and re-validates immediately); texture-file findings stay
  manual by design. Plus undo/redo, recent materials and last-session reopen,
  an authored-overrides comparison page, Ctrl+Backspace field reset,
  expert-mode overrides, and root-relative portable paths.

The editor defines, packs, and previews authoring data; **Fallout 4 Fusion Shaders**
and **Garden Engine** render the saved materials in game. Animated/skinned NIF
evaluation and Creation Kit integration remain separate follow-up work.

## Build

The project uses qmake and the same Qt 6 / MinGW UCRT64 toolchain as the custom
NifSkope fork, plus DXC for compiling the Vulkan 1.2 HLSL shaders to SPIR-V.

```powershell
$env:Path = 'C:\msys64\ucrt64\bin;C:\msys64\usr\bin;' + $env:Path
.\scripts\compile_vk_shaders.ps1   # optional unless shaders/vk/*.hlsl changed
qmake6 PBRMaterialEditor.pro
mingw32-make -f Makefile.Release -j8
```

The executable is written to `bin/PBRM Editor.exe`. The console companion builds
from `cli/PbrmCli.pro` the same way and lands at `bin/pbrm.exe`.

To download and MD5-verify the 9 optional CC0 2K Poly Haven `.exr` preview
environments (excluded from git to keep the repo lightweight):

```powershell
.\scripts\fetch_environments.ps1
```

Create a portable folder (including the MSYS2 runtime dependencies omitted by
`windeployqt`) with:

```powershell
.\scripts\package.ps1
```

## Command line (`pbrm.exe`)

Every headless-capable operation has a CLI verb (and new features ship with
theirs). The portable package includes `pbrm.exe` beside the editor:

```text
pbrm validate [--texture-root <dir>] [--json] <files or folders...>
pbrm migrate [--dry-run] <paths>            # re-save on the current schema
pbrm extract-states <paths>                 # legacy states -> definitions JSON sidecars
pbrm strip-legacy [--dry-run] <paths>       # remove legacy surface data
pbrm set-setting --section S --key K --value V [--dry-run] <paths>
pbrm repair-paths [--texture-root <dir>] [--dry-run] <paths>
pbrm export-definitions <file.json>         # built-in surface state definitions
pbrm export-json <paths>                    # readable .pbrm.json sidecars
pbrm pack --material <m.pbrm> --slot <key> --out <f.dds>
          [--set UV0] [--format bc1|bc4|bc5|bc7|bc7-srgb|rgba8]
          [--no-mips] [--toksvig <normal>] [--texture-root <dir>]
pbrm inspect [--texture-root <dir>] <textures> # diagnostics + channel statistics
pbrm compile [--dry-run] [--texture-root <dir>] [--out-pbrm <path>]
             [--out-textures <dir>] [--prefix <rel>] <file.pbrmsrc|file.pbrm>
pbrm decompile <file.pbrm> [--out <file.pbrmsrc>] [--texture-root <dir>]
pbrm decompile-mod <modDir> [--out <outDir>] [--texture-root <dir>]
pbrm set-slot --slot <key> --path <tex> [--set UV0] <paths>
pbrm disable-slot --slot <key> [--set UV0] <paths>
pbrm copy-slot --from <src.pbrm> --slot <key> [--set UV0] <paths>
pbrm set-subsurface [--thin-walled true|false] [--weight <f>] [--mode <m>] <paths>
pbrm material-info <.bgsm/.bgem files>        # parsed material field dump
pbrm bake-ao --mesh <nif/fbx> --out <image>   # geometry AO from a reference mesh
             [--size <px>] [--directions <n>] [--strength <exp>]
pbrm mcp                                      # run the JSON-RPC MCP server on stdio
```

`compile` packs loose source textures from `.pbrmsrc` into deduplicated BC7/BC5/BC4
`.dds` maps and emits a compiled v7 `.pbrm`, skipping unchanged outputs and removing
stale `.dds` files. `decompile` and `decompile-mod` unpack compiled v7 `.pbrm`
materials and their `.dds` channels back into editable `.pbrmsrc` + lossless PNGs.

Reporting verbs accept `--json`; exit codes are 0 (clean), 1 (findings or
failures), 2 (usage). `--texture-root` overrides the editor's configured
sources so CI machines behave predictably. The GUI executable keeps
`--validate` and `--ui-smoke` as compatibility aliases.

## Tests

```powershell
Set-Location tests
qmake6 MaterialDocumentTests.pro
mingw32-make -j4
..\bin\MaterialDocumentTests.exe
```

The tests validate all shader identifiers, complete `.pbrm` save/load
round-trips, UV and specialized resource state, settings, invalid-container
rejection, DDS/BC7 channel decoding, compressed BA2 texture reconstruction and
browser enumeration, DDS texture-array slice selection, procedural preview
geometry and displacement tessellation, tangent/normal generation,
normalization, optional real-FBX import via `PBRM_TEST_FBX`, and optional real
Fallout 4 NIF import via `PBRM_TEST_NIF`. A real BC7
texture can be supplied through `PBRM_TEST_BC7`.

Third-party source and licenses are in `third_party/ufbx/`,
`third_party/detex/`, `third_party/tinyexr/`, and `third_party/bc7enc/`
(rgbcx/bc7enc BC1–BC7 encoders used by packed-texture export).

## PBRM format

- **PBRM v7 (current, OpenPBR 1.1):** See [docs/PBRM-v7-OpenPBR.md](docs/PBRM-v7-OpenPBR.md) and [docs/DOCUMENTATION.md](docs/DOCUMENTATION.md). Authoring lives in `.pbrmsrc` (loose lossless textures + OpenPBR parameters); `pbrm compile` / **Compile** auto-packs active channels into deduplicated BC4/BC5/BC7 `.dds` maps with swizzled `textures[]` bindings and auto-folded scalar constants inside a compiled v7 `.pbrm`.
- **PBRM v6 / v5 / v4 (legacy compatibility):** See [docs/PBRM-v6.md](docs/PBRM-v6.md), [docs/PBRM-v6-Specular.md](docs/PBRM-v6-Specular.md), and [docs/SurfaceStates-Architecture.md](docs/SurfaceStates-Architecture.md). Version 6 replaced authored dielectric F0 with OpenPBR specular weight and IOR; version 5 moved surface state behavior into runtime-owned definitions (`FO4.PBRM.SurfaceStateDefinitions`); v4 files load through in-memory migration. Both **Fallout 4 Fusion Shaders** and **Garden Engine** read the compiled `.pbrm` formats.

## Changelog

### 2026-12 — Vulkan 1.2 + RTX Ray Query, PBRM v7 auto-packer, legacy BGSM/BGEM, and Garden Engine

- **Full Vulkan 1.2 viewport & hardware RTX Ray Query path tracer:** Replaced the legacy OpenGL 3.3 / CPU BVH renderer with a native Vulkan 1.2 OpenPBR 1.1 rasterizer and hardware Ray Query path tracer featuring 2D CDF HDRI importance sampling, adaptive GPU batching, Vulkan A-Trous & NVIDIA OptiX RTX AI denoising, GT7 tonemapper, and physical glare/bloom.
- **PBRM v7 `.pbrmsrc` ↔ `.pbrm` auto-packer & Link Mode:** Two-file authoring/compile workflow with optimal BC4/BC5/BC7 packing, constant-channel folding, incremental hash-based skips, stale `.dds` cleanup, cross-material Link Mode, and full `decompile` / `decompile-mod` round-tripping.
- **Native legacy `.bgsm` / `.bgem` authoring & two-way PBR conversion:** Direct viewing, decompiling, editing, and compiling of Fallout 4 `.bgsm`/`.bgem` materials (`.bgsmsrc`/`.bgemsrc`), `.ba2` browsing, and two-way linked conversion to OpenPBR `.pbrmsrc`.
- **Workflow & tooling:** Multi-submesh Scene Outliner (NIF/FBX/glTF/OBJ) with `.pbrmset` sidecars, `.hotspot` UV layout editor, per-tab `QUndoGroup` undo/redo with configurable history limit, AI texture upscaling & authoring tools, `pbrm.exe` CLI, and stdio MCP server.

### 2026-09-17 — OpenPBR alignment (preview and format)

- **Energy accounting** - the thin film is folded into the base Fresnel (an
  energy-neutral blend with and without film) instead of an additive rim; the
  coat tint is OpenPBR `coat_color` (the normal-incidence colour) applied over
  the refracted path length; the Clearcoat slot gains `darkening` (OpenPBR
  coat_darkening, default 1) and `anisotropy` (along the base tangent).
- **Fuzz is the Zeltner-2022 SGGX sheen** through its 32×32 LTC table
  (tizian/ltc-sheen, Apache-2.0, `src/fuzzltc_table.h`); `fuzzColor` is the
  fuzz's own albedo and `fuzzStrength` is a 0..1 weight (default 1); the lobe
  sits above the coat and dims what is beneath by its albedo.
- **Metals take the Specular Color as their F82 edge tint** (preview; the
  runtime keeps the dielectric use until FO4CS lands the term).
- **Emission is in nits** - `luminance` replaces `intensity` on every
  Emissive slot; 100 nits is the preview's display white, old documents load
  as intensity × 100 and the converter writes emittance × 100.
- **Diffuse roughness** - `diffuseRoughness` on Base Color, shaded as EON.
- **Transmission depth** - `absorptionDistance` is documented as OpenPBR
  `transmission_depth` (the same Beer law; nothing changed in the shading).

### 2026-09-17 — Retroreflection input, sheen is fuzz

- **Retroreflection input** - retroreflection is its own texture slot
  (`primaryRetroreflection`, R = retro mask with the usual override + constant)
  carrying `retroStrength` (default 1) and `retroWidth`. The slot checkbox is
  the switch. Documents that kept the retro pair on Surface Effects, or in the
  old Shading group, move it on load; a lit strength enables the slot.
- **Sheen is fuzz** - the Surface Effects sheen keys and labels are now fuzz
  (OpenPBR's term): `overrideFuzz`, `fuzzFallback`, `fuzzStrength`,
  `fuzzRoughness`, plus a `fuzzColor` tint (OpenPBR `fuzz_color`, white = no
  change). Sheen-keyed documents migrate on load.
- **Every channel has its override** - the six-way lightmaps' RGB directions,
  the four surface state masks and the interior map's lit-window alpha gained
  the editor-wide override toggle + constant. Documents authored before the
  toggles existed keep reading their maps (the loader writes the toggles off
  for a pathed slot). The RMAOS subtitle now says "A specular weight" (it
  still said F0 after v6).

### 2026-09-16 — PBRM v6, feature parameters on their inputs, specular color override (v0.5.0)

- **PBRM v6** - the authored dielectric F0 is gone: RMAOS alpha carries the
  OpenPBR specular weight (texel 255 = 1 = default) and the level is a specular
  IOR, a constant (1.5 = F0 0.04) or the Specular Color map's alpha over a
  ceiling (4.25, so IOR 1.5 is texel 90). The 0.16 conductor guard went with the
  F0 it guarded. The Normal slot's alpha is a selector: None / Curvature / Cone
  Map (reserved). Old documents load exactly; authored F0 or tint-coverage
  alphas are marked and repacked by the validation quick-fix or `pbrm migrate`
  (`.v5.bak` beside every rewritten file). Spec: `docs/PBRM-v6.md`; runtime
  contract: `docs/PBRM-v6-Specular.md`.
- **Feature parameters live on their texture input** - specular IOR on Specular
  Color, the subsurface profile/weight/transmission/thickness on Subsurface,
  sheen/glints/film/retro on Surface Effects, hair lobes on Hair Direction and
  Hair Scatter, glass on Transmission Absorption, the eye on Cornea and Iris
  Masks. The Shading page keeps Core, Water, Bottle liquid and Unlit. The slot
  checkbox is the feature switch; the "Disabled" subsurface mode is gone.
  Shading-page groups migrate on load and leave the file.
- **Specular Color RGB override** - the slot carries the editor-wide RGB
  override (toggle + constant colour, white = no change) beside the IOR
  override, the IOR constant and the map ceiling. Authored maps keep being read.

### 2026-09-03 — A specular color map

- **Specular Color slot** - a new texture input, `primarySpecularColor`: RGB is
  a specular tint and alpha is how much of it applies. RMAOS alpha carries the
  dielectric F0 as a single grey number, so until now a material had no way to
  say that its own specular reflection is colored — a green bottle, a tarnish
  film, colored lacquer. Following OpenPBR's `specular_color`, the map **tints**:
  it multiplies the reflectance level RMAOS still owns, so it can darken or
  shift the hue and can never raise reflectivity. White RGB and zero weight are
  both the exact identity, and a material without the map renders exactly as it
  did before. Metals are untouched — their F0 is the base color, and a metal's
  82-degree edge tint is an angular effect this shading model does not carry.
  The slot had no constants at first; since 2026-09-16 it carries the RGB
  override (`overrideColor`, `color`) and the specular IOR (see PBRM v6). The "Specular F0"
  render mode now shows the resolved color, and the preview clamps the
  dielectric level to 0.16 the way the runtime always has.
- **Converter** - Fallout 76 materials get the hue of their `_r` reflectance
  map, which the F0 luminance used to throw away (the level still goes to RMAOS
  alpha, so only the color is new), and only where the map is genuinely colored.
  Fallout 4 materials get their own `cSpecularColor` constant, which the game's
  deferred renderer discards and which 15% of vanilla materials actually author
  — a Fallout 4 `_s` map is BC5, specular strength and gloss, with no color in
  it to take. Both write `<name>_SC.dds` beside the other converted textures.
- **Format** - `docs/PBRM-v6.md` gained the socket as an additive row. No schema
  version change: a document written before this parses unchanged, and a
  consumer that ignores the socket renders what it always rendered.

### 2026-09-03 — The Material Converter is experimental and opt-in

- **Converter gated behind an option** - Settings > Preview Cubemaps… (the
  Editor Settings dialog) gained an **Experimental: Material Converter**
  checkbox, off by default and stored as `Interface/experimentalConverter`.
  While it is off the converter is not merely disabled: the "Material
  Converter" row is never added to the workspace dropdown, and the switcher
  itself is hidden, because a one-destination dropdown is dead UI. Turning the
  option off while the converter is open returns the window to the Material
  Editor first, so the workspace stack and the window title never point at a
  mode the switcher can no longer name. The `--converter` / `--converter-scan`
  verification flags still open it, enabling the gate for that session only and
  never writing the stored setting.

## License

Copyright (C) 2026 Bungo (BungoV)

GPLv3 (see `LICENSE`), matching the Community Shaders ecosystem. The vendored
`third_party/bc7enc` texture encoder is MIT licensed and keeps its own license
file. Qt 6 is used under LGPLv3.
