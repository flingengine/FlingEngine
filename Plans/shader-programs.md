# Shader programs: C++ bindings generated from the shaders

Status: done, all six phases. The rules for daily work are in [`Skills/shaders.md`](../Skills/shaders.md). This file keeps
the reasons. "What exists today" describes the code before this work, and the names in the examples below can differ from
the code: `Deferred/mrt` is now the surface template in `Assets/Shaders/Surface/`.

## Goal

The GLSL file is the only place that states a shader's interface. The build reads the compiled SPIR-V with
SPIRV-Cross and generates a C++ header for each shader program: its structs, its bindings, its push
constants and its layout. A `ShaderProgram` class uses that header to make the Vulkan objects.

- To add a uniform, edit the GLSL and set the new field in C++. There is nothing else to edit.
- A mistake (a forgotten binding, a buffer where a texture goes, a wrong struct) is a compile error.
- No new third-party dependency: SPIRV-Cross is already in `external/`.

- New material shaders can be written while the engine runs, with no C++ (phase 6).

Not in this plan: a new shader language, bindless descriptors, a node graph for materials, render passes
defined by data.

## What exists today

SPIRV-Cross is built, linked to Graphics and included in `Shader.h`, but no code calls it. `Shader.cpp` has its own
SPIR-V parser (from the niagara project). It finds only the binding numbers and descriptor types of set 0, and
whether there are push constants. `GraphicsPipeline` uses it to make the descriptor set layout. Everything
else is written by hand:

| Fact stated in the shader | Where C++ states it again |
|---------------------------|---------------------------|
| Block structs | `OffscreenUBO`, `OffscreenCameraUBO`, `LightingUbo`, `CameraInfoUbo`, `SkyboxUbo`, `CullParams`, `OcclusionSlot`, `DownsamplePush`, `PushConstBlock`, with padding and offset checks by hand |
| Array sizes (8 and 128 lights) | `DeferredLightSettings` |
| Binding numbers and types | Each `VkWriteDescriptorSet` in `OffscreenSubpass`, `GeometrySubpass`, `SkyboxSubpass`, `ImGuiSubpass`, `OcclusionCuller` |
| Set layouts | Again in `OcclusionCuller::CreatePipelines` and `ImGuiSubpass`, which do not use the reflection |
| Push constant ranges | `OcclusionCuller`, `ImGuiSubpass`. `GraphicsPipeline` always passes none, so its passes cannot use push constants |
| Descriptor pool sizes | `OffscreenSubpass`, `RenderPipeline`, `ImGuiSubpass`, `OcclusionCuller` |
| Vertex inputs | `Vertex::GetAttributeDescriptions`, plus the flag `m_HasVertexInput` |
| Number of color outputs | Five blend states in `OffscreenSubpass::CreateGraphicsPipeline` |
| Specialization constant ids | `SetFragmentConstant(0, ...)` |
| Which stages go together | Pairs of `Shader::Create` calls in `VulkanApp::BuildRenderPipelines` |

Two other problems, found by reading the code:

- The checks in `Shader.cpp` are `assert`s, so a Release build does not have them.
- When a `.spv` file is missing, `Shader` logs an error and then parses the empty data, which reads a null
  pointer. The "its compute shaders did not load" fallback in `OcclusionCuller` is therefore never reached.

## What a test of SPIRV-Cross showed

A small program ran `spirv_cross::Compiler` on the 14 compiled engine shaders:

- It gives all the data in the table above: names, offsets, array strides, specialization constants.
- Its offsets agree with the C++ structs that the passes use today.
- It needs only the library `spirv-cross-core`. Graphics can drop `-cpp` and `-reflect`.

It also showed four things that the design must handle:

1. **Block names repeat.** `UBO` is a different struct in three programs, so generated types need one
   namespace for each program.
2. **Some blocks have no variable name** (`Slots` in `cull.comp`). The binding then takes the block name.
3. **Block sizes are not rounded up.** The `UBO` of `deferred.frag` is 152 bytes; std140 buffers need 160.
4. **Vertex formats are not in the shader.** `ui.vert` reads a `vec4` color, but ImGui stores it as four
   bytes. Only C++ knows the format of the data in memory.

## Design

### Generate at build time

