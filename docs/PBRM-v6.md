# PBRM version 6

Version 6 replaces the authored dielectric F0 with OpenPBR `specular_weight`
and `specular_ior` (contract, arithmetic, landmarks and migration in
[PBRM-v6-Specular.md](PBRM-v6-Specular.md)) and turns the normal-alpha
curvature flag into a selector. Everything else is version 5 unchanged.

PBRM v5 is a compact binary envelope around a UTF-8 JSON authoring document.
`src/materialdocument.h` and `src/materialdocument.cpp` are authoritative for
the editor. All integer fields are unsigned little-endian values.

v5's semantic change: surface state behavior moved out of the material into
runtime-owned definitions (`FO4.PBRM.SurfaceStateDefinitions`); the material
carries physical maps only — porosity in RMAOS alpha, signed curvature in
Normal alpha — plus the small `SurfaceResponse` bindings. See
`docs/SurfaceStates-Architecture.md` for the design. The editor reads v4 with
an in-memory migration and always writes v5.

| Offset | Type | Meaning |
| ---: | --- | --- |
| 0 | `char[4]` | ASCII `PBRM` |
| 4 | `uint32` | Envelope version (`5`; `4` accepted on read) |
| 8 | `uint32` | JSON payload size in bytes |
| 12 | `byte[]` | Compact UTF-8 JSON payload |

The payload limit is 64 MiB. The declared size must consume the rest of the
file exactly; truncation and trailing bytes are errors. Files are written with
`QSaveFile`, so replacing an existing material is atomic.

## JSON root

The editor writes the core root fields and empty authoring collections.
`requirements` is optional and is shown here to illustrate its placement:

```json
{
  "schema": "FO4.PBRM.Material",
  "schemaVersion": 6,
  "shader": "Standard",
  "secondaryUvEnabled": false,
  "primaryUv": {},
  "secondaryUv": {},
  "tertiaryUvEnabled": false,
  "tertiaryUv": {},
  "resources": {},
  "settings": {},
  "requirements": {}
}
```

`schema`, `schemaVersion`, and `shader` are required. The schema string is
case-sensitive. The editor can edit names returned by `shaderModeNames()`;
matching is case-insensitive on read and canonicalized on write. Earlier v4
names ending in ` Surface` remain accepted as read-only aliases and are
rewritten to their concise names on save. A runtime must treat any other
non-empty shader name as a valid but unsupported future family, never as
`Standard`. The current editor refuses to edit such a document rather than
silently converting it. If present,
`secondaryUvEnabled` and `tertiaryUvEnabled` must be Booleans and each
collection must be an object. A missing collection is treated as an empty
object.

`tertiaryUvEnabled` and `tertiaryUv` are additive members: the editor writes
them only when the tertiary layer is enabled or authored, so documents that
never use the layer keep a byte-identical payload. The tertiary layer offers
the same overlay socket family as the secondary layer with a `tertiary` key
prefix, and its coordinate source may select either mesh channel
(`Mesh UV1` by default or `Mesh UV0`); its `UV2`, `UV2/Animation`, and
`UV2/Composition` setting groups are independent and it composites above the
secondary layer.

Effect-family materials may author the additive `Particles/Layer0..2` and
`Particles/Global` setting groups: per-layer flipbook atlases (columns, rows,
driver, loop mode, frame blending), polar coordinates, layer roles (`Color`
composites with the layer blend mode — including the extended `Screen`,
`Subtract`, `Min (Darken)`, `Max (Lighten)`, and `Overlay` modes — while
`Modifier` layers distort/advect and erode the primary layer), palette
remapping, per-particle variation, and view fades. Particle age and seed are
runtime inputs and are never serialized.

Texture-slot `values` may carry additive `swapR`/`swapG`/`swapB`/`swapA`
objects (`{path, channel, invert}`) redirecting single channels of a packed
input to another texture. These are authoring-time metadata: the editor
composites them for preview and thumbnails, and validation warns until they
are baked to a real packed texture, because a runtime always samples the one
authored path.

Surface state behavior is runtime-owned as of v5: the response profiles
(blend modes, roughness/F0 responses, gain/dry rates, map-guidance weights,
ripples) live in a `FO4.PBRM.SurfaceStateDefinitions` version-1 JSON asset
shipped with the runtime, and state amounts are runtime data bound by state
name. Neither is ever serialized into a material. The material contributes
physical inputs that the definitions read:

- **Porosity** — RMAOS alpha when the slot's `alphaCarries` is `Porosity`,
  else the `overridePorosity`/`porosity` constant when checked, else derived
  as `saturate(roughness × (1 − metallic))`. Landscape keeps per-layer
  porosity in the `normalHeightArray` alpha.
- **Signed curvature** — Normal alpha when the slot's `alphaCarries` is
  `Curvature` (`Cone Map` reserves the alpha for a relaxed-cone parallax map
  and yields the derived curvature; `None` is the default)
  (`0.5` neutral, below = convex edges that shed, above = concave cavities
  that collect). There is no curvature constant; without the map the concave
  half derives from AO (`0.5 + (1 − ao) × 0.5`), which feeds states only —
  lighting-side consumers (cavity specular occlusion via the slot's
  `cavitySpecOcclusion` weight, subsurface scatter broadening, the convex
  thickness fallback) require the authored map.
- **`SurfaceResponse` settings group** — `adhesion` (0..1 constant; 0 sheds
  every state), `shelterChannel` (`None`/`Red`/`Green`/`Blue`/`Alpha`
  vertex-color channel painted 1 where geometry shelters the surface; which
  states respect it is part of the definitions), and `maskR`/`maskG`/
  `maskB`/`maskA` (runtime state names placed by the `primaryStateMasks`
  RGBA socket instead of map-guided accumulation).
- **AO, height, roughness, metallic, emissive** — read directly by the
  definitions' map-guidance weights at zero extra cost.

v4 documents migrate on load: the retired `SurfaceStateResponse` socket's
porosity constant folds onto RMAOS, its adhesion constant into
`SurfaceResponse`, per-state `maskChannel`/`shelterChannel` selections lift
into the `SurfaceResponse` bindings, and the retired `Primary Normal Alpha`
layer-pattern source becomes `Constant`. Legacy `SurfaceStates/*` groups and
response sockets that still carry an assigned map are preserved inert;
validation flags them and Batch Operations can extract them to a definitions
JSON and strip them.

Additional additive channel semantics:
`BentNormal` B carries the baked occlusion-cone openness (1 = open);
`SixWayB` A is an emissive fire mask driven by the slot's `fireIntensity`;
`SixWayA` supports `overrideOpacity`/`opacity` (default: sample texture A);
the landscape `normalHeightArray` A is per-layer surface-state porosity
(`overridePorosity`/`porosity` constants); `MotionVectors` (RG, effect
families) shares the primary flipbook grid and advects frame cross-fades;
`DetailNormal` is a tiling micro-detail normal (`strength`, `uvScale`) whose
optional B carries micro roughness variation (`overrideRoughVariation` /
`roughVariation`, centered at 0.5 — BC5 textures simply skip it) and whose
optional A masks where detail applies; the `InteriorMap` cubemap's alpha is
a lit-window mask whose areas self-illuminate at the slot's
`windowEmissive` intensity;
`SurfaceEffects` R is the fuzz (sheen) weight, B is the **thin-film thickness
in MICROMETRES (µm)** and A is the thin-film weight. The unit on B is
normative and matches OpenPBR Surface v1.1.1's `thin_film_thickness`, whose
range is `[0, ∞)` µm with a default of `0.5`; it is stated here because an
unstated unit makes every import mapping a guess.

