# Shaders, surfaces and materials

The GLSL file is the only place that states what a shader reads. There are two kinds:

| | Engine program | Surface |
|---|---|---|
| For | A render pass: lighting, culling, skybox, ImGui | The look of a material |
| Files | `Assets/Shaders/<path>.vert` + `.frag`, or `.comp` | `Assets/<path>.surface` + one or more `.mat` |
| C++ | A generated header with structs and typed bindings | None |
| A mistake is | A compile error | A logged error, and the last good version or the fallback surface |
| Change it while the game runs | Yes, when its interface stays the same | Yes, also its parameters |

The design, and why it is this way: [`Plans/shader-programs.md`](../Plans/shader-programs.md). The build side
(where the files go, the tools it needs): [`building.md`](building.md#shaders).

## Surfaces: a new look for a mesh

Write a `.surface` file with one function. It has no `#version` and no outputs: the engine puts it into its own
template (`Assets/Shaders/Surface/`), so a change of the G-buffer does not break it.

```glsl
layout(set = 1, binding = 0) uniform Params
{
    vec4 rustColor;
    float amount;
} params;

layout(set = 1, binding = 1) uniform sampler2D baseMap;

void Surface(in SurfaceInput i, inout SurfaceOutput o)
{
    o.Albedo = mix(texture(baseMap, i.UV).rgb, params.rustColor.rgb, params.amount);
    o.Roughness = mix(0.4, 0.9, params.amount);
}
```

A `.mat` file names the surface and gives the values. Many can share one surface:

```json
{
    "surface": "Materials/Rust.surface",
    "params": { "rustColor": [0.45, 0.17, 0.06, 1.0], "amount": 0.55 },
    "textures": { "baseMap": "Textures/SheetMetal/SheetMetal_A.png" }
}
```

- `SurfaceInput`: `UV`, `WorldPos`, `Normal` (length 1), `Color` (of the vertex), `Time` (seconds).
- `SurfaceOutput`: `Albedo` (white), `Normal` (of the shape), `Metal` (0), `Roughness` (0.5), `Emissive` (black),
  `Alpha` (1). Set only what you need.
- `PerturbNormal(i, texel * 2.0 - 1.0)` turns a normal map into a world normal.
- Your resources go in **set 1**: at most one uniform block, and `sampler2D` textures. Set 0, and names that start with
  `fling`, are the engine's.
- A parameter is a number or a list of numbers: 3 for a `vec3`, 16 for a `mat4` (by column), one element after the
  other for an array. Values go by name, so parameters can move, come and go. A name that does not fit, or a parameter
  with no value, is a logged error that names the file.
- A `.mat` file with no `surface` uses `Materials/Default.surface`: the textures `albedo`, `normal`, `metal`, `rough`,
  which can be keys of the file itself.
- From C++: `Material::Create(AssetPath("Materials/Rust.mat"))->SetParam("amount", 0.7)` and `SetTexture` (`Material.h`).
  Main thread only. `SetParam` costs one small write. It changes every mesh with that material.
- Colors are linear. A color texture is converted from sRGB when the surface reads it. A texture with `normal`,
  `metal`, `rough`, `height`, `mask`, `occlusion` in its name, or named `ao`, is data and is read as it is. The `.mat`
  file can say otherwise: `"colorSpace": { "flow": "linear" }`.

Examples: `Rust.surface`, `Wave.surface` and `Lava.surface` in `Assets/Materials/`, shown in `Assets/Levels/SurfaceTest.json`.

### Transparent and cutout

`#pragma fling transparent` draws the surface after the opaque meshes, from far to near, blended by `o.Alpha` (glass,
water). `#pragma fling alpha_cutoff 0.5` leaves out the pixels with `o.Alpha` below 0.5 (leaves, fences), and its shadow
has the same holes. Examples: `Glass.surface` and `Lattice.surface`, shown in `Assets/Levels/TransparencyTest.json`.

A transparent surface has limits: it casts no shadow, its `Emissive` does not glow, and each mesh is sorted as a whole,
by the middle of its bounds. Its fragment shader also holds the engine's lighting code, so do not give your functions
the names that `Assets/Shaders/Lighting/Scene.h` uses.

### Particles

A `ParticleEmitter` component makes smoke, fire and sparks at its entity (`ParticleEmitter.h` has each value). The
particles are only a picture: each frame makes them again from the emitter and the time, so they are not in the state
hash. They are sorted with the transparent meshes, fade where they meet geometry, and glow when they give light.
`Assets/Levels/TransparencyTest.json` has a campfire. They are not lit by the lights of the level.

### Light from all around

Every surface also reflects the light of the skybox: a soft part by its normal, and a mirror part that blurs with
`Roughness` (`SkyLight`, `Lighting/Scene.h`). In a level with no skybox that light has one color, `[Graphics]
AmbientColor`. `[Graphics] AmbientStrength` scales it, and 0 turns it off. It is the same everywhere: a closed room is
as bright inside as the open air.

### Light and glow

`o.Emissive` is the light that a pixel gives by itself, for lava, lamps and screens. No light or shadow changes it, and it
can be more than 1:

```glsl
o.Emissive = params.hotColor * params.heat * crack;
```

- It also glows: the light spreads over the pixels around it (`GlowSubpass`). More light gives more glow.
- `[Graphics] GlowStrength` in `Config/EngineConf.ini` (default 0.3) makes all glow stronger or weaker, and 0 turns it off.
  The editor's GPU Options window has a slider for it. From C++: `VulkanApp::SetGlowStrength`.
- It does **not** light other meshes by itself: add a `light` to the `.mat` file, see below.
- The glow comes from the pixels on the screen. A mesh that is out of view, or behind another one, gives none.
- Only `Emissive` glows, and not a bright reflection or the sky.
- The glow pass costs nothing in a scene where no surface has the word `Emissive`, or an `#include`, which can hide it.
  So do not write `o.Emissive = vec3(0.0)`: that is the default.

To light what is around the mesh, give the material a `light`. Every mesh with the material then gets point lights, which
move with it, so do not place them in the level:

```json
"light": { "color": [1.0, 0.35, 0.08], "intensity": 20.0, "range": 4.0, "offset": [0.0, 0.6, 0.0] }
```

- Pick the color and the intensity by eye: the engine does not read them from the shader, so they do not follow the pattern or a
  `SetParam`. From C++: `Material::SetLight`.
- `intensity` (1) is for the whole mesh. A long mesh shares it between up to 4 lights in a row.
- `range` (5) is from the surface of the mesh, and `offset` (0) moves the lights, both in world units. A flat mesh on a floor
  needs an offset, or the light comes from inside the floor.
- They are point lights, so they have no shadows, and shiny materials show a highlight and not a mirror image.
- A frame has at most 1024 point lights, and 255 can reach one part of the view (`--light-culling`). The ones that are placed in the level go first. Those of emissive meshes that reach
  nothing in the view do not count.
- They are a stand-in until there is global illumination ([`Plans/live-iteration.md`](../Plans/live-iteration.md), step 10).

### Moving vertices

A second function, `Vertex`, moves vertices, for wind, waves and wobble:

```glsl
#pragma fling max_offset 0.3

void Vertex(in VertexInput i, inout VertexOutput o)
{
    o.WorldOffset = i.Normal * sin(i.Time) * params.height;
}
```

- `max_offset` is necessary: the farthest a vertex moves, in world units. Culling grows the box of the mesh by it, and
  the template cuts a longer offset. Keep it small: a large one culls less.
- Set `o.Normal` when the light must follow the new shape. The engine cannot find it for you.
- `Time` comes from the ticks and the blend point, never from the clock, so one blend point always gives the same
  picture. It does not move in the editor before Play.
- Physics uses the shape that did not move.
- `Surface` and `Vertex` go to different shaders. Helper functions go to both, so they cannot use `dFdx` or `texture`
  with an automatic level.

## The render order and anti-aliasing

The `DEFERRED` pipeline draws one frame in this order:

1. The G-buffer (`OffscreenSubpass`) and the shadow maps.
2. The skybox and the deferred lighting draw the lit picture into a float image (`SceneTargets`), in linear light.
   Then compute blurs the glow (`GlowSubpass`).
3. The tone map (`TonemapPass`, `Assets/Shaders/Post/tonemap.frag`) adds the glow, applies the exposure, tone maps and
   encodes with the gamma. This is the one place where linear light becomes display color. In a build with debug
   shapes (Docs/debug-draw.md), their lines are drawn after it, so anti-aliasing smooths them.
4. Anti-aliasing (`AntiAliasingSubpass`, `Assets/Shaders/PostProcess/fxaa.frag`): a post-process.
5. The editor UI (ImGui), so its text stays sharp.

With anti-aliasing on, step 3 draws into an image that `AntiAliasingSubpass` owns, and step 4 draws that image into
the swap chain image. With it off, steps 3 and 5 draw into the swap chain image in one render pass, and there is no
step 4. A screenshot is taken after step 5, so it has what the window shows.

There are three methods (`AntiAliasingMethod`, in Core):

| Method | What it does | Pass on llvmpipe at 1920x1080 |
| --- | --- | --- |
| `off` | No step 4 | none |
| `fxaa` (default) | Finds the ends of each edge, up to about 26 pixels away | 7.2 to 8.0 ms |
| `fxaa-fast` | Blurs along the edge, from at most 4 pixels away. Textures and thin details get softer | 6.4 to 6.5 ms |

The times are of a Debug build on a software driver: they compare the methods, and do not tell what a GPU takes. About
3 ms of each is the pass itself (a shader that only copies the image takes that long).

`[Graphics] AntiAliasing` in `Config/EngineConf.ini`, `--anti-aliasing off|fxaa|fxaa-fast` (`on` is `fxaa`) and the
editor's GPU Options window set the method. From C++: `VulkanApp::SetAntiAliasing` (the engine calls it before every
frame with the value of `RunControls`, so change it there in a game that runs on `Engine`).