| Option | Result |
|--------|--------|
| **Generate C++ at build time** (chosen) | Types and names in C++, errors at compile time, no reflection cost or SPIRV-Cross code in a shipped game |
| Reflect when the game loads | Removes the layout code, but the structs stay hand-written and bindings are looked up by name, so mistakes appear at run time |
| One header that GLSL and C++ both include | No tool, but it shares only structs: bindings and layouts stay hand-written, and it needs macros for the types |
| A different shader language (Slang) | A new dependency, and every shader must be ported |

### Parts

```text
mrt.vert, mrt.frag --glslangValidator--> .spv --FlingShaderGen--> Shaders/Deferred/mrt.h      (C++)
                                                              \-> Shaders/Deferred/mrt.program (load check)
```

| Part | Where | What it does |
|------|-------|--------------|
| `ShaderReflect` library | `FlingEngine/ShaderReflect/` | SPIR-V to a plain `ProgramInterface` struct. The only code that includes SPIRV-Cross. No Vulkan device |
| `FlingShaderGen` tool | `Tools/ShaderGen/` | Merges the stages of a program, checks them, and writes the header and the `.program` file |
| `ShaderProgram` | `Graphics/src/` | Loads the modules; owns the set layout, the pipeline layout and the push constant ranges |

**A program is the shaders with one path and stem.** `Deferred/mrt.vert` and `Deferred/mrt.frag` make the
program `Deferred/mrt`; a `.comp` file is a program by itself. All engine shaders already have such names, so
`fling_add_shaders` keeps its arguments. Add a `PROGRAM` option when two programs must share a stage.

### The generated header

For `Deferred/deferred`, shortened:

```cpp
// Generated by FlingShaderGen from Deferred/deferred.vert and Deferred/deferred.frag. Do not edit.
namespace Fling::Shaders::Deferred::deferred
{
    struct UBO
    {
        glm::mat4 projection;
        glm::mat4 modelview;
        glm::vec4 camPos;
        float gamma;
        float exposure;
        float _pad0[2];
    };
    static_assert(offsetof(UBO, exposure) == 148 && sizeof(UBO) == 160);

    /** Everything the program reads. A field that is not set is a compile error */
    struct Bindings
    {
        SampledRef samplerposition;       // binding 1
        // ... bindings 2 to 5
        UniformRef<LightingData> lights;  // binding 6
        UniformRef<UBO> ubo;              // binding 7
    };

    /** Specialization constants, with the defaults of the shader */
    struct Constants
    {
        bool CPU_DRIVER = false;
    };

    extern const ProgramDesc Desc;  // stages, bindings, push constants, inputs, outputs, interface hash
}
```

### Use in a pass

```cpp
namespace Lit = Shaders::Deferred::deferred;

m_Program = ShaderProgram::Create(Lit::Desc, m_Device);
m_Pipeline = m_Program->CreatePipeline(State, RenderPass, Lit::Constants{.CPU_DRIVER = bCpuDriver});

Lit::Bindings B{.samplerposition = Position, /* ... */ .lights = *LightBuffer, .ubo = *CameraBuffer};
m_Program->Write(Set, B);                      // replaces about 45 lines in CreateDescriptorSets
m_Program->Push(Cmd, PushData);                // stages and size come from the program
```

- The `Ref` types have no default constructor. GCC, Clang and MinGW reject a missing field and a buffer in a
  texture field. MSVC must be checked in phase 1.
- `UniformRef<T>` accepts a `TypedBuffer<T>`, a thin wrapper of `Buffer`. The size of the buffer then comes
  from the generated struct as well.
- A `SampledRef` holds a sampler, a view and a layout, so it also covers the depth image, which has a
  different layout from the other levels in `OcclusionCuller`.
- `Write` can also change one binding, for `OffscreenSubpass` when its world matrix buffer grows.
- `ProgramDesc::PoolSizes(SetCount)` gives the descriptor pool sizes.

### Two kinds of program

| | Generated | Runtime |
|---|-----------|---------|
| For | Engine passes: lighting, culling, ImGui | Material shaders |
| `ProgramDesc` comes from | The generated header | `ShaderReflect` in development, the packaged file in a shipped game |
| Values are set | With typed `Bindings` | By name, at the offset that the reflection gives |
| A mistake is | A compile error | A logged error, and the fallback material |

