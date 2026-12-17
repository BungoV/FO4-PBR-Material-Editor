# PBRM v7 — Clean-Slate OpenPBR + Source 2 Auto-Pack Specification

This document defines the **`.pbrmsrc` → `.pbrm` (v7)** material authoring and compiled runtime specification shared across **PBRM Editor**, **Fusion Shaders (FO4CS)**, and **Godot**.

---

## 1. Two-File Workflow

Mirroring Source 2's `.vmat` → `.vmat_c` pipeline (while keeping compiled `.pbrm` files directly openable and editable on their own):

1. **`.pbrmsrc` (Authoring / Source file — kept in your working folder, never shipped):**
   - Plain JSON (`"schema": "FO4.PBRM.Source"`, `"schemaVersion": 1`).
   - Authors every OpenPBR parameter independently as either a **constant** (scalar, color, or boolean) or a **source texture** (any loose lossless `.png`, `.tga`, `.tif`, `.exr`, or `.dds`, with an optional source channel selector when reading from an existing packed map).
   - Stores compile targets: `outputPbrmPath`, `outputTextureDir`, `baseName`, and packing options (`packIntoOpaqueBaseColorAlpha`, `allowCrossSlotPacking`, `toksvigRoughnessMips`).
2. **`.pbrm` (Compiled / Runtime file — shipped in `Materials\`):**
   - Wrapped in the standard 12-byte `PBRM` binary envelope (`schemaVersion: 7`).
   - Contains **only** portable relative `textures\...` `.dds` paths — never local/unpacked paths, never `*_override` flags, and never legacy fixed-pack slots (`RMAOS`, `SurfaceEffects`, `SubsurfaceParams`).

---

## 2. Compiled `.pbrm` v7 JSON Contract

```json
{
  "schema": "FO4.PBRM.Material",
  "schemaVersion": 7,
  "shader": "Standard",
  "requirements": {
    "standard.openPbrInputs": 1
  },
  "textures": [
    "clothes\\vaultsuit\\VaultSuit_bc_r.dds",
    "clothes\\vaultsuit\\VaultSuit_n.dds",
    "clothes\\vaultsuit\\VaultSuit_m_ao.dds"
  ],
  "inputs": {
    "base_color":         { "tex": 0, "swizzle": "rgb" },
    "specular_roughness": { "tex": 0, "swizzle": "a" },
    "geometry_normal":    { "tex": 1, "swizzle": "rg" },
    "base_metalness":     { "tex": 2, "swizzle": "r" },
    "ambient_occlusion":  { "tex": 2, "swizzle": "g" },
    "specular_weight":    1.0,
    "coat_weight":        0.0
  },
  "settings": { }
}
```

### Key Rules
- **`textures`**: deduplicated array of portable relative `.dds` paths. Engines load and bind each entry once (zero duplicate SRVs in VRAM).
- **`inputs`**: map of **1:1 OpenPBR 1.1.1 parameter names** (plus FO4CS extensions following OpenPBR naming). Each entry is either:
  - A **constant** (`number`, `"#RRGGBB"` hex color, or `boolean`), **or**
  - A **texture binding** `{ "tex": <int index into textures[]>, "swizzle": "<1..4 chars from r,g,b,a>" }`.
    - Optional `"scale"` / `"bias"` or `"color"` tint multipliers may accompany a binding when needed (e.g., `base_color_tint`, `geometry_normal_strength`).
- **Omitted inputs** take their OpenPBR 1.1.1 default values.
- **Secondary / Tertiary UV layers** (when enabled) use the exact same `"textures"` + `"inputs"` structure under `"secondaryUv"` / `"tertiaryUv"` (or share indices into root `"textures"`).

---

## 3. Maximum-Utilization Texture Bin-Packing Rules

When compiling `.pbrmsrc` → `.pbrm` (or optimizing an existing `.pbrm`), the compiler packs all active texture-backed inputs into the **minimum number of GPU-optimal `.dds` files**:

1. **Resolution bucketing:** inputs are grouped by `(width, height)` so a small mask (e.g. `512×512`) is never upscaled into a `4096×4096` map.
2. **Base Color (`sRGB` RGB):**
   - If the material is **Opaque** (no `geometry_opacity` map) and Base Color uses BC7, its linear **`A`** channel (`BC7_UNORM_SRGB` decodes RGB as sRGB and keeps Alpha strictly linear on D3D11 and Vulkan) absorbs a lone 1-channel linear input at matching resolution (prioritizing `specular_roughness`, then `ambient_occlusion` / masks).
   - If `Alpha Test` or `Alpha Blend`, `BaseColor.A` carries `geometry_opacity`.
3. **Normal maps (`RG` tangent normal):**
   - Always kept in `RG` with tangent-space renormalization mips (`BC5` when standalone; optionally packs 1–2 linear channels like `geometry_height` / `curvature` into `B`/`A` as `BC7` when it eliminates a texture).
4. **Remaining linear channels (bin-packed tightly per resolution bucket):**
   - **4 channels** → `BC7 RGBA` (8 bpp)
   - **3 channels** → `BC7 RGB` (8 bpp; absorbs any spare 1-channel input into `A` first)
   - **2 channels** → `BC5 RG` (8 bpp, independent dual-BC4 precision)
   - **1 channel** → `BC4 R` (4 bpp — 50% VRAM & bandwidth savings)
5. **Toksvig normal-variance roughness mips:** automatically folded into whichever packed channel carries `specular_roughness` whenever `geometry_normal` is present.

---

## 4. Canonical Output Filename Abbreviations (Collision-Free)

Compiled `.dds` filenames join `<baseName>` + `_` + each packed channel's short token in `(R, G, B, A)` order:
- `VaultSuit_bc.dds` — Base Color only
- `VaultSuit_bc_r.dds` — Base Color RGB + Roughness in A
- `VaultSuit_bc_op.dds` — Base Color RGB + Opacity in A
- `VaultSuit_n.dds` — BC5 Normal
- `VaultSuit_n_h.dds` — BC7 Normal + Height
- `VaultSuit_m_ao.dds` — BC5 Metalness + Ambient Occlusion
- `VaultSuit_r_m_ao_sw.dds` — BC7 Roughness + Metalness + AO + Specular Weight
- `VaultSuit_gw_tfw.dds` — BC5 Glints Weight + Thin Film Weight

| Lobe | OpenPBR / FO4CS Parameter | Token |
|---|---|---|
| **Base** | `base_color` | `bc` |
| | `base_weight` | `bw` |
| | `base_metalness` | `m` |
| | `base_diffuse_roughness` | `dr` |
| **Specular** | `specular_roughness` | `r` |
| | `specular_weight` | `sw` |
| | `specular_color` | `sc` |
| | `specular_ior` | `ior` |
| | `specular_roughness_anisotropy` | `an` |
| | `specular_roughness_anisotropy_rotation` | `ar` |
| **Geometry** | `geometry_normal` | `n` |
| | `geometry_tangent` | `tan` |
| | `geometry_opacity` | `op` |
| | `geometry_height` | `h` |
| | `geometry_coat_normal` | `cn` |
| | `geometry_coat_tangent` | `ct` |
| **Surface Data** | `ambient_occlusion` | `ao` |
| | `curvature` | `cv` |
| | `porosity` | `po` |
| | `bent_normal` | `bn` |
| | `detail_normal` | `dn` |
| | `dynamic_normal` | `dyn` |
| | `distortion` | `dist` |
| | `fresnel_rim_mask` | `rim` |
| | `fresnel_rim_lut` | `riml` |
| **Custom** | `custom_<name>` | `c_<name>` |
| **Coat** | `coat_weight` | `cw` |
| | `coat_color` | `cc` |
| | `coat_roughness` | `cr` |
| | `coat_roughness_anisotropy` | `ca` |
| | `coat_ior` | `cior` |
| | `coat_darkening` | `cd` |
| **Subsurface** | `subsurface_weight` | `ssw` |
| | `subsurface_color` | `ssc` |
| | `subsurface_radius` | `ssr` |
| | `subsurface_thickness` | `sst` |
| | `subsurface_scatter_anisotropy` | `ssa` |
| **Transmission** | `transmission_weight` | `tw` |
| | `transmission_color` | `tc` |
| | `transmission_depth` | `td` |
| | `transmission_scatter` | `ts` |
| | `transmission_scatter_anisotropy` | `tsa` |
| | `transmission_dispersion_scale` | `tds` |
| **Fuzz** | `fuzz_weight` | `fw` |
| | `fuzz_color` | `fc` |
| | `fuzz_roughness` | `fr` |
| **Thin Film** | `thin_film_weight` | `tfw` |
| | `thin_film_thickness` | `tft` |
| | `thin_film_ior` | `tfi` |
| **Emission** | `emission_color` | `ec` |
| | `emission_luminance` | `el` |
| | `emission_mask` | `em` |
| **FO4CS Ext** | `glints_weight` | `gw` |
| | `retroreflection_weight` | `rrw` |
| | `retroreflection_roughness` | `rrr` |
| | `tint_mask` | `tm` |
| | `tint_mask_1`..`4` | `tm1`, `tm2`, `tm3`, `tm4` |
| | `state_mask` | `sm` |
| | `surface_state_mask_1`..`4` | `ssm1`, `ssm2`, `ssm3`, `ssm4` |
| | `layer_coverage` | `lc` |

> **Grayscale `base_color` auto-packing:** When an sRGB color input (`base_color`, `emission_color`, `subsurface_color`) is monochrome (`|R-G| ≤ 1 && |R-B| ≤ 1`), the compiler automatically packs it as a **1-channel** input (`BC4` or a shared `BC5`/`BC7` channel) and emits `"swizzle": "rrr"` (or `"ggg"`/`"bbb"`/`"aaa"`) with `"srgb": true` so readers apply `srgbToLinear(sample.r).xxx` without dark-tone banding.

---

## 5. Engine Reader Contract (Fusion Shaders & Godot)

### Fusion Shaders (FO4CS / D3D11)
1. Load `textures[0..N-1]` once through the existing texture cache (deduplicated SRVs).
2. For each OpenPBR input, pack `(texIndex, swizzle, srgbFlag)` into a compact binding descriptor (e.g. `uint16`: 4-bit texture slot index + 11-bit swizzle + 1-bit `srgb` flag, or `0xFFFF` = constant).
3. In HLSL, sample each unique bound texture at most **once** per pixel into a local `float4 texSamples[MAX_TEX]`, then read every input directly from `texSamples[texIdx]` using its swizzle and apply `srgbToLinear()` **only** to color bindings whose `srgb` flag is set — **zero duplicate texture fetches** even when `base_color` and `specular_roughness` share `textures[0]`, without altering linear scalar channels!

### Godot
1. Load `textures[0..N-1]` once via `ResourceLoader.load(...)`.
2. Either bind `textures[]` + swizzle uniforms into the OpenPBR `.gdshader`, or map directly to `StandardMaterial3D`'s built-in `roughness_texture_channel` / `metallic_texture_channel` / `ao_texture_channel` properties at import time.

### PBRM Editor (Vulkan 1.2)
- Supports both `.pbrmsrc` (live preview directly from lossless unpacked sources) and compiled `.pbrm` v7 (hardware `VkComponentMapping` swizzle on `VkImageView`, zero shader overhead), plus import of legacy v6 `.pbrm` files that carry `"standard.openPbrNames": 1`.