Both FXAA methods are one pipeline, and a push constant picks the path, so a change at run time makes nothing again.

FXAA works on one frame only, with no history: the same snapshots and blend point give the same pixels. It computes the
luma from the display colors, and a pixel with little contrast around it keeps its exact value. It does not add detail
to geometry that is thinner than a pixel, and such geometry can still shimmer in motion.

## Live changes (development builds)

Save a shader, a `.surface` or a `.mat` file while the game or the editor runs, and it is used in about half a second.

- An error is logged with the file and the line, and the last good version stays. A surface that never compiled shows
  `Materials/Fallback.surface`, a pink and black pattern.
- A change of the **interface** of an engine program (a binding, a struct, an input) needs a C++ build, and the log
  says so. So does a change of the engine data in `Assets/Shaders/Surface/`.
- It needs `glslangValidator`, at the path that configure found.
- `[Graphics] ShaderReload=false` in `Config/EngineConf.ini` turns it off. It is always off with `--unattended`, because
  a file changes at a time that nobody can repeat. Such a run compiles a new or changed surface before the first frame.
- **Shipping builds** have no compiler. They use what the build compiled, so configure again (`cmake -B build`) after you
  add a `.surface` file: the CMake list finds the files at configure time.

## Engine programs: a shader for a render pass