`ShaderProgram` must not know which kind it has. `ProgramDesc` is therefore plain data that can also be built
and owned at run time, with no templates and no pointers that must be static. Phase 2 builds it this way.

### Struct rules

- The tool adds padding, and checks each offset and the size with `static_assert`.
- It accepts a member only when the C++ type has the same stride as the shader. A `mat3` or a `float[4]` in a
  std140 block does not; a `bool` has no fixed size. These are a build error that names the shader, the
  block and the member, and says what to use.
- An array with no size (`Slot slots[]`) gives the element type and `StorageRef<Slot>`.
- `DirectionalLight` and `PointLight` stay hand-written: they are public ECS components, and public Graphics
  headers do not show Vulkan. `GeometrySubpass.cpp` checks them against the generated structs, so the
  `memcpy` stays safe. `OcclusionSlot` keeps its flags and gets the same check.

### Vertex input

The C++ vertex type states its formats once, and the program selects what it needs by location:

- `Vertex` and `ImDrawVert` each have a table of location, format and offset.
- A program with no inputs gets no vertex state. This removes `m_HasVertexInput`.
- An input that has no entry in the table is an error when the pipeline is made.

### Checks

| When | Check |
|------|-------|
| Shader build | Stages agree on each shared binding; vertex outputs match fragment inputs; struct rules; engine programs use only set 0 (phase 6 adds set 1 for materials) |
| C++ build | Offsets and sizes; every binding set, with the correct kind |
| Load, in every build | The interface hash and file hashes in `.program` match the header and the `.spv` files. This finds an old `Shaders` folder in a packaged game. A failure is an error that names the file, never a crash |

### Build details

- The interface hash does not cover shader code, and the tool writes a header only when its text changes. A
  change inside `main()` therefore does not recompile any C++.
- Headers go to `build/GeneratedShaders/`, private to the target, and are not committed.
- The tool runs on the build machine. A cross build uses `CMAKE_CROSSCOMPILING_EMULATOR` (Wine, for our
  MinGW check), or a tool given with `FLING_SHADER_GEN`.
- Output must be the same on every machine: sort by set, binding and location, never by SPIR-V id. The probe
  showed that SPIRV-Cross returns resources in no useful order.
- Names come from the SPIR-V debug names. Strip or optimize a `.spv` only after the tool has read it.

## Phases

Each phase can merge alone. The reference is a set of lavapipe screenshots of the start level and
`Levels/PhysicsTest.json`, taken before phase 1: phases 2 to 4 must give the same pixels.

### Phase 1: reflection library and generator

- `ShaderReflect`, `FlingShaderGen`, and the new step in `fling_add_shaders`.
- Headers for all engine shaders. The passes only compare their own structs with them.
- Fix the crash on a missing `.spv` file.

Done when: CI builds the headers on every platform, and a changed member in a GLSL block breaks the C++ build.

### Phase 2: `ShaderProgram`, with the compute passes

- `ProgramDesc` as plain data, so that phase 6 can build one at run time.
- `ShaderProgram`, the `Ref` types, `TypedBuffer`, push constants, pool sizes, the load check.
- Move `OcclusionCuller`. It is first because it has the most hand-written layout code, and because a
  picture with occlusion culling on must equal the picture with it off. `OcclusionCullingTests` test only the CPU
  copy of its math, so they do not check this change.

Done when: `OcclusionCuller` has no `VkDescriptorSetLayoutBinding` and no `VkWriteDescriptorSet`, and a test
builds the same `ProgramDesc` with `ShaderReflect` as the generated one.

### Phase 3: the graphics passes

- Move `SkyboxSubpass`, `GeometrySubpass`, `OffscreenSubpass`, then `ImGuiSubpass`.
- `Subpass` takes a `ShaderProgram`, not two shaders. `VulkanApp` names programs, not `.spv` files.
- Vertex tables. Blend states default to the number of color outputs.
- Delete the hand-written structs, the parser in `Shader.cpp`, `DescriptorInfo`, `UboVS` (nothing uses it)
  and the SPIRV-Cross includes in `Shader.h`.