`UV0/Oscillation`, `UV1/Oscillation`, and `UV2/Oscillation` are additive
per-layer oscillator groups for non-linear ("breathing") animation: a
`waveform` (`Sine`, `Triangle`, `Pulse` with `duty`, or `Breathing` — an
eased sine), `frequency` in Hz, and `phase`, plus independent amplitudes
that the one oscillator drives — `scaleAmplitude` (UV swell),
`offsetAmplitudeU`/`V` (sway), `rotationAmplitude` (wobble),
`emissiveAmplitude` (glow pulse), `coverageAmplitude` (layer coverage, or
opacity on the primary layer), and `normalAmplitude` (surface-detail
swell). All values are constants — the runtime reproduces the motion from
its own clock; no keyframe data is serialized.

`.pbrmset` files are editor-side sidecars stored next to a preview mesh, not
part of the PBRM format: `{"schema": "FO4.PBRM.MaterialSet", "version": 1,
"assignments": {"<submesh name>": "<.pbrm path>"}}` with paths relative to the
mesh directory when possible. Runtimes that want per-shape material binding
read material paths from the NIF itself; the sidecar only drives the editor's
multi-material preview.

Feature parameters live on the feature's texture input. A slot's `values`
hold its channel overrides and the parameters of the lobe or effect that
input drives: `primarySpecularColor` (`overrideColor`, `color`, `ior`, `iorMax`, `overrideIor`),
`primarySubsurface` (`mode`, `profile`, `customScatterColor`,
`customRadiusR/G/B`, `weight`, `transmission`, `transmissionTint`,
`thickness`), `primarySurfaceEffects` (`fuzzStrength`, `fuzzRoughness`, `fuzzColor`,
`glintIntensity`, `glintScale`, `filmIor`, `iridescenceStrength`),
`primaryRetroreflection` (`retroStrength`, `retroWidth`; R masks the lobe,
`overrideRetro` / `retroFallback` like every channel), `primaryHairDirection` (`direction`, the
`primary*` and `secondary*` lobe constants), `primaryHairScatter`
(`scatterStrength`, `backlightStrength`), `primaryTransmissionAbsorption`
(glass `ior`, `absorptionDistance`, `refractionRoughness`, `thinWalled`),
`primaryCornea` (`ior`, `wetness`) and `primaryIrisMasks` (`irisDepth`,
`limbalStrength`, `pupilScale`). Subsurface and surface effects are on while
their input is enabled, with or without a map (there is no `Disabled`
subsurface mode); hair, glass and eye read their input's constants
regardless, as does the specular IOR. The `settings` object keeps only
groups that have no texture input (`Shading/Core`, `Shading/Water`,
`Shading/BottleLiquid`, `Shading/Unlit`, transparency, geometry, vegetation,
environment and advanced groups). The retired groups `Specular`,
`Shading/Subsurface`, `Shading/SurfaceEffects`, `Shading/Hair`,
`Shading/Glass` and `Shading/Eye` migrate into the primary slot on load
(subsurface `thicknessScale` multiplies into the slot `thickness`, mode
`Disabled` disables the input, hair `scatter`/`backlight` become
`scatterStrength`/`backlightStrength`, `corneaIor` becomes `ior`).

`Shading/BottleLiquid` is an additive setting group for the glass families
describing a contained liquid volume (fill level, liquid and meniscus colors,
absorption, surface brightness, and wobble spring constants). The liquid is
rendered by clipping the container mesh against a fill plane whose tilt is a
runtime spring response to object motion; the wobble state itself is runtime
data and is never serialized.

`primaryUv`, `secondaryUv`, and `tertiaryUv` map stable socket keys to
texture-slot objects:

```json
{
  "enabled": true,
  "expanded": true,
  "path": "textures\\pbr\\example_rmaos.dds",
  "values": {
    "overrideRoughness": false,
    "roughness": 0.5
  }
}
```

`expanded` is editor state and has no runtime effect. `values` contains the
socket-specific options. `settings` is grouped by authoring page and feature.
`resources` contains shader-owned non-UV sets such as the `Landscape` arrays.
Preview cubemaps are editor preferences and are never serialized into PBRM.

Unknown root keys, collection members, texture slots, and nested values are
additive extension data. Consumers ignore data they do not understand. The
editor preserves unknown root members and unknown members inside the four
collection objects across load/save for every shader family it can edit.

## OpenPBR Surface v1.1.1 mapping