1. Write `Assets/Shaders/Folder/thing.vert` and `thing.frag` (or `thing.comp`). The shaders with one path and stem are
   one program, `Folder/thing`.
2. Add them to `fling_add_shaders` in `FlingEngine/Graphics/CMakeLists.txt`.
3. Include `"Shaders/Folder/thing.h"`. The build generates it in `build/GeneratedShaders/`. Do not edit or commit it.

```cpp
namespace Thing = Shaders::Folder::thing;

m_Program = ShaderProgram::Create(Thing::Desc(), m_Device);     // null, with a logged reason, on failure
TypedBuffer<Thing::Camera> Buffer(1, Usage, Memory);            // the struct of the block "uniform Camera"
m_Program->Write(Set, Thing::Bindings{.camera = Buffer, .colorMap = SampledRef(ImageInfo)});
m_Program->WriteOne(Set, Thing::Ids::camera, OtherBuffer);      // one binding
m_Program->Push(Cmd, Thing::Push{...});                         // push constants
```

- A binding that is left out, or that has the wrong kind or struct, does not compile. Never write a binding number, a
  descriptor count or a copy of a shader struct in C++.
- A field is the name of the GLSL variable, or of the block when it has no variable name.
- `GraphicsPipeline` takes a `PipelineState` (cull, depth, blend, vertex layout). The vertex layout
  (`Vertex::Layout()`) lists every field, and the program picks the ones that it reads, by location.
- A pass overrides `GatherPrograms` and `OnProgramCompiled` (`Subpass.h`) when it has programs of its own beside the
  one that it gives to `Subpass`. That is what makes them reload.

### Struct rules

The generator adds padding and checks every offset with `static_assert`. It refuses a member that no C++ type matches,
and the error names the shader, the block and the member:

- a `mat3`, or an array of `float`, `vec2` or `vec3` in a uniform block (std140): use `mat4` or `vec4`
- a `bool` in a block: use `uint`
- a row-major matrix

These rules are for engine programs. The parameters of a surface have no C++ struct, so a `mat3`, a
`bool` and any array work there. A struct and a row-major matrix do not.

## Checks

| When | What is found |
|---|---|
| Shader build | Two stages that do not agree on a binding; a vertex output that does not fit the fragment input; a struct rule |
| C++ build | A binding not set or of the wrong kind; a struct whose layout changed |
| Load | A `.spv` or `.program` file that is missing, or of another build (`build/Shaders`) |

Tests: `ShaderReflectTests` (the generator), `GraphicsTests "[shaders]"`, the `Shader binding check` tests (code that
must not compile), and `Sandbox: offscreen surfaces` with `-DFLING_TEST_OFFSCREEN=ON`. After a change of the
generated text, update `FlingTests/ShaderReflect/Golden/Golden.h`.