Done when: no pass writes a binding number, and Graphics does not link SPIRV-Cross. (From phase 5, development
builds link it again through `ShaderReflect`. Shipping builds never do.)

### Phase 4: pipeline state

- One `PipelineState` value (cull, depth, blend, topology) replaces the public `Vk...CreateInfo` members of
  `GraphicsPipeline`, which passes change today between the constructor and `CreateGraphicsPipeline`.
- `ImGuiSubpass` uses the same path and drops its own pipeline code.

### Phase 5: shader reload (development builds)

- Compile a changed shader in the running game and reflect it with `ShaderReflect`. If the interface hash is
  the same, make the pipeline again and retire the old one with `RetireList`. If not, report that C++ must be
  rebuilt.
- This is the shader part of "Hot reload" in [`live-iteration.md`](live-iteration.md). Shipping builds do not have it.

Done when: a change to the body of `deferred.frag` shows in a running game, and a shader with an error keeps
the last version that worked.

### Phase 6: material shaders at run time

An author writes one function, not a whole G-buffer shader. The engine puts it into its own template, so a
change to the G-buffer does not break materials. Proposed form of `Assets/Materials/Rust.surface`:

```glsl
layout(set = 1, binding = 0) uniform Params
{
    vec4 rustColor;
    float amount;
};
layout(set = 1, binding = 1) uniform sampler2D baseMap;

void Surface(in SurfaceInput i, inout SurfaceOutput o)
{
    o.Albedo = mix(texture(baseMap, i.UV).rgb, rustColor.rgb, amount);
    o.Roughness = mix(0.4, 0.9, amount);
}
```

`Rust.mat` names the surface and gives the values. Many `.mat` files can share one surface:

```json
{
  "surface": "Materials/Rust.surface",
  "params": { "rustColor": [0.5, 0.2, 0.1, 1.0], "amount": 0.7 },
  "textures": { "baseMap": "Textures/Metal.png" }
}
```

- **Template.** `mrt.frag` splits into the engine part and a default `Surface` with the four PBR textures of
  today. A `.mat` file with no `surface` uses the default, so existing materials do not change.
- **Sets.** Set 0 holds the engine data of the object (matrices, camera). Set 1 holds the material's values and textures,
  and is shared by all meshes with that material. Every surface has the same set 0 layout.
- **Values by name.** `Material::SetParam` and `SetTexture`. A value change writes a buffer and compiles nothing.
  The frame rules apply ([`Docs/frame-pipelining.md`](../Docs/frame-pipelining.md)): never write data that the
  GPU can still read. An unknown name or a wrong type is a logged error that names the file.
- **Draw order.** `OffscreenSubpass` binds one pipeline for all meshes today. It must group its draws by surface, in a
  stable order, and record again when a mesh changes its surface. Both occlusion draws use the same groups.
- **Live update.** Saving a `.surface` file compiles it off the main thread and swaps the pipeline between frames.
  Because values are set by name, its parameters may change too: names that still exist keep their values.
- **Errors.** A new surface that does not compile uses a clear fallback material. One that worked before keeps its last
  version. Errors give the line in the `.surface` file, not in the template (`#line`).
- **Compiler.** Development builds run `glslangValidator` as a separate process, as the build does. There is no new
  dependency, but the machine needs the Vulkan SDK or `glslang-tools`.
- **Shipping.** The build compiles and reflects every surface and packages the `.spv` with its `ProgramDesc`. A
  shipped game can change values, but cannot compile a new surface.
- **Determinism.** A file change arrives at an unpredictable time, so live update is off in `--unattended` runs. Those
  runs also wait for every surface to compile before the first frame, so a screenshot never shows the fallback.

Limits: the G-buffer has only position, normal, albedo, metal, roughness and emissive light, and it is opaque. A
surface cannot be transparent until the renderer can (item 9 in [`live-iteration.md`](live-iteration.md)).

#### Surfaces that move vertices

A surface can have a second, optional function, for wind, ripples and wobble. The `.surface` file declares the
farthest that it moves a vertex, in world units:

```glsl
#pragma fling max_offset 2.0

void Vertex(in VertexInput i, inout VertexOutput o)
{
    o.WorldOffset.x += sin(i.Time * 3.0 + i.WorldPos.y) * amount;
}
```

