# Shadows

Meshes block the light of the sun and of point lights. Turn them off with `--shadows off`, `[Graphics] Shadows=off`
in `Config/EngineConf.ini`, or the Shadows box in the GPU Options window.

## Who casts

| Field | Default | Meaning |
| --- | --- | --- |
| `MeshRenderer.castShadows` | on | The mesh throws shadows |
| `DirectionalLight.castShadows` | on | Only the first directional light with this on has shadows |
| `PointLight.castShadows` | off | At most 4 point lights have shadows in one frame |

When more than 4 point lights ask, the ones that light the view most win (`ShadowMath::ChoosePointShadows`). The
lights of emissive meshes never cast.

## How it works

- The sun has 3 cascades of 2048 x 2048, out to 60 units from the camera. Each one moves in whole texels, so the
  edges of shadows do not crawl when the camera moves.
- A point light has 6 faces of 512 x 512.
- `OffscreenSubpass` chooses the lights and records the maps into a command buffer of their own, after the G-buffer
  pass (that pass makes the matrices of the meshes that the GPU blends).
- A shadow map is drawn with the vertex shader of each surface, so a surface that moves its vertices throws the
  shadow of the moved shape.
- `Deferred/Shadows.h` reads the maps with a 3 x 3 filter.

The sizes are constants at the top of `OffscreenSubpass.cpp`.

## Cost

Each view draws the casters in it again. On a GPU the pass is the `Shadows` group in a profile capture. On a
software driver such as llvmpipe it is slow: a level with many meshes can take about twice as long to draw.

## Tests

`FlingTests/Graphics/ShadowTests.cpp` tests where the cameras are. `Sandbox/Tests/CheckShadows.cmake` renders
with shadows on and off, in every exec mode, and with culling on and off.
