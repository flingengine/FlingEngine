# Rendering

How a frame is lit and filtered. Shaders and materials: [`Skills/shaders.md`](../Skills/shaders.md). Frames in flight:
[`frame-pipelining.md`](frame-pipelining.md). `Assets/Levels/RenderingTest.json` shows most of what is here.

## The passes of a frame

| Pass | What it draws | Where |
|---|---|---|
| Upload, G-buffer | Opaque and cutout meshes | `OffscreenSubpass` |
| Shadows | The depth of the meshes, from each light that casts a shadow | `OffscreenSubpass::RecordShadows`, `ShadowPass` |
| Lights | Which point lights reach each cluster (compute) | `SceneLighting`, `Lighting/cluster.comp` |
| Lighting | The G-buffer, lit, into an HDR image in linear color | `GeometrySubpass`, `Deferred/deferred.frag` |
| Sky | The skybox, where no mesh is | `SkyboxSubpass` |
| Transparent | Transparent surfaces and particles, far to near | `ForwardPass` |
| Glow | The light of emissive pixels, spread out | `GlowSubpass` |
| Tonemap | Adds the glow, applies the exposure, tone maps, encodes with the gamma | `Post/tonemap.frag` |
| Anti-aliasing | Smooths the edges (FXAA) | `AntiAliasingSubpass`, `PostProcess/fxaa.frag` |
| Screen | Debug views and ImGui | |

Every pass up to Tonemap works with **linear** light in a 16 bit float image. Only `Post/tonemap.frag` makes display
color.

## Colors and textures

- Color textures are sRGB: the GPU converts them to linear light when a shader reads them. Data textures are not.
- The name of a texture in a `.mat` file says which it is: `normal`, `metal`, `rough`, `height`, `mask`, `occlusion` and
  `ao` are data, everything else is color. The file can say otherwise: `"colorSpace": { "flow": "linear" }`.
- Colors of lights, of materials and of particles are linear values.

## Lighting

Cook-Torrance with GGX (`Lighting/Brdf.h`). The deferred pass and transparent surfaces call the same
`ShadeSurface` (`Lighting/Scene.h`).

**Light from all around.** A surface that no light reaches still gets the light of the sky:

- Diffuse: the skybox as spherical harmonics (`SphericalHarmonics`, made on the CPU when the level loads).
- Reflections: the skybox filtered once for each roughness (`Ibl/prefilter.comp`), and a table of the BRDF
  (`Ibl/brdf.comp`).
- A level with no skybox uses `AmbientColor`. `AmbientStrength` scales both.
- The sky is not blocked: the inside of a closed room is as bright as the outside. That needs ambient occlusion or
  global illumination, which the engine does not have.

## Shadows

- **Sun**: the first directional light with `castShadows` (the default) gets 3 cascades up to `ShadowDistance` from the
  camera. The cascades move in whole texels, so edges do not crawl when the camera moves.
- **Point lights**: `castShadows` is off by default. Each frame, the `PointShadows` lights (at most 4) that light the
  view the most get a shadow. Each one draws the scene six times.
- `MeshRenderer.castShadows` (default on) leaves a mesh out of every shadow.
- A cutout surface has holes in its shadow. A transparent surface casts no shadow.
- Edges are filtered with 3 x 3 samples.

## Many lights

A frame has at most 1024 point lights. The view is cut into 16 x 9 x 24 clusters, and a compute pass lists the lights
that reach each one. A pixel reads only the lights of its cluster, so the cost follows the lights near the pixel and
not the lights in the level. One cluster holds at most 255 lights: more than that in one place are dropped there.
`LightCulling=off` reads every light, to compare. The picture is the same.

## Transparent and cutout surfaces

```glsl
#pragma fling transparent          // glass, water: set o.Alpha
#pragma fling alpha_cutoff 0.5     // leaves, fences: pixels with o.Alpha below 0.5 are not drawn
```

- A cutout surface is drawn with the opaque meshes. It costs little and can cast shadows.
- A transparent surface is drawn after the opaque meshes and lit in the forward pass. `o.Alpha` covers what is behind
  with the diffuse color. Highlights and reflections stay at full strength, as on real glass.
- Meshes and particles are sorted by their centers. Two transparent meshes that cross each other can draw in the wrong
  order. There is no refraction.
- A transparent surface does not glow, and does not cast a shadow.

## Particles

Add a `ParticleEmitter` component (it needs a `Transform`) for smoke, fire or sparks:

```json
"ParticleEmitter": {
    "rate": 30, "lifetime": 1.2, "speed": 1.1, "radius": 0.18,
    "startSize": 0.35, "endSize": 0.05,
    "startColor": [0, 0, 0, 0], "endColor": [0, 0, 0, 0],
    "startEmissive": [6, 2.2, 0.4], "endEmissive": [1.5, 0.2, 0]
}
```

- Color covers what is behind (smoke). Emissive adds light and glows (fire, sparks).
- Particles are only a picture. Each frame makes them again from the emitter and the time (`ParticleSim`), so there is
  no particle state: nothing for the state hash or rollback, and one blend point always gives the same picture. The
  price: they do not collide, and when an emitter moves, its particles move with it.
- Particles are not lit and cast no shadow.
- At most 2048 particles for each emitter and 65536 for a frame.

## Anti-aliasing

FXAA on the finished picture, before the editor UI. `--anti-aliasing` and `[Graphics] AntiAliasing` choose it; see
[`Skills/shaders.md`](../Skills/shaders.md).

## Settings

`[Graphics]` in `Config/EngineConf.ini`, or `--graphics` for one run:

```bash
Sandbox --graphics "Shadows=off,LightCulling=off"
```

| Key | Default | |
|---|---|---|
| `Shadows` | on | Sun and point light shadows |
| `ShadowResolution` | 2048 | Texels of each sun cascade |
| `ShadowDistance` | 60 | How far the sun casts shadows |
| `PointShadows` | 4 | Point lights with a shadow in one frame, 0 to 4 |
| `PointShadowResolution` | 512 | |
| `LightCulling` | on | Clusters |
| `AmbientStrength` | 1.0 | |
| `AmbientColor` | 0.15 0.17 0.2 | For a level with no skybox |

The editor's GPU Options window changes `Shadows`, `LightCulling` and `AmbientStrength` at run time.