- **Bounds.** Culling uses the box of the mesh that did not move, so without a change it would hide parts that can be
  seen. The engine grows the world box by `max_offset` on each side, in every test: the frustum test on the CPU
  (`MeshCuller`), and the frustum and occlusion tests in `cull.comp` and their CPU copy (`OcclusionTest.cpp`). The
  world box is grown, not the local one, so the scale of the object does not change the limit.
- **Limit.** The template clamps the length of `WorldOffset` to `max_offset`, so a surface cannot leave its box.
- **Cost.** A surface with no `Vertex` keeps its tight box. A large `max_offset` culls less.
- **Normals.** The template cannot find the new normal. `Vertex` sets `o.Normal` when the light must follow the shape.
- **Time.** `i.Time` comes from the tick and the blend point of the frame, never from the wall clock, so
  a screenshot at one blend point is always the same.
- **Two draws.** Both occlusion draws use the same program and the same time, so their depths agree.
- **Visual only.** Physics uses the shape that did not move.

Do phase 6 in four steps that can merge alone:

1. The template and set 1 with the default surface: the same pixels as before. The vertex template has an empty
   `Vertex` from the start.
2. Surfaces compiled by the build.
3. Live compile.
4. `Vertex` functions and the larger bounds.

Done when: in a running game, a new `.surface` and `.mat` file appear on a mesh with no C++ build and no restart;
the same files work in a shipping build; and existing materials give the same pixels as before.

When phase 3 is done, move the rules to `Skills/` (how to add a shader and a program) and update
`Skills/building.md`.

## Tests

- `ShaderReflectTests`, with no GPU: small shaders for each struct rule, each error, unnamed blocks, storage buffers
  in SPIR-V 1.0 and 1.3 form, and stages that do not agree.
- The generated text of one test program is compared with a committed file, on every platform.
- Load check: a missing, changed or old `.spv` gives an error and no crash.
- Phase 6: values set by name land at the correct offsets, including after a parameter is added or moved; a surface
  with an error gives the fallback and no crash; a screenshot of two surfaces on several meshes.
- Phase 6, step 4: a mesh whose own box is out of view or hidden, but whose moved part can be seen, is drawn. The
  picture is the same with frustum and occlusion culling on and off, and an offset over the limit is clamped.
- The screenshots above, and a run with `VK_LAYER_KHRONOS_validation` that reports no new messages.

## Risks

- **Other branches.** `feature/debug-draw` has no commits yet. If it adds a pass with hand-written bindings,
  merge it before phase 3 and move that pass too.
- **Build order.** Graphics now compiles after the generator and SPIRV-Cross core are built. A clean build has a longer
  chain, but SPIRV-Cross is already built today.
- **Names become C++ API.** `ubo`, `u` and `samplerposition` are poor field names. Renaming them in GLSL is safe,
  because nothing looks them up by text.
- **Recorded command buffers.** `OffscreenSubpass` keeps its command buffers between frames. Phase 5 must make it
  record again when its pipeline changes.
- **Number of pipelines.** Each surface is one more pipeline, and making one can cause a hitch. Make them when
  the level loads. Do not add options that multiply the number of variants.

## Open questions

Decided while this was built:

1. `PBRDefault` and `CubeMapReflections` stay, with generated headers. No code loads them. (Deleted later, when the
   forward pass came: [`Docs/rendering.md`](../Docs/rendering.md).)
2. `DebugSubpass` is deleted. Nothing made one, and `feature/debug-draw` deletes it too.
3. `ShaderProgram` stays private to Graphics. Surfaces are the way for a game to add shaders, so `Material.h` is now a
   public header. A public interface for passes waits for a game that needs one.

The questions as they were:

1. `PBRDefault` and `CubeMapReflections` are compiled but no code loads them. Delete them, or keep them for a forward
   pass? The plan generates headers for them until that is decided.
2. `DebugSubpass` is not used and its shaders are not in the repository. Delete it when `feature/debug-draw` lands?
3. Should game projects be able to define their own passes? (Phase 6 already gives them their own materials.) Then `ShaderProgram` needs a public interface with
   no Vulkan types. The plan keeps it private to Graphics.