PBRM is being aligned to the [OpenPBR Surface v1.1.1
specification](https://academysoftwarefoundation.github.io/OpenPBR/). This
table is the *reference* half of that alignment: it says, for every OpenPBR
parameter, what PBRM calls it, what unit it is in, and whether the two agree.
It is a mapping table, **not** a rename plan — the identifier alignment pass is
scheduled separately, and until it lands the PBRM names in the middle column
are the authoritative ones.

Three verdicts are used and they mean different things. **Present** = same
quantity, same units, name aside. **Different** = the same *idea* under a
different parametrization or in different units, so an importer must convert.
**Absent** = PBRM has no equivalent. A fourth annotation, **editor-only**,
marks parameters the editor authors and previews but that the FO4 runtime does
not yet consume.

| OpenPBR parameter | Unit / range | PBRM equivalent | Verdict |
| --- | --- | --- | --- |
| `base_weight` | float `[0,1]`, default 1 | `primaryBaseColor` `colorScale` | Present, different name |
| `base_color` | color3 `[0,1]³`, default 0.8 grey | `primaryBaseColor` RGB (sRGB) | Present; OpenPBR additionally constrains it by `E_diffuse = (1 − E_spec)·C` |
| `base_metalness` | float `[0,1]`, default 0 | `RMAOS` G | Present |
| `base_diffuse_roughness` | float `[0,1]`, default 0 | `primaryBaseColor` `diffuseRoughness` | Present (2026-09-17); the preview shades it as EON, the energy-preserving Oren-Nayar |
| `specular_weight` | float `[0,∞)`, norm `[0,1]`, default 1 | `RMAOS` A while `alphaCarries="Specular Weight"`, else the `specularWeight` constant; `[0,1]`, default 1 | Present |
| `specular_color` | color3 `[0,1]³`, default white | `primarySpecularColor` RGB (sRGB) | Present: the tint over the IOR F0 of dielectrics, and the F82 edge tint of metals (preview 2026-09-17; the runtime reads it for dielectrics only until FO4CS carries the F82 term) |
| `specular_roughness` | float `[0,1]`, default 0.3 | `RMAOS` R | Present, same convention (α = r²) |
| `specular_roughness_anisotropy` | float `[0,1]`, default 0 | `Anisotropy` slot | Editor-only, and a bent-reflection approximation rather than OpenPBR's αt/αb split |
| `specular_ior` | float `(0,∞)`, norm `[1,3]`, default 1.5 | `primarySpecularColor` constant `ior` (default 1.5, no ceiling), or its A over `[0, iorMax]` (ceiling default 4.25) while `overrideIor=false` | Present; `F0 = ((η−1)/(η+1))²`, IOR 0 makes the tint the F0 outright |
| `transmission_weight` | float `[0,1]`, default 0 | `CompositionMode::PhysicalTransmission` | Different: a composition mode, not a mix weight |
| `transmission_color` | color3 `[0,1]³`, default white | `TransmissionAbsorption` RGB | Editor-only |
| `transmission_depth` | length, default 0 | `TransmissionAbsorption` `absorptionDistance` (A = path length) | Present: the same Beer law, `T(d) = colour^(d/λ) = exp(−μt d)` with `μt = −ln(colour)/λ`; ours also carries a per-texel path length in A |
| `transmission_scatter`, `transmission_scatter_anisotropy` | — | — | Absent |
| `transmission_dispersion_scale`, `transmission_dispersion_abbe_number` | — | — | Absent by design (a deferred G-buffer has no wavelength dimension) |
| `subsurface_weight` | float `[0,1]`, default 0 | `primarySubsurface` `weight`, `[0,1]`, default 1 while the input is enabled (a disabled input is weight 0) | Present (OPENPBR1, 2026-12-03: the range was `[0,4]`; the runtime clamps a larger migrated value to 1). The diffusion coverage the runtime blurs is `weight × thickness × thickness scale`, clamped to 1 |
| `subsurface_color` | color3 `[0,1]³`, default 0.8 grey | `primarySubsurface` RGB × the profile tint (layout v1); the sRGB RGB alone (layout v2) | Different meaning: OpenPBR constrains it as a single-scatter albedo, ours tints a screen-space blur |
| `subsurface_radius` × `subsurface_radius_scale` | length per channel, default 1 × (1, 0.5, 0.25) | `profile` (Skin/Wax/Flesh/Plant) or `customRadiusR/G/B` | Different: the runtime blur radius is one global screen-space width per material class (`[SubsurfaceScattering]`), not a per-material world-space mean free path; `customRadiusR/G/B` play `subsurface_radius_scale` in the preview only. Approximation, not a gap the format can close in a deferred G-buffer with no radius channel |
| `subsurface_scatter_anisotropy` | float `[−1,1]` | layout v2: `primarySubsurfaceParams` B / `anisotropy` (g encoded 0..1) | Partial (2026-12-04): the thin-transmission lobe scales by `1 + g`; the diffusion blur has no phase function and ignores it. Layout v1 has no anisotropy |
| — (thin-walled `subsurface_*`) | — | root `thinWalled: true` + `primarySubsurface` `weight` `[0,1]`, `scatterTint` (or `useBaseColor`), `primarySubsurfaceParams` `anisotropy` `g = 2a − 1` | Present (OpenPBR Surface v1.1.2 eq. 84–85): front `f_R = ½ S (1 − g) f+`, back `f_T = ½ S (1 + g) f−`, `E_R + E_T = S ≤ 1`, `base = mix(glossy-diffuse, subsurface, w)` under the same dielectric specular; radius and thickness are ignored. Legacy migration (on load, thin-walled files only): `mode` `"Thin Transmission"` (or absent `mode` on the retired `Vegetation` shader with `primarySubsurface` enabled) migrates to root `thinWalled: true` (+ `requirements["standard.thinWalled"] = 1`), `weight = clamp(transmission × thickness × thicknessValue, 0, 1)`, linear-multiplies non-white `transmissionTint` into `scatterTint` (sRGB-encoded back, `overrideScatterTint = true`), and drops `mode`/`transmission`/`transmissionTint`. Over-unity `transmission` (> 1) clamps to 1 and cannot be preserved because OpenPBR bounds `E_R + E_T ≤ 1`. Bulk files (`Diffusion Profile`, `Combined`, absent `mode` on non-Vegetation, or disabled slot) are untouched and round-trip byte-identically |
| `fuzz_weight` | float `[0,1]`, default 0 | `SurfaceEffects` R ("fuzz") | Editor-only |
| `fuzz_color` | color3 `[0,1]³`, default white | `primarySurfaceEffects` `fuzzColor` (sRGB, default white) | Present (2026-09-17): the albedo of the fuzz itself; it no longer tints the base |
| `fuzz_roughness` | float `[0,1]`, default 0.5 | `fuzzRoughness` (default 0.5 since 2026-12-04; was 0.6, and an older file that omits it loads as 0.6) | Present (2026-09-17): the Zeltner-2022 SGGX fibre sheen through its 32×32 LTC fit; what lies beneath is dimmed by `1 − w·R` |
| `coat_weight` | float `[0,1]`, default 0 | `Clearcoat` A × coat strength | Editor-only |
| `coat_color` | color3 `[0,1]³` — the **square** of normal-incidence transmittance | `Clearcoat` tint × absorption | Present (2026-09-17): the tint is coat_color, the colour seen at normal incidence, applied as `T^(1/μ_i′ + 1/μ_o′)` over the refracted cosines (preview: incident side at normal incidence) |
| `coat_roughness` | float `[0,1]`, default 0 | `Clearcoat` B | Present |
| `coat_roughness_anisotropy` | float `[0,1]`, default 0 | `Clearcoat` `anisotropy` | Present (2026-09-17), stretched along the base tangent |
| `coat_ior` | float `(0,∞)`, default 1.6 | `Clearcoat` `ior` (`F0 = ((η−1)/(η+1))²`), default 1.6 since 2026-12-04 (was 1.5; an older file that omits it loads as 1.5) | Present |
| `coat_darkening` | float `[0,1]`, default 1 | `Clearcoat` `darkening` | Present (2026-09-17): `Δ = (1 − K)/(1 − E_b K)`, `K = lerp(F(ω_o), K_r, r_b)`, `K_r = 1 − (1 − ⟨F⟩)/η²`; 0 boosts the darkening away |
| — | — | `Clearcoat` RG (coat normal) | Matches `geometry_coat_normal` |
| `thin_film_weight` | float `[0,1]`, default 0 | `SurfaceEffects` A × iridescence strength | Present (2026-09-17): blends the base Fresnel with and without the film, energy-neutral, above the base and under the coat |
| `thin_film_thickness` | **micrometres (µm)**, `[0,∞)`, default 0.5 | `SurfaceEffects` B | **Present, and the unit is µm** — see the channel-semantics note above |
| `thin_film_ior` | float `(0,∞)`, default 1.4 | `SurfaceEffects` `filmIor`, default 1.4 since 2026-12-04 (was 1.5; an older file that omits it loads as 1.5) | Present |
| — (the three default moves above) | — | slot values are sparse, so a default is the meaning of every file that omits the key. The editor writes the OLD value into a loaded coat/effects slot that omits it and the NEW value into a slot made in the session, so every saved coat/effects slot names all three; the runtime's fallbacks (1.5 / 1.5 / 0.6) stay put and never decide an editor-written file | Migration |
| — (placement) | between coat and base, folded into the Fresnel factor, energy-neutral (spec lines 867/873) | an additive post-shade term above the coat | Different, and known-wrong; scheduled, not fixed here |
| `emission_luminance` | cd/m² (nits), `[0,∞)`, norm `[0,1000]`, default 0 | `primaryEmissive` `luminance` × the A mask | Present (2026-09-17): nits; the preview maps 100 nits to display white before exposure; a pre-2026-09-17 `intensity` loads as luminance = intensity × 100 |
| `emission_color` | color3 `[0,∞)³`, default white | `primaryEmissive` RGB (sRGB) | Present; OpenPBR permits values above 1 for HDR textures, ours caps at 1 and puts the headroom in the intensity scalar |
| `geometry_opacity` | float `[0,1]`, default 1 | `primaryBaseColor` A + global opacity + alpha threshold | Present, richer |
| `geometry_thin_walled` | bool | root `thinWalled` (sparse; omitted when false) + `requirements["standard.thinWalled"] = 1` (also accepts `openPbr.geometry_thin_walled`) | Present (OpenPBR Surface v1.1.2 eq. 84–85): switches subsurface to thin-walled diffuse reflection/transmission split; replaces the retired `Vegetation` shader and `Thin Transmission` mode |
| `geometry_normal` | vector | `primaryNormal` RG (+B height, +A curvature) | Present, richer |
| `geometry_tangent` | vector | `Anisotropy` RG | Editor-only |
| `geometry_coat_normal` | vector | `Clearcoat` RG | Editor-only |
| `geometry_coat_tangent` | vector | — | Absent |

PBRM slots with no OpenPBR counterpart are FO4-specific or effect-pipeline
data rather than gaps: `TintMask`, `StateMasks`, `BentNormal`, `DetailNormal`,
`SeparateHeight`, `DynamicNormal`, `SubsurfaceDetail`, `HairDirection`,
`HairScatter`, `InteriorMap`, `Imperfections`, `WaterFlow`, `Foam`,
`IrisMasks`, `Cornea`, `Gradient`, `LayerCoverage`, `ScreenDistortion`,
`ParticleGradient`, `SixWayA`/`SixWayB`, `MotionVectors`.

### Energy rules

Independently of the parameter table, OpenPBR imposes layering rules that a
conforming implementation must obey. Two are relevant to how PBRM materials
are authored:

- **Glossy-diffuse split** (spec line 671): `f_gd ≈ f_dielectric +
  (1 − E_dielectric(ω_o)) · f_diffuse`, so `base_color` is constrained by
  `E_diffuse = (1 − E_spec) · C`. A material authored to look right *without*
  this split will read slightly dark once it is applied. The FO4 runtime
  obeys it on the sky-ambient path and, since the `bIndirectEnergySplit` key,
  on the screen-space-GI path as well; the editor preview has always obeyed
  it.
- **Multiple-scattering compensation** (spec line 425) is required, and both
  the runtime and the preview implement it.

## OpenPBR key names (v7)

PBRM v7 renames texture-slot `values` keys to OpenPBR-style `snake_case` names.
It is a **pure rename** with no value conversion, no unit change, and no
envelope or `schemaVersion` bump (materials remain `schemaVersion: 6`).

### Rule and requirement

- **Scope:** Only keys inside texture-slot `values` objects (under `primaryUv`,
  `secondaryUv`, `tertiaryUv`, and `resources`) are renamed. Root `thinWalled`,
  `openPbr`, `requirements`, slot names (`primaryBaseColor`, `primarySubsurface`,
  etc.), slot wrapper fields (`enabled`, `expanded`, `path`, `values`,
  `swapR`/`swapG`/`swapB`/`swapA`), and `settings` groups are **not** renamed.
- **Requirement:** The editor writes the OpenPBR-style names natively and adds
  `"standard.openPbrNames": 1` to root `requirements`. Older runtimes that do
  not support `standard.openPbrNames` v1 fail closed instead of silently reading
  every renamed key as its default. Conversely, any file that carries a texture
  slot under `primaryUv`, `secondaryUv`, `tertiaryUv`, or `resources` without
  `"standard.openPbrNames"` in `requirements` is rejected on load
  (`"Saved before PBRM v7 (old key names); not supported."`).
- **No legacy names:** Old (pre-v7) slot `values` key names are not read. Both
  the editor and the runtime operate on the v7 OpenPBR-style names natively; any
  pre-v7 key present inside a v7 file's `values` object is ignored.

### Deliberately non-spec names

Seven parameters intentionally use non-OpenPBR names because their stored
range, unit, or role differs from the OpenPBR Surface specification:

| Slot | Legacy key | v7 key | Why not the OpenPBR spec name |
| --- | --- | --- | --- |
| `*BaseColor` | `scale` | `base_color_scale` | Stored range differs from OpenPBR `base_weight` (`[0, 1]`). |
| `*Clearcoat` | `strength` | `coat_strength` | Separate multiplier that can exceed `1` and scales `coat_weight` (`coverage`), rather than being OpenPBR `coat_weight` (`[0, 1]`). |
| `*SurfaceEffects` | `filmFallback` (`overrideFilm`) | `thin_film_thickness_norm` (`thin_film_thickness_norm_override`) | Stored in normalized range rather than OpenPBR `thin_film_thickness` (`[0, ∞)` µm). |
| `*SurfaceEffects` | `iridescenceStrength` | `thin_film_strength` | Strength multiplier scaled by `thin_film_mask`, whose stored range differs from OpenPBR `thin_film_weight` (`[0, 1]`). |
| `*SubsurfaceParams` | `anisotropy` (`overrideAnisotropy`) | `subsurface_scatter_anisotropy_norm` (`subsurface_scatter_anisotropy_norm_override`) | Stored encoded in `[0, 1]` (`g = 2a − 1`) rather than OpenPBR `subsurface_scatter_anisotropy` (`[−1, 1]`). |
| `*SubsurfaceParams` | `radius` (`overrideRadius`) | `subsurface_radius_norm` (`subsurface_radius_norm_override`) | Stored normalized in `[0, 1]` (scaled by `subsurface_max_radius`) rather than OpenPBR `subsurface_radius` (length `[0, ∞)`). |
| `*TransmissionAbsorption` | `absorptionDistance` | `transmission_depth_world` | Stored in world/game units rather than OpenPBR `transmission_depth` scene length units. |

### Pass-through keys (not renamed)

The following slot `values` keys are intentionally left unrenamed and pass
through as-is:

- **`*Subsurface`:** `layout` (editor-only; stripped on save), `thinWalled`
  (editor-only mirror; stripped on save, serialized at root), `transmission`
  (legacy, read-only), `transmissionTint` (legacy, read-only).
- **`*Normal`:** `overrideLayerMask` (retired).
- **`*Rmaos`:** `overrideF0`, `f0` (v5 legacy).

### Full key mapping table

Slot patterns with a leading `*` expand to `primary`, `secondary`, and
`tertiary` prefixes; `secondary/tertiary*` expands to `secondary` and
`tertiary`. Generated from `map.tsv`, grouped by slot.

#### `*BaseColor`

| Legacy key | v7 key |
| --- | --- |
| `overrideColor` | `base_color_override` |
| `color` | `base_color` |
| `overrideOpacity` | `geometry_opacity_override` |
| `opacity` | `geometry_opacity` |
| `tint` | `base_color_tint` |
| `scale` | `base_color_scale` |
| `blend` | `base_layer_blend` |
| `diffuseRoughness` | `base_diffuse_roughness` |

#### `*ParticleGradient`

| Legacy key | v7 key |
| --- | --- |
| `overrideColor` | `particle_gradient_color_override` |
| `color` | `particle_gradient_color` |
| `overrideOpacity` | `particle_gradient_opacity_override` |
| `opacity` | `particle_gradient_opacity` |
| `driver` | `particle_gradient_driver` |
| `constantDriver` | `particle_gradient_constant_driver` |
| `intensity` | `particle_gradient_intensity` |

#### `*Normal`

| Legacy key | v7 key |
| --- | --- |
| `overrideNormal` | `geometry_normal_override` |
| `normal` | `geometry_normal` |
| `overrideHeight` | `geometry_height_override` |
| `height` | `geometry_height` |
| `overrideMask` | `geometry_normal_mask_override` |
| `mask` | `geometry_normal_mask` |
| `heightInBlue` | `geometry_height_in_blue` |
| `strength` | `geometry_normal_strength` |
| `alphaCarries` | `geometry_normal_alpha_carries` |
| `cavitySpecOcclusion` | `geometry_cavity_specular_occlusion` |
| `displacementScale` | `geometry_displacement_scale` |
| `displacementOffset` | `geometry_displacement_offset` |

#### `*Emissive`

| Legacy key | v7 key |
| --- | --- |
| `overrideColor` | `emission_color_override` |
| `color` | `emission_color` |
| `overrideMask` | `emission_mask_override` |
| `mask` | `emission_mask` |
| `alphaTintMask` | `emission_alpha_tint_mask` |
| `luminance` | `emission_luminance` |

#### `*SixWayA`

| Legacy key | v7 key |
| --- | --- |
| `overrideRight` | `six_way_right_override` |
| `rightFallback` | `six_way_right` |
| `overrideTop` | `six_way_top_override` |
| `topFallback` | `six_way_top` |
| `overrideFront` | `six_way_front_override` |
| `frontFallback` | `six_way_front` |
| `overrideOpacity` | `six_way_opacity_override` |
| `opacity` | `six_way_opacity` |
| `ambient` | `six_way_ambient` |
| `intensity` | `six_way_intensity` |

#### `*SixWayB`

| Legacy key | v7 key |
| --- | --- |
| `overrideLeft` | `six_way_left_override` |
| `leftFallback` | `six_way_left` |
| `overrideBottom` | `six_way_bottom_override` |
| `bottomFallback` | `six_way_bottom` |
| `overrideBack` | `six_way_back_override` |
| `backFallback` | `six_way_back` |
| `overrideEmissive` | `six_way_fire_mask_override` |
| `emissive` | `six_way_fire_mask` |
| `fireIntensity` | `six_way_fire_intensity` |

#### `*MotionVectors`

| Legacy key | v7 key |
| --- | --- |
| `strength` | `motion_vectors_strength` |

#### `*Rmaos`

| Legacy key | v7 key |
| --- | --- |
| `overrideRoughness` | `specular_roughness_override` |
| `roughness` | `specular_roughness` |
| `overrideMetallic` | `base_metalness_override` |
| `metallic` | `base_metalness` |
| `overrideAo` | `ambient_occlusion_override` |
| `ao` | `ambient_occlusion` |
| `alphaCarries` | `rmaos_alpha_carries` |
| `overrideSpecularWeight` | `specular_weight_override` |
| `specularWeight` | `specular_weight` |
| `overridePorosity` | `porosity_override` |
| `porosity` | `porosity` |

#### `*ScreenDistortion`

| Legacy key | v7 key |
| --- | --- |
| `overrideDirection` | `distortion_direction_override` |
| `direction` | `distortion_direction` |
| `overrideStrength` | `distortion_strength_override` |
| `strength` | `distortion_strength` |
| `overrideMask` | `distortion_mask_override` |
| `mask` | `distortion_mask` |
| `vectorScale` | `distortion_vector_scale` |

#### `*SpecularColor`

| Legacy key | v7 key |
| --- | --- |
| `overrideColor` | `specular_color_override` |
| `color` | `specular_color` |
| `overrideIor` | `specular_ior_override` |
| `ior` | `specular_ior` |
| `iorMax` | `specular_ior_max` |

#### `*TintMask`

| Legacy key | v7 key |
| --- | --- |
| `overrideMaskR` | `tint_mask_r_override` |
| `maskR` | `tint_mask_r` |
| `overrideMaskG` | `tint_mask_g_override` |
| `maskG` | `tint_mask_g` |
| `overrideMaskB` | `tint_mask_b_override` |
| `maskB` | `tint_mask_b` |
| `overrideMaskA` | `tint_mask_a_override` |
| `maskA` | `tint_mask_a` |
| `overlap` | `tint_overlap` |
| `colorR` | `tint_color_r` |
| `colorG` | `tint_color_g` |
| `colorB` | `tint_color_b` |
| `colorA` | `tint_color_a` |
| `animation` | `tint_animation` |
| `animationPeriod` | `tint_animation_period` |
| `animateR` | `tint_animate_r` |
| `animateG` | `tint_animate_g` |
| `animateB` | `tint_animate_b` |
| `animateA` | `tint_animate_a` |
| `colorR2` | `tint_color_r2` |
| `colorG2` | `tint_color_g2` |
| `colorB2` | `tint_color_b2` |
| `colorA2` | `tint_color_a2` |

#### `primaryStateMasks`

| Legacy key | v7 key |
| --- | --- |
| `overrideMaskR` | `state_mask_r_override` |
| `maskRFallback` | `state_mask_r` |
| `overrideMaskG` | `state_mask_g_override` |
| `maskGFallback` | `state_mask_g` |
| `overrideMaskB` | `state_mask_b_override` |
| `maskBFallback` | `state_mask_b` |
| `overrideMaskA` | `state_mask_a_override` |
| `maskAFallback` | `state_mask_a` |

#### `*BentNormal`

| Legacy key | v7 key |
| --- | --- |
| `overrideNormal` | `bent_normal_override` |
| `normal` | `bent_normal` |
| `overrideConeOcclusion` | `bent_normal_cone_occlusion_override` |
| `coneOcclusion` | `bent_normal_cone_occlusion` |
| `overrideMask` | `bent_normal_mask_override` |
| `mask` | `bent_normal_mask` |
| `strength` | `bent_normal_strength` |

#### `*DetailNormal`

| Legacy key | v7 key |
| --- | --- |
| `overrideNormal` | `detail_normal_override` |
| `normal` | `detail_normal` |
| `overrideRoughVariation` | `detail_normal_roughness_variation_override` |
| `overrideMask` | `detail_normal_mask_override` |
| `mask` | `detail_normal_mask` |
| `strength` | `detail_normal_strength` |
| `roughVariation` | `detail_normal_roughness_variation` |
| `uvScale` | `detail_normal_uv_scale` |

#### `*Anisotropy`

| Legacy key | v7 key |
| --- | --- |
| `overrideDirection` | `geometry_tangent_override` |
| `direction` | `geometry_tangent` |
| `overrideStrength` | `specular_roughness_anisotropy_override` |
| `strength` | `specular_roughness_anisotropy` |
| `overrideMask` | `specular_anisotropy_mask_override` |
| `mask` | `specular_anisotropy_mask` |
| `rotation` | `specular_anisotropy_rotation` |
| `intensity` | `specular_anisotropy_intensity` |

#### `*SurfaceEffects`

| Legacy key | v7 key |
| --- | --- |
| `overrideFuzz` | `fuzz_mask_override` |
| `fuzzFallback` | `fuzz_mask` |
| `overrideGlints` | `glints_mask_override` |
| `glintsFallback` | `glints_mask` |
| `overrideFilm` | `thin_film_thickness_norm_override` |
| `filmFallback` | `thin_film_thickness_norm` |
| `overrideIridescence` | `thin_film_mask_override` |
| `iridescenceFallback` | `thin_film_mask` |
| `fuzzStrength` | `fuzz_weight` |
| `fuzzRoughness` | `fuzz_roughness` |
| `fuzzColor` | `fuzz_color` |
| `glintIntensity` | `glints_intensity` |
| `glintScale` | `glints_scale` |
| `filmIor` | `thin_film_ior` |
| `iridescenceStrength` | `thin_film_strength` |

#### `*Retroreflection`

| Legacy key | v7 key |
| --- | --- |
| `overrideRetro` | `retroreflection_mask_override` |
| `retroFallback` | `retroreflection_mask` |
| `retroStrength` | `retroreflection_strength` |
| `retroWidth` | `retroreflection_width` |

#### `*SeparateHeight`

| Legacy key | v7 key |
| --- | --- |
| `overrideHeight` | `geometry_height_override` |
| `height` | `geometry_height` |
| `invert` | `geometry_height_invert` |

#### `*DynamicNormal`

| Legacy key | v7 key |
| --- | --- |
| `overrideNormal` | `dynamic_normal_override` |
| `normal` | `dynamic_normal` |
| `strength` | `dynamic_normal_strength` |
| `blend` | `dynamic_normal_blend` |

#### `*Subsurface`

| Legacy key | v7 key |
| --- | --- |
| `useBaseColor` | `subsurface_use_base_color` |
| `baseColorSaturation` | `subsurface_base_color_saturation` |
| `baseColorBrightness` | `subsurface_base_color_brightness` |
| `overrideScatterTint` | `subsurface_color_override` |
| `scatterTint` | `subsurface_color` |
| `overrideThicknessValue` | `subsurface_thickness_override` |
| `thicknessValue` | `subsurface_thickness` |
| `overrideWeight` | `subsurface_weight_override` |
| `mode` | `subsurface_mode` |
| `profile` | `subsurface_profile` |
| `customScatterColor` | `subsurface_custom_scatter_color` |
| `customRadiusR` | `subsurface_custom_radius_r` |
| `customRadiusG` | `subsurface_custom_radius_g` |
| `customRadiusB` | `subsurface_custom_radius_b` |
| `weight` | `subsurface_weight` |
| `thickness` | `subsurface_thickness_scale` |

#### `*SubsurfaceParams`

| Legacy key | v7 key |
| --- | --- |
| `overrideRadius` | `subsurface_radius_norm_override` |
| `radius` | `subsurface_radius_norm` |
| `overrideThicknessValue` | `subsurface_thickness_override` |
| `thicknessValue` | `subsurface_thickness` |
| `overrideAnisotropy` | `subsurface_scatter_anisotropy_norm_override` |
| `anisotropy` | `subsurface_scatter_anisotropy_norm` |
| `maxRadius` | `subsurface_max_radius` |
| `radiusScaleR` | `subsurface_radius_scale_r` |
| `radiusScaleG` | `subsurface_radius_scale_g` |
| `radiusScaleB` | `subsurface_radius_scale_b` |

#### `*HairDirection`

| Legacy key | v7 key |
| --- | --- |
| `overrideFlow` | `hair_flow_override` |
| `flow` | `hair_flow` |
| `overrideLobeShift` | `hair_lobe_shift_override` |
| `lobeShift` | `hair_lobe_shift` |
| `overrideScatter` | `hair_scatter_mask_override` |
| `scatter` | `hair_scatter_mask` |
| `strength` | `hair_direction_strength` |
| `direction` | `hair_direction_source` |
| `primaryStrength` | `hair_primary_strength` |
| `primaryRoughness` | `hair_primary_roughness` |
| `primaryShift` | `hair_primary_shift` |
| `secondaryStrength` | `hair_secondary_strength` |
| `secondaryRoughness` | `hair_secondary_roughness` |
| `secondaryShift` | `hair_secondary_shift` |

#### `*HairScatter`

| Legacy key | v7 key |
| --- | --- |
| `overrideScatterTint` | `hair_scatter_color_override` |
| `scatterTint` | `hair_scatter_color` |
| `overrideBacklight` | `hair_backlight_mask_override` |
| `backlight` | `hair_backlight_mask` |
| `scatterStrength` | `hair_scatter_strength` |
| `backlightStrength` | `hair_backlight_strength` |

#### `*TransmissionAbsorption`

| Legacy key | v7 key |
| --- | --- |
| `overrideAbsorption` | `transmission_color_override` |
| `absorption` | `transmission_color` |
| `overrideThickness` | `transmission_thickness_override` |
| `thickness` | `transmission_thickness` |
| `ior` | `transmission_ior` |
| `absorptionDistance` | `transmission_depth_world` |
| `refractionRoughness` | `transmission_refraction_roughness` |
| `thinWalled` | `transmission_thin_walled` |

#### `*InteriorMap`

| Legacy key | v7 key |
| --- | --- |
| `overrideWindowMask` | `interior_window_mask_override` |
| `windowMaskFallback` | `interior_window_mask` |
| `roomsU` | `interior_rooms_u` |
| `roomsV` | `interior_rooms_v` |
| `depth` | `interior_depth` |
| `brightness` | `interior_brightness` |
| `windowEmissive` | `interior_window_emissive` |

#### `*Imperfections`

| Legacy key | v7 key |
| --- | --- |
| `overrideSmudges` | `imperfections_smudges_override` |
| `smudges` | `imperfections_smudges` |
| `overrideScratches` | `imperfections_scratches_override` |
| `scratches` | `imperfections_scratches` |
| `overrideDust` | `imperfections_dust_override` |
| `dust` | `imperfections_dust` |
| `overrideMask` | `imperfections_mask_override` |
| `mask` | `imperfections_mask` |

#### `*WaterFlow`

| Legacy key | v7 key |
| --- | --- |
| `overrideFlow` | `water_flow_override` |
| `flow` | `water_flow` |
| `overrideTurbulence` | `water_turbulence_override` |
| `turbulence` | `water_turbulence` |
| `overrideShoreline` | `water_shoreline_override` |
| `shoreline` | `water_shoreline` |
| `speed` | `water_flow_speed` |
| `strength` | `water_flow_strength` |

#### `*Foam`

| Legacy key | v7 key |
| --- | --- |
| `overrideColor` | `foam_color_override` |
| `color` | `foam_color` |
| `overrideCoverage` | `foam_coverage_override` |
| `coverage` | `foam_coverage` |

#### `*SubsurfaceDetail`

| Legacy key | v7 key |
| --- | --- |
| `overrideEpidermal` | `subsurface_detail_epidermal_override` |
| `epidermal` | `subsurface_detail_epidermal` |
| `overrideBlood` | `subsurface_detail_blood_override` |
| `blood` | `subsurface_detail_blood` |
| `overrideOil` | `subsurface_detail_oil_override` |
| `oil` | `subsurface_detail_oil` |
| `overrideMask` | `subsurface_detail_mask_override` |
| `mask` | `subsurface_detail_mask` |

#### `*IrisMasks`

| Legacy key | v7 key |
| --- | --- |
| `overrideHeight` | `iris_height_override` |
| `height` | `iris_height` |
| `overrideLimbal` | `iris_limbal_override` |
| `limbal` | `iris_limbal` |
| `overridePupil` | `iris_pupil_override` |
| `pupil` | `iris_pupil` |
| `overrideCornea` | `iris_cornea_coverage_override` |
| `cornea` | `iris_cornea_coverage` |
| `irisDepth` | `iris_depth` |
| `limbalStrength` | `iris_limbal_strength` |
| `pupilScale` | `iris_pupil_scale` |

#### `*Cornea`

| Legacy key | v7 key |
| --- | --- |
| `overrideNormal` | `cornea_normal_override` |
| `normal` | `cornea_normal` |
| `overrideRoughness` | `cornea_roughness_override` |
| `roughness` | `cornea_roughness` |
| `overrideCoverage` | `cornea_coverage_override` |
| `coverage` | `cornea_coverage` |
| `ior` | `cornea_ior` |
| `wetness` | `cornea_wetness` |

#### `*Clearcoat`

| Legacy key | v7 key |
| --- | --- |
| `overrideNormal` | `geometry_coat_normal_override` |
| `normal` | `geometry_coat_normal` |
| `overrideRoughness` | `coat_roughness_override` |
| `roughness` | `coat_roughness` |
| `overrideCoverage` | `coat_weight_override` |
| `coverage` | `coat_weight` |
| `normalStrength` | `geometry_coat_normal_strength` |
| `strength` | `coat_strength` |
| `ior` | `coat_ior` |
| `tint` | `coat_color` |
| `absorption` | `coat_absorption` |
| `darkening` | `coat_darkening` |
| `anisotropy` | `coat_roughness_anisotropy` |

#### `secondary/tertiaryGradient`

| Legacy key | v7 key |
| --- | --- |
| `overrideColor` | `gradient_color_override` |
| `color` | `gradient_color` |
| `overrideCoverage` | `gradient_coverage_override` |
| `coverage` | `gradient_coverage` |
| `driver` | `gradient_driver` |
| `constantDriver` | `gradient_constant_driver` |
| `intensity` | `gradient_intensity` |

#### `secondary/tertiaryLayerCoverage`

| Legacy key | v7 key |
| --- | --- |
| `overrideCoverage` | `layer_coverage_override` |
| `coverage` | `layer_coverage` |
| `invert` | `layer_coverage_invert` |
| `bias` | `layer_coverage_bias` |
| `contrast` | `layer_coverage_contrast` |

#### `baseColorArray`

| Legacy key | v7 key |
| --- | --- |
| `overrideColor` | `base_color_override` |
| `color` | `base_color` |
| `overrideCoverage` | `base_coverage_override` |
| `coverage` | `base_coverage` |

#### `normalHeightArray`

| Legacy key | v7 key |
| --- | --- |
| `overrideNormal` | `geometry_normal_override` |
| `normal` | `geometry_normal` |
| `overrideHeight` | `geometry_height_override` |
| `height` | `geometry_height` |
| `overridePorosity` | `porosity_override` |
| `porosity` | `porosity` |
| `heightInBlue` | `geometry_height_in_blue` |
| `normalStrength` | `geometry_normal_strength` |

#### `rmaosArray`

| Legacy key | v7 key |
| --- | --- |
| `overrideRoughness` | `specular_roughness_override` |
| `roughness` | `specular_roughness` |
| `overrideMetallic` | `base_metalness_override` |
| `metallic` | `base_metalness` |
| `overrideAo` | `ambient_occlusion_override` |
| `ao` | `ambient_occlusion` |
| `overrideSpecularWeight` | `specular_weight_override` |
| `specularWeight` | `specular_weight` |

#### `heightArray`

| Legacy key | v7 key |
| --- | --- |
| `overrideHeight` | `geometry_height_override` |
| `height` | `geometry_height` |

#### `macroVariation`

| Legacy key | v7 key |
| --- | --- |
| `overrideColor` | `macro_color_override` |
| `color` | `macro_color` |
| `overrideRoughness` | `macro_roughness_override` |
| `roughness` | `macro_roughness` |
| `scale` | `macro_world_scale` |
| `colorStrength` | `macro_color_strength` |
| `roughnessStrength` | `macro_roughness_strength` |

## Runtime requirements

`requirements` is an optional object mapping semantic capability names to
positive integer versions:

```json
{
  "requirements": {
    "standard.primaryUv": 1,
    "standard.clearcoat": 1
  }
}
```

Optional data must not appear in `requirements`. An input or behavior that is
essential to interpreting the material must declare a requirement. A consumer
that does not provide the named capability at the required version keeps the
PBRM document valid but must fail closed instead of partially rendering it.
The initial runtime provides `standard.primaryUv` version `1`.
Fusion Shaders from 2026-12-04 also provides `standard.subsurface` version `2`
(below); the editor writes it only for a layout v2 material. Root `thinWalled: true`
writes `standard.thinWalled` version `1` so older runtimes fail closed instead of
drawing Diffusion Profile.

### Subsurface layout v2

`requirements: {"standard.subsurface": 2}` switches `primarySubsurface` to the
v2 channel layout and adds the `primarySubsurfaceParams` input. Without the
requirement (or at 1) the file is layout v1, unchanged. An older runtime that
does not know version 2 fails the material closed instead of reading the
channels with the v1 meaning.

| Input / channel | Layout v1 | Layout v2 |
|---|---|---|
| `primarySubsurface` RGB | linear scatter tint × the profile colour | sRGB subsurface colour; the profile sets the radius only (no tint) |
| `primarySubsurface` A | thickness (`overrideThicknessValue` / `thicknessValue`) | subsurface weight, multiplies `weight` (`overrideWeight` checked = constant, the default) |
| `primarySubsurfaceParams` R | — | radius (`overrideRadius` / `radius`): saved, not rendered yet |
| `primarySubsurfaceParams` G | — | thickness (`overrideThicknessValue` / `thicknessValue`, default 1) |
| `primarySubsurfaceParams` B | — | anisotropy g encoded 0..1 (`overrideAnisotropy` / `anisotropy`, default 0.5 = isotropic) |
| `primarySubsurfaceParams` extra | — | `maxRadius`, `radiusScaleR/G/B` (OpenPBR `subsurface_radius_scale`, saved for later) |

- Diffusion coverage: `weight × A weight × thickness × thickness scale`. The
  thin lobe uses `thickness × thickness scale` (no weight, as in v1) and its
  strength × `(1 + g)`, g = `anisotropy × 2 − 1`.
- A disabled `primarySubsurfaceParams` input means thickness 1 and g 0.
- The editor-only value `layout` (`Layout v1`/`Layout v2`) on
  `primarySubsurface` drives the UI; it is never saved, the requirement is.
- Migration: `pbrm migrate --subsurface-v2` (and the Skin/Vegetation
  templates) bake the linear scatter tint × profile colour into the sRGB
  `scatterTint` (the nearest 8-bit code, within one step) and move
  `thicknessValue` to `primarySubsurfaceParams`. A slot that samples its map
  (RGB or A) is reported and kept on v1: the texture repack (A to
  `primarySubsurfaceParams` G, RGB re-encode) is not written yet.
- Preview: the profile stops tinting and the params thickness constant is
  used; the A weight and the params maps are not sampled by the preview (the
  runtime samples both).

### Subsurface colour from the base colour

`primarySubsurface` values `useBaseColor` (bool, default false),
`baseColorSaturation` (`[0,4]`, default 2) and `baseColorBrightness` (`[0,4]`,
default 1).

- On: the subsurface colour is the base colour shaped as
  `c = base^s × (lum(base) / lum(base^s)) × brightness`, lum with Rec. 709
  weights (linear), then × `scatterTint`. s = 1 is the base colour as is, 2 is
  roughly light filtered twice through a leaf, 0 is grey at the base
  luminance. The map's RGB is not read (`overrideScatterTint` has no effect).
- On: the map is a one-channel mask read from **R** (R8 lossless or BC4), in
  the role A has otherwise: thickness in layout v1, weight in layout v2,
  behind the same override toggle.
- Off: unchanged: RGB colour, mask in A (a four-channel map).
- A runtime that does not know `useBaseColor` reads the map with the old
  meaning: with the overrides at their defaults it samples nothing, so it
  renders the constants.

## Minimal Standard runtime slice

The first Community Shaders runtime slice recognizes only `Standard`
and these Primary UV socket keys:

| Socket | Texture data | Missing-value defaults |
| --- | --- | --- |
| `primaryBaseColor` | sRGB RGB color, A opacity/coverage | `overrideColor=true`, color `#FFFFFF`; `overrideOpacity=true`, opacity `1.0`; tint `#FFFFFF`, scale `1.0`, blend `Base`, `diffuseRoughness` `0.0` |
| `primaryNormal` | linear RG tangent normal, optional B height, A signed curvature or cone map per `alphaCarries` | `overrideNormal=true`, neutral normal `#8080FF`; strength `1.0`, `heightInBlue=false`, `alphaCarries="None"`, `cavitySpecOcclusion=1.0` |
| `primaryRmaos` | linear R roughness, G metallic, B AO, A specular weight or porosity | `override*` channel fields default true; roughness `0.5`, metallic `0.0`, AO `1.0`, specular weight `1.0`; `alphaCarries="Specular Weight"`, `overridePorosity=false`, porosity `0.5` |
| `primaryEmissive` | sRGB RGB radiance, A intensity mask (or the emissive tint mask when `alphaTintMask`) | color `#FFFFFF`, luminance `0.0` (nits), alphaTintMask false |
| `primarySpecularColor` | sRGB RGB specular tint (read only while `overrideColor=false`), A specular IOR map (read only while `overrideIor=false`) | `overrideColor=true`, `color=#FFFFFF`, `overrideIor=true`, `ior=1.5`, `iorMax=4.25`; the IOR constants are read whether or not the slot is enabled; an enabled slot with RGB overridden or no map tints with `color`; a disabled or absent slot means a white tint and the constant IOR |

`primarySpecularColor` RGB is the OpenPBR `specular_color` tint on the
dielectric Fresnel, and its alpha, while `overrideIor=false`, is the
`specular_ior` map. The dielectric F0 resolves as

    F0_ior = ((ior − 1) / (ior + 1))²
    ior    = overrideIor ? ior : specularColor.a × iorMax     (ior, iorMax, overrideIor on the slot)
    F0     = specularWeight × specularColor.rgb × F0_ior

with `specularWeight` the RMAOS alpha (while `alphaCarries="Specular Weight"`
and `overrideSpecularWeight=false`) or the constant, and the tint white when
the slot is absent. A material without the map at the defaults (weight 1,
IOR 1.5) is F0 0.04, the v5 default point bit for bit. Metals are untouched:
their F0 is the base color, mixed in by metallic. The consumer no longer
clamps the dielectric F0 to 0.16: the weight can only lower the level and the
IOR owns it. Surface states blend the resolved dielectric F0 (after weight,
tint and IOR, before the metal mix, as in v5). An opaque colour map decodes
A as `1.0`, which would read as the IOR ceiling; that is why the alpha is
read only behind `overrideIor=false` (the override defaults to true, and the
editor forces it while the texture has no alpha channel).

A texture is sampled only when its slot has `enabled=true`, a non-empty valid
runtime path, and the corresponding positive `override*` flag is false.
Otherwise the constant applies. Missing or unavailable texture channels force
their positive overrides on, with one documented exemption: `overridePorosity`
defaults false and is never auto-forced, because an absent porosity source has
a meaningful derived value (the roughness/metallic heuristic). RMAOS alpha is
sampled as specular weight only while `alphaCarries` is `Specular Weight` and
`overrideSpecularWeight=false`; while alpha carries porosity, the weight
always uses its constant (default `1.0`).

The runtime feature mask is derived rather than serialized. The initial bit
assignments are:

| Bit | Name | Condition |
| ---: | --- | --- |
| 0 | `BaseColorTexture` | enabled, valid `primaryBaseColor` path |
| 1 | `NormalTexture` | enabled, valid `primaryNormal` path |
| 2 | `NormalHeightBlue` | bit 1 and `heightInBlue=true` |
| 3 | `RmaosTexture` | enabled, valid `primaryRmaos` path |
| 4 | `RmaosRoughness` | bit 3 and `overrideRoughness=false` |
| 5 | `RmaosMetallic` | bit 3 and `overrideMetallic=false` |
| 6 | `RmaosAo` | bit 3 and `overrideAo=false` |
| 7 | `RmaosSpecularWeight` | bit 3, `overrideSpecularWeight=false`, and `alphaCarries="Specular Weight"` |
| 8 | `EmissiveTexture` | enabled, valid `primaryEmissive` path |
| 9 | `NormalCurvature` | bit 1 and `alphaCarries="Curvature"` |
| 10 | `RmaosPorosity` | bit 3 and `alphaCarries="Porosity"` |
| 26 | `SpecularIorTexture` | enabled, valid `primarySpecularColor` path, and `overrideIor=false` |
| 27 | `NormalConeMap` | bit 1 and `alphaCarries="Cone Map"` (reserved; no consumer yet) |

Bits 11-24 were taken by later runtime slices for per-channel base/normal/
emissive sampling, composition, and the subsurface bindings; the runtime
header `src/Materials/PBRM.h` is authoritative for those. The next assignment
is:

| Bit | Name | Condition |
| ---: | --- | --- |
| 25 | `SpecularColorTexture` | enabled, valid `primarySpecularColor` path, and `overrideColor=false` |

These are parser/cache feature bits, not the older BGSM CB2 sentinel. Secondary
UV, specialized shaders, and other sockets remain parseable authoring data but
are outside the first runtime binding slice.

### Tint mask

`primaryTintMask` (Standard and Advanced Subsurface) is read by Fusion Shaders
from 2026-12-04 (its `docs/PBRM-RUNTIME.md` "Tint mask"). No requirement: an
older runtime ignores the slot. Keys in `values`:

| Key | Default | Meaning |
| --- | --- | --- |
| `overrideMaskR..A` | true | true = constant `maskR..A`; false = sample that channel of the linear mask texture |
| `maskR..A` | 0 | constant mask, 0-1 |
| `colorR..A` | `#FFFFFF` | sRGB tint colour per channel |
| `overlap` | `Normalize` | `Normalize` (divide by the sum when it passes 1), `Add`, `Priority RGBA` (R first, each later channel only takes what is left) |
| `animation` | `None` | `None`, `Hue Cycle` (hue turns once per period about the grey axis), `Color Cycle` (eases colour -> second colour -> colour once per period) |
| `animationPeriod` | 10 | seconds per cycle, 0.1-600 |
| `animateR..A` | false | which channels animate |
| `colorR2..A2` | `#FFFFFF` | Color Cycle's second colour |

Formula (runtime and preview): base x prod_i lerp(1, linear(colour_i), mask_i)
after the overlap rule. White or zero-mask channels change nothing. Not read by
the runtime yet: per-reference colours from an OMOD (.recx), `Free`/`Choice`
colour modes. The runtime reads a mask without alpha as A = 0; the preview's
decoder may read it as 1.

### Emissive tint mask

`primaryEmissive` `values.alphaTintMask` (bool, default false; added
2026-12-04). False or absent: the emissive alpha is the intensity scalar, as
before. True: the alpha is the emissive tint mask, filled with the emissive
tint colour, the "E" channel of the Fusion Shaders workbench picker. The
slot's `color` is its default; a colour picked at the workbench replaces it.
The texture RGB is not used. The intensity mask override still applies: with
`overrideMask` true, the constant `mask` stands for the alpha everywhere.

Preview: emission = linear(`color`) x mask x luminance. Read by Fusion
Shaders: not yet (an older runtime keeps the scalar reading). Only the primary
set's flag is meant for the runtime.

## Path contract

The editor retains `path` exactly as authored. This preserves round trips and
allows absolute paths for local preview, but absolute paths are not portable
runtime material references.

For runtime lookup and cache keys, a consumer must:

1. Treat an empty or whitespace-only path as no texture.
2. Convert `/` to `\\`, remove leading `.\\`, collapse repeated separators,
   and compare/cache case-insensitively.
3. Treat a leading `textures\\` as optional so both Data-relative and
   texture-root-relative authoring resolve to the same engine texture key.
4. Reject drive-qualified, UNC, root-qualified, and parent-traversal paths.
5. Preserve the authored string in diagnostics; normalization is a derived
   lookup value and must not rewrite the document.

Path rejection disables that texture slot and reports a material diagnostic; it
does not make the whole PBRM envelope unparsable.

## Errors, fallback, and migration

Invalid magic, an envelope/schema version other than `4`, `5` or `6`, an invalid
payload size, malformed/non-object JSON, an unknown schema, an empty shader
name, wrong root field types, and malformed requirement versions are hard
parse errors. An unknown non-empty shader name is valid but
runtime-unsupported.

v4 and v5 read through in-memory migrations and save as v6. v5 constants
migrate exactly (`specularWeight = min(f0 / 0.04, 1)`; an F0 above 0.04 moves
its level into `primarySpecularColor.ior`), while texture alphas authored as F0 or tint
weight cannot: the loader marks them (`legacyF0Alpha`, `legacyTintAlpha`) for
the editor's validation quick-fix or `pbrm migrate`, which rewrite the
textures beside a `.v5.bak` (PBRM-v6-Specular.md section 4).
There is no implicit migration from PBRM versions 1-3 and no best-effort read
of future versions. Additive optional fields, slots, and requirements remain
v6. Existing names, channel meanings, and defaults are stable. Only an
incompatible semantic or structural change may use a new envelope/schema
version (v7), and that change requires an explicit migrator.

PBRM is standalone. A NIF directly references its `.pbrm`; no same-name BGSM or
BGEM is consulted. An invalid, unsupported, or requirements-incompatible PBRM
uses the runtime's fail-closed invalid-material behavior.

The Community Shaders renderer bridge has its own ABI versions, independent of
the PBRM v4 envelope. Draw-constant ABI `1` is a 96-byte `b13` block; texture
binding ABI `1` maps Base Color to `t0`, Normal to `t1`, and packed RMAOS to
`t2`. An ABI mismatch must take the vanilla path rather than reinterpret rows or
texture slots.

## Golden fixtures

The exact typed JSON contracts used by tests live in:

- `tests/fixtures/minimal-standard-surface.json`
- `tests/fixtures/secondary-uv.json`
- `tests/fixtures/landscape.json`

The test suite wraps each JSON fixture in the v5 binary envelope, parses it,
compares the complete typed JSON object, saves it again, and compares the exact
compact payload. The JSON files are text-form golden sources so format changes
remain reviewable.
