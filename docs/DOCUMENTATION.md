# PBRM Editor — Complete Documentation

**PBRM Editor** (`PBRM Editor.exe` + headless companion `pbrm.exe`) is a standalone C++20 / Qt 6 / Vulkan 1.2 material authoring tool and texture compiler for **Fallout 4 Fusion Shaders (OpenPBR 1.1)**.

It implements a Source 2–style two-file authoring pipeline (**`.pbrmsrc`** → **`.pbrm` v7**), a live **Vulkan Real-Time & Hardware Ray-Traced (RTX) Path-Traced** viewport, automatic **BC4 / BC5 / BC7 / BC7 sRGB** channel bin-packing, **Link Mode** for sharing packed textures across materials, and **100% portable storage**.

---

## Table of Contents

1. [Installation & Portable Data](#1-installation--portable-data)
2. [The Two-File Format: `.pbrmsrc` vs `.pbrm` (v7)](#2-the-two-file-format-pbrmsrc-vs-pbrm-v7)
3. [Recommended Project Folder Structure](#3-recommended-project-folder-structure)
4. [Editor Interface & Workflow](#4-editor-interface--workflow)
5. [All Material Parameters (OpenPBR 1.1 + FO4 Extensions)](#5-all-material-parameters-openpbr-11--fo4-extensions)
6. [Compiling & Auto-Packing (`.pbrmsrc` → `.pbrm`)](#6-compiling--auto-packing-pbrmsrc--pbrm)
7. [Link Mode (Sharing Packed `.dds` Textures Across Materials)](#7-link-mode-sharing-packed-dds-textures-across-materials)
8. [Decompiling (`.pbrm` → `.pbrmsrc` + Loose PNGs)](#8-decompiling-pbrm--pbrmsrc--loose-pngs)
9. [Drag-and-Drop & Right-Click Reference](#9-drag-and-drop--right-click-reference)
10. [3D Preview Viewport (Real-Time Vulkan & Path-Traced RTX)](#10-3d-preview-viewport-real-time-vulkan--path-traced-rtx)
11. [Headless CLI (`pbrm.exe`) & Batch Compile](#11-headless-cli-pbrmexe--batch-compile)
12. [Keyboard Shortcuts](#12-keyboard-shortcuts)

---

## 1. Installation & Portable Data

Extract the release folder anywhere on disk (no installer required, no Windows Registry writes).

```
PBRM Editor/
  PBRM Editor.exe          # GUI material editor
  pbrm.exe                 # Headless CLI companion (validate, inspect, convert, etc.)
  README.md
  licenses/                # Third-party licenses (bc7enc, detex, tinyexr, ufbx)
  data/                    # Created automatically on first launch (100% portable)
    FO4CommunityShaders/
      PBRMaterialEditor.ini    # All app preferences, recent files, saved mod folders
    preview-environments.ini   # Custom HDRI / cubemap catalog
    cache/
      vk_pipeline_cache.bin    # Vulkan shader pipeline cache
      thumbnails/              # Thumbnail cache
      env_cubemaps/            # Cached EXR cubemap conversions
```

> If you extract `PBRM Editor` into a read-only folder (such as `C:\Program Files`), it automatically falls back to `%LOCALAPPDATA%\FO4CommunityShaders\PBRMaterialEditor\` so nothing breaks.

---

## 2. The Two-File Format: `.pbrmsrc` vs `.pbrm` (v7)

PBRM Editor separates **authoring files** (human-editable, lossless source textures, never shipped to players) from **compiled runtime files** (game-ready binary `.pbrm` + GPU-packed `.dds` textures shipped in your mod).

### 2.1 `.pbrmsrc` — Authoring Source File (Work-in-Progress)
- **Format:** Plain UTF-8 JSON (`"schema": "FO4.PBRM.Source"`, `"schemaVersion": 1`).
- **What it stores:**
  - `document`: Every enabled input's loose source texture path (`.png`, `.tga`, `.tif`, `.tiff`, `.exr`, `.psd`, `.psb`, `.dds`, `.jpg`, `.webp`, `.bmp`), constant scalar/color fallback, per-input `texSettings_<param>` (max resolution, mip filter, adjustments), and `link_<param>` references.
  - `compileTarget`: The target Mod / Data folder, optional folder overrides, packing options, and incremental output hashes (`lastCompiledFiles` / `lastOutputHashes`) so recompiling only re-encodes changed textures and cleans up stale `.dds` files.
- **Where it lives:** In your working source folder (e.g., `MyModSource/Materials/...`). **Do not ship `.pbrmsrc` or loose `.png`/`.tga` files in your released mod.**

### 2.2 `.pbrm` (v7) — Compiled Runtime Material (Shipped in Your Mod)
- **Format:** 12-byte little-endian binary header followed by UTF-8 JSON:
  - Bytes `0..3`: ASCII magic `"PBRM"`
  - Bytes `4..7`: `uint32` version (`7`)
  - Bytes `8..11`: `uint32` JSON payload byte length
  - Bytes `12..`: UTF-8 JSON (`"schema": "FO4.PBRM.Material"`, `"schemaVersion": 7`)
- **Modular & forward-compatible:**
  - `textures[]`: Deduplicated array of portable relative `.dds` paths (forward slashes, relative to `Data/Textures/`). Each texture is loaded and bound once on the GPU.
  - `inputs{}`: Sparse map containing **only** the inputs used by this material. Omitted inputs use their OpenPBR 1.1 defaults. Adding or removing inputs in future versions never breaks existing `.pbrm` files.
  - Each entry in `inputs{}` is either:
    - A **texture binding**: `{ "tex": <index>, "swizzle": "<r|g|b|a|rg|rgb|rgba|rrr|ggg|bbb|aaa>" }` (any 1–4 character `[rgba]` swizzle including repeated-channel swizzles such as `"rrr"` for monochrome RGB folded into a single channel, plus `"srgb": true` only for monochrome sRGB folded into linear BC4/BC5 or a shared linear BC7 channel), **or**
    - A **constant**: number (`0.5`), hex color (`"#D8C4A0"`), or boolean (`true`).
  - Zero editor-only metadata (`swap*`, `texSettings_*`, `link_*`, `*_override`, `*_enabled`) ever appears in a compiled `.pbrm`.

#### Example Compiled v7 `.pbrm` JSON
```json
{
  "schema": "FO4.PBRM.Material",
  "schemaVersion": 7,
  "shader": "Standard",
  "requirements": {
    "standard.openPbrInputs": 1
  },
  "textures": [
    "clothes/vaultsuit/VaultSuit_bc_r.dds",
    "clothes/vaultsuit/VaultSuit_n.dds",
    "clothes/vaultsuit/VaultSuit_m_ao.dds"
  ],
  "inputs": {
    "base_color":         { "tex": 0, "swizzle": "rgb" },
    "specular_roughness": { "tex": 0, "swizzle": "a" },
    "geometry_normal":    { "tex": 1, "swizzle": "rg" },
    "base_metalness":     { "tex": 2, "swizzle": "r" },
    "ambient_occlusion":  { "tex": 2, "swizzle": "g" }
  },
  "settings": {}
}
```

### 2.3 Opening Compiled `.pbrm` Files (Read-Only Inspection)
Opening a compiled `.pbrm` in PBRM Editor loads it in **Read-Only Inspection Mode**:
- You can inspect all inputs, preview individual channels in the 3D/2D viewport, view exact swizzles on the **Compiled Maps** page, and inspect the live material in Real-Time or Path-Traced mode.
- Editing controls are locked so you never accidentally corrupt a compiled asset. Click **Decompile…** (or `File → Save As…` to save as `.pbrmsrc`) to create an editable working copy.

---

## 3. Recommended Project Folder Structure

Set up your working source folder to **mirror Fallout 4's `Data/` layout**:

```
MyModSource/                            # Your working folder (open in left Materials Browser)
  Materials/
    Flora/
      tree_green.pbrmsrc
      tree_autumn.pbrmsrc
  Textures/
    Flora/
      tree_green_base_color.png
      tree_green_geometry_normal.png
      tree_green_specular_roughness.png
      tree_autumn_base_color.png
```

When you compile to a Mod / Data folder (e.g. `MO2/mods/MyMod/`):
- `MyModSource/Materials/Flora/tree_green.pbrmsrc` automatically compiles to:
  - **Material:** `MO2/mods/MyMod/Materials/Flora/tree_green.pbrm`
  - **Textures:** `MO2/mods/MyMod/Textures/Flora/tree_green_*.dds`
- If your `.pbrmsrc` or source textures live outside `Materials/` or `Textures/`, the Compile dialog displays an amber warning banner so you catch structural mistakes early.
- You can optionally enable **Override material folder** or **Override textures folder** in the Compile dialog when a specific material needs a custom output path.

---

## 4. Editor Interface & Workflow

- **Left Panel — Materials Browser:** Browse, search/filter, create, rename (`F2`), duplicate, delete (`Del`), or drag `.pbrm` / `.pbrmsrc` files. Drop any folder onto the browser to change its root.
- **Top Bar — Multi-Tab Strip:** Work on multiple materials simultaneously (`Ctrl+N`, `Ctrl+W`, `Ctrl+Click` to multi-select tabs for batch save/close). Unsaved changes show a `•` indicator.
- **Center Panel — Navigation Tabs:**
  - **Overview:** Summary, validation diagnostics, and quick actions.
  - **Header:** Shader family (`Standard`, `Hair`, `Eye`, `Glass`, `Water`, `Landscape`, `Unlit/Simple/Physically Lit Effect`, `Advanced`) and render pass flags (`Receive shadows`, `Cast shadows`, `Receive fog`, `Receive decals`, etc.).
  - **Primary UV (UV0) / Secondary UV (UV1) / Tertiary UV (UV2):** One collapsible card per OpenPBR input. Active (enabled) cards are sorted to the top; toggle **Enabled only** to hide inactive inputs.
  - **Compiled Maps:** Inspects the compiled v7 `.pbrm` binary, showing every packed `.dds`, its format, exact channel swizzles, and folded constants.
  - **Hotspots:** Interactive UV hotspot rectangle editor (`.hotspot` sidecars are automatically copied alongside compiled `.pbrm` files).
- **Each Input Card (`OpenPbrInputCard`):**
  - `[✓]` Enable/disable this input (disabled inputs are 100% excluded from both preview and compiled `.pbrm`).
  - `[▼]` Expand/collapse card details.
  - `[Badge / Thumbnail]` Click to preview this input in the viewport; double-click to open the texture in your default image viewer.
  - `[🔗]` **Link Mode** — link this input to an existing compiled `.pbrm` or packed `.dds` (turns the card outline and button **orange**).
  - `[⚙]` **Texture Compile Settings** — per-input max resolution, mip filter, clamp U/V, encoding quality, uncompressed toggle, flip green (normals), brightness/offset, saturation, hue shift, and invert.
  - `[…]` Actions menu (`Open in Default App`, `Show in Explorer`, `Preview in Viewport`, `Link…`, `Texture Settings…`, `Fill Out Matching Maps…`, `Reset to Default`, `Copy Path`, `Clear` / `Unlink`).
- **Right Panel — 3D Material Preview:** Real-Time Vulkan PBR & RTX Path-Traced viewport with Scene, Lighting, Display, and Surface States tabs.

---

## 5. All Material Parameters (OpenPBR 1.1 + FO4 Extensions)

All 60+ inputs support either a **constant value** or a **texture map** (with optional per-input compile settings or Link Mode). Short tokens are used in compiled `.dds` filenames.

### Base Layer
| OpenPBR Parameter | Token | Ch | Space | Default | Description |
|---|---|---|---|---|---|
| `base_color` | `bc` | 3 (RGB) | sRGB | `#CCCCCC` | Diffuse albedo (dielectrics) / base reflectance (metals). Grayscale maps auto-pack as 1ch BC4/BC5. |
| `base_weight` | `bw` | 1 | Linear | `1.0` | Scales base diffuse/metallic contribution. |
| `base_diffuse_roughness` | `bdr` | 1 | Linear | `0.0` | Oren-Nayar diffuse micro-roughness (chalky, powdery, dusty surfaces). |
| `base_metalness` | `m` | 1 | Linear | `0.0` | `0.0` = dielectric, `1.0` = conductor/metal (OpenPBR F82 Fresnel). |

### Specular Layer
| OpenPBR Parameter | Token | Ch | Space | Default | Description |
|---|---|---|---|---|---|
| `specular_roughness` | `r` | 1 | Linear | `0.5` | GGX microfacet roughness (`0` = mirror, `1` = matte). Receives automatic Toksvig normal-variance mips. |
| `specular_weight` | `sw` | 1 | Linear | `1.0` | Dielectric specular reflectance multiplier. |
| `specular_color` | `sc` | 3 (RGB) | sRGB | `#FFFFFF` | Specular tint (dielectric edge tint / conductor F82 edge color). |
| `specular_ior` | `ior` | 1 | Linear | `1.5` | Index of refraction (`F0 = ((ior-1)/(ior+1))²`). |
| `specular_roughness_anisotropy` | `an` | 1 | Linear | `0.0` | Directional highlight stretching (brushed metal, hair, satin). |

### Geometry & Surface Detail
| OpenPBR Parameter | Token | Ch | Space | Default | Description |
|---|---|---|---|---|---|
| `geometry_normal` | `n` | 2 (RG) | Linear | `(0.5, 0.5, 1)` | Tangent-space normal map (`BC5`, vector-renormalized mips). |
| `geometry_opacity` | `op` | 1 | Linear | `1.0` | Alpha cutout / blend opacity mask. Owns Blend Mode (`Opaque`, `Alpha Test`, `Alpha Blend`), Alpha Threshold, Dithered Cutout, Sort Mode, Soft Intersection. |
| `geometry_thin_walled` | — | bool | — | `false` | Treats surface as an infinitely thin sheet (leaves, paper, cloth) — enables front/back translucent SSS and double-sided transmission without solid volume refraction. |
| `geometry_height` | `h` | 1 | Linear | `0.5` | Parallax / height-blend displacement map. |
| `geometry_tangent` | `gt` | 1 | Linear | `0.0` | Per-pixel tangent rotation angle for anisotropy. |
| `ambient_occlusion` | `ao` | 1 | Linear | `1.0` | Baked crevice/cavity ambient occlusion. |
| `curvature` | `cv` | 1 | Linear | `0.5` | Signed surface curvature (concave `< 0.5`, convex `> 0.5`) for wear/weathering. |
| `porosity` | `po` | 1 | Linear | `0.0` | Surface porosity (controls wet darkening & roughness drop in rain/wetness states). |
| `bent_normal` | `bn` | 2 (RG) | Linear | `(0.5, 0.5, 1)` | Average unoccluded ambient direction for directional IBL and specular occlusion. |
| `detail_normal` | `dn` | 2 (RG) | Linear | `(0.5, 0.5, 1)` | High-frequency tiled micro-detail normal map. |
| `detail_normal_mask` | `dnm` | 1 | Linear | `1.0` | Masks where `detail_normal` is applied. |
| `dynamic_normal` | `dyn` | 2 (RG) | Linear | `(0.5, 0.5, 1)` | Animated / dynamic secondary normal (water ripples, flowing slime, heat). |

### Coat (Clearcoat)
| OpenPBR Parameter | Token | Ch | Space | Default | Description |
|---|---|---|---|---|---|
| `coat_weight` | `cw` | 1 | Linear | `0.0` | Clearcoat layer strength (car paint, lacquer, wet varnish). |
| `coat_color` | `cc` | 3 (RGB) | sRGB | `#FFFFFF` | Transmittance tint through the coat layer (also tints underlying emission). |
| `coat_roughness` | `cr` | 1 | Linear | `0.0` | Clearcoat GGX roughness. |
| `coat_roughness_anisotropy` | `ca` | 1 | Linear | `0.0` | Clearcoat highlight anisotropy. |
| `coat_ior` | `ci` | 1 | Linear | `1.6` | Clearcoat IOR. |
| `coat_darkening` | `cd` | 1 | Linear | `1.0` | Internal reflection darkening under the coat. |
| `geometry_coat_normal` | `cn` | 2 (RG) | Linear | `(0.5, 0.5, 1)` | Independent tangent-space normal for the coat layer (e.g. smooth lacquer over bumpy carbon fiber). |

### Transmission (Glass & Refraction)
| OpenPBR Parameter | Token | Ch | Space | Default | Description |
|---|---|---|---|---|---|
| `transmission_weight` | `tw` | 1 | Linear | `0.0` | Dielectric transmission strength (glass, crystal, liquid). |
| `transmission_color` | `tc` | 3 (RGB) | sRGB | `#FFFFFF` | Beer-Lambert volume absorption color. |
| `transmission_depth` | `td` | 1 | Linear | `0.0` | Absorption distance scale. |
| `transmission_scatter` | `ts` | 3 (RGB) | sRGB | `#000000` | Volumetric scattering color inside transmissive media. |
| `transmission_scatter_anisotropy` | `ta` | 1 | Linear | `0.0` | Forward/back phase function (`-1..+1`). |

### Subsurface Scattering (SSS)
| OpenPBR Parameter | Token | Ch | Space | Default | Description |
|---|---|---|---|---|---|
| `subsurface_weight` | `ssw` | 1 | Linear | `0.0` | Subsurface scattering blend weight (skin, foliage, wax, jade). |
| `subsurface_color` | `ssc` | 3 (RGB) | sRGB | `#CC8866` | Scattered subsurface color. Supports **Use Base Color** with Saturation & Brightness sliders. |
| `subsurface_radius` | `ssr` | 1 | Linear | `1.0` | Mean free path / scatter radius. |
| `subsurface_scale` | `sss` | 1 | Linear | `1.0` | Global scatter distance multiplier. |
| `subsurface_thickness` | `sst` | 1 | Linear | `1.0` | Baked object thickness map for back-lit translucency. |
| `subsurface_scatter_anisotropy` | `ssa` | 1 | Linear | `0.0` | Forward/back scatter bias (`-1..+1`). |

### Emission
| OpenPBR Parameter | Token | Ch | Space | Default | Description |
|---|---|---|---|---|---|
| `emission_color` | `ec` | 3 (RGB) | sRGB | `#FFFFFF` | Emissive light color. |
| `emission_luminance` | `el` | 1 | Linear | `0.0` | Emissive intensity (nits / HDR multiplier). |
| `emission_mask` | `em` | 1 | Linear | `1.0` | Masks emissive areas (supports `emission_alpha_tint_mask`). |

### Fuzz, Thin Film & Surface Effects
| OpenPBR Parameter | Token | Ch | Space | Default | Description |
|---|---|---|---|---|---|
| `fuzz_weight` | `fw` | 1 | Linear | `0.0` | Cloth/velvet/peach-fuzz sheen weight. |
| `fuzz_color` | `fc` | 3 (RGB) | sRGB | `#FFFFFF` | Fuzz sheen tint. |
| `fuzz_roughness` | `fr` | 1 | Linear | `0.5` | Fuzz grazing falloff roughness. |
| `thin_film_weight` | `tfw` | 1 | Linear | `0.0` | Iridescent thin-film interference strength (oil slicks, soap bubbles, anodized metal). |
| `thin_film_thickness` | `tft` | 1 | Linear | `0.5` | Film thickness in **micrometres (µm)**. |
| `thin_film_ior` | `tfi` | 1 | Linear | `1.4` | Thin-film layer IOR. |
| `glints_weight` | `gw` | 1 | Linear | `0.0` | Micro-sparkle glints (snow, metallic car flake, sand). |

### FO4 Extensions (OpenPBR-Named)
| Parameter | Token | Ch | Space | Description |
|---|---|---|---|---|
| `retroreflection_weight` | `rrw` | 1 | Linear | Retroreflective coating strength (road signs, reflective tape). |
| `retroreflection_roughness` | `rrr` | 1 | Linear | Retroreflection cone tightness. |
| `fresnel_rim_mask` | `rim` | 1 | Linear | Mask for stylized Fresnel rim lighting (with optional `ColorRamp` gradient / `fresnel_rim_lut`). |
| `distortion` | `dist` | 2 (RG) | Linear | Screen-space refraction / heat-haze UV offset field. |
| `tint_mask_1` .. `tint_mask_4` | `tm1`..`tm4` | 1 each | Linear | Per-region color tint masks (with optional animated color cycling). |
| `surface_state_mask_1` .. `4` | `sm1`..`sm4` | 1 each | Linear | Masks for dynamic world surface states (wetness, mud, snow, moss, scorch). |
| `custom_<name>` | `c_<name>` | 1–4 | Auto | User-defined custom inputs (`1ch BC4`, `2ch BC5`, `3ch/4ch BC7` linear or sRGB). |

---

## 6. Compiling & Auto-Packing (`.pbrmsrc` → `.pbrm`)

Press **`Ctrl+Shift+B`** (or click **Compile…**) to open the Compile dialog, or **`Ctrl+B`** for **Quick Recompile** using your saved target.

### How the Auto-Packer Optimizes VRAM
1. **Resolution bucketing:** Inputs are grouped by `(width, height)` — a `512×512` mask is never upscaled to `4096×4096`.
2. **Uniform constant folding:** If a texture is flat/uniform across all pixels (e.g., an all-black metalness map), it is automatically folded into a scalar constant in `.pbrm` JSON — **0 DDS channels wasted**.
3. **Grayscale Base Color folding:** If an sRGB Base Color map has no chroma variation within the tolerance threshold, it packs as a **1-channel** map (`BC4` or shared `BC5`/`BC7` channel with `"swizzle": "rrr", "srgb": true`), cutting VRAM by up to 75%.
4. **Opaque `BaseColor.A` absorption:** On Opaque materials, `BC7_UNORM_SRGB` decodes RGB as sRGB while keeping Alpha strictly linear — so a matching-resolution linear scalar (prioritizing `specular_roughness`) packs right into `BaseColor.A` (`_bc_r.dds`).
5. **Tight linear bin-packing:** Remaining linear channels pack into `BC7` (4ch/3ch, linear equal-channel weights), `BC5` (2ch), or `BC4` (1ch).
6. **Correct mipmaps:**
   - sRGB color maps linearize RGB before downsampling and re-encode to sRGB per mip (preventing mip darkening/hue-shift).
   - Normal maps decode to 3D unit vectors, average in vector space, and renormalize.
   - **Toksvig roughness mips** automatically fold normal-map variance into whichever packed channel carries `specular_roughness` (including opaque `BaseColor.A`).
   - Downscaling (`maxResolution`) uses channel-independent bilinear filtering so `A = 0` pixels never black out RGB.
7. **Incremental compile & stale cleanup:** Unchanged outputs are skipped via SHA-256 content hashes (including normal-map mtime when Toksvig is active). Stale `.dds` files from removed inputs are automatically cleaned up (never touching linked shared `.dds` files).

---

## 7. Link Mode (Sharing Packed `.dds` Textures Across Materials)

When multiple materials share most of their textures — for example, `tree_green` and `tree_autumn` share the same Normal, Roughness, Subsurface Color, and Subsurface Weight, and only differ in Base Color — **Link Mode** lets `tree_autumn` point directly at `tree_green`'s compiled `.dds` files without duplicating them in VRAM or on disk.

### How to Link an Input
- **Fastest way (Drag & Drop):** Drag a compiled `.pbrm` (or a compiled `.pbrmsrc`, or a packed `.dds`) from the left Materials Browser or Windows Explorer directly onto any input card. The card highlights **orange** while hovering and links immediately upon drop.
- **Dialog way:** Click the **`🔗`** button on any input card (or right-click the card → `Link to .pbrm / .dds…`):
  1. Pick **From `.pbrm`** to auto-fill the `.dds` path and exact channel, **or** pick **Packed `.dds`** directly (filename tokens like `_bc_r`, `_r_ao`, `_n` auto-select the right channel buttons).
  2. Toggle the **`[ R ] [ G ] [ B ] [ A ]`** buttons if needed and click **Apply Link**.

### Visual State When Linked
- **Orange card outline** and **solid orange `🔗` button** (visible whether collapsed or expanded).
- **`⚙` (Texture Settings)**, **`Browse…`**, and **`Constant value`** are greyed out (pass-through — the shared `.dds` is never re-encoded or deleted by stale cleanup).
- All **per-material shader parameters** below (`Blend mode`, `Alpha threshold`, `Normal strength`, `Subsurface scale`, etc.) remain fully editable.
- Clicking the card's thumbnail previews the **exact isolated linked channel** in the viewport.

---

## 8. Decompiling (`.pbrm` → `.pbrmsrc` + Loose PNGs)

To edit an existing compiled `.pbrm` (including unpacking all swizzled BC4/BC5/BC7 `.dds` channels back to separate loose `.png` files):
1. Open the `.pbrm` file in PBRM Editor.
2. Click **Decompile…** in the top bar (or right-click the tab → `Decompile to .pbrmsrc…`).
3. Choose an output working folder. PBRM Editor extracts every bound channel (all 60+ OpenPBR + FO4 + custom inputs, preserving 4-channel alpha) into clean `<name>_<param>.png` files and writes a ready-to-edit `<name>.pbrmsrc` wired to those PNGs.

---

## 9. Drag-and-Drop & Right-Click Reference

### Drag-and-Drop
| Drag Source | Drop Target | Result |
|---|---|---|
| `.pbrm` or `.pbrmsrc` | Window / Tab Bar | Opens material in a new tab |
| `.pbrm` or compiled `.pbrmsrc` | Any Input Card (orange highlight) | Links that input to the matching `.dds` + channel |
| Packed `.dds` (or `Alt`+any `.dds`) | Any Input Card (orange highlight) | Auto-detects packed channel and links it |
| `.png` / `.tga` / `.tif` / `.exr` / `.psd` / `.jpg` / `.webp` / `.bmp` | Any Input Card (blue highlight) | Assigns as source texture (and unlinks if previously linked) |
| `.pbrm` or `.dds` | Open Link Dialog | Auto-fills `.pbrm`/`.dds` path and channel buttons |
| `.fbx` or `.nif` | 3D Preview Viewport | Loads as custom 3D preview mesh |
| `.exr` or `.hdr` | 3D Preview Viewport | Adds and activates as HDRI lighting environment |
| Any Folder | Left Materials Browser | Switches browser root to that folder |

### Right-Click Context Menus
- **Input Card:** `Open in Default App`, `Show in Explorer`, `Preview in Viewport`, `Link to .pbrm / .dds…` / `Edit Link…`, `Texture Settings…`, `Fill Out Matching Maps…`, `Reset to Default`, `Copy Path`, `Clear` / `Unlink`.
- **UV Layer Header:** `Copy Layer`, `Paste Layer`, `Reset Layer`.
- **Compiled Maps Card:** `Open in Default App`, `Show in Explorer`, `Preview in Viewport`, `Copy Path`.
- **Document Tab:** `Compile / Auto-Pack…`, `Quick Recompile` (or `Decompile to .pbrmsrc…`), `Copy as New…`, `Show in Explorer`, `Close`, and multi-tab batch Save/Close.
- **Materials Browser (item or empty space):** `Open`, `Rename… (F2)`, `Duplicate…`, `Delete… (Del)`, `New .pbrmsrc Here…`, `New Folder…`, `Refresh`, `Show in Explorer`, `Copy Path`.

---

## 10. 3D Preview Viewport (Real-Time Vulkan & Path-Traced RTX)

- **Real-Time Mode:** Hardware-accelerated Vulkan 1.2 OpenPBR 1.1 renderer with IBL prefiltered cubemaps, Kulla-Conty multi-scatter energy compensation, shadow mapping, separable compute bloom, SSAO, transmission refraction, thin-walled back-lit SSS, coat, fuzz, thin-film iridescence, glints, retroreflection, Fresnel rim, distortion, tint masks, and live surface-state simulation.
- **Path-Traced Mode:** Hardware Vulkan Ray Query (`VK_KHR_ray_query`) progressive path tracer with configurable bounce depth, firefly clamp, sample cap, and denoiser.
- **2D / Channel Inspection:** Click any input card's thumbnail (or choose a render mode in the Display tab) to isolate any individual channel or inspect in flat 2D/tiling view.
- **Camera Controls:** Left-drag = orbit, Middle-drag / Right-drag = pan, Scroll = zoom, `Frame Object` / `Reset Camera` in Scene tab.

---

## 11. Headless CLI (`pbrm.exe`) & Batch Compile

### Batch-Compiling a Folder of `.pbrmsrc` Files
```powershell
& ".\PBRM Editor.exe" --batch-compile "E:\MyModSource"
```
Compiles all `.pbrmsrc` files recursively in parallel using each file's saved `compileTarget`, skipping unchanged DDS files and removing stale outputs.

### `pbrm.exe` Headless Companion Verbs
Run `pbrm.exe --help` for full usage. Common commands:
```powershell
pbrm.exe validate "MyMod\Materials"                 # Validate all .pbrm / .pbrmsrc (auto-infers Textures/)
pbrm.exe validate --json "MyMod\Materials\foo.pbrm" # Machine-readable JSON report
pbrm.exe inspect "MyMod\Textures\foo_bc_r.dds"      # Print DDS format, dimensions, mip count, channels
pbrm.exe export-json "foo.pbrm" --out "foo.json"    # Dump .pbrm payload to plain JSON
pbrm.exe export-graph --profile fo4 --out "g.pbrgraph"
pbrm.exe migrate <files...>
pbrm.exe repair-paths <files...>
```

---

## 12. Keyboard Shortcuts

| Shortcut | Action |
|---|---|
| `Ctrl+N` | New `.pbrmsrc` tab |
| `Ctrl+O` | Open `.pbrm` / `.pbrmsrc` |
| `Ctrl+S` / `Ctrl+Shift+S` | Save / Save As `.pbrmsrc` |
| `Ctrl+W` | Close active tab |
| `Ctrl+Shift+B` | Open **Compile / Auto-Pack** dialog |
| `Ctrl+B` | **Quick Recompile** (re-packs using saved target) |
| `Ctrl+Z` / `Ctrl+Y` | Undo / Redo |
| `Ctrl+Backspace` | Reset focused parameter to default |
| `F2` / `Del` / `F5` | Rename / Delete / Refresh in Materials Browser |
| `Alt + Drop .dds` | Force-link any `.dds` onto an input card |
