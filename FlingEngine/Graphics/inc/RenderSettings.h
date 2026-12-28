#pragma once

#include "FlingMath.h"
#include "FlingTypes.h"
#include "GraphicsAPI.h"
#include "Strings/String.h"

namespace Fling
{
    /**
     * How the renderer lights and filters a frame. The [Graphics] section of EngineConf.ini gives the values, and
     * --graphics overrides them for one run. See Docs/rendering.md.
     */
    struct RenderSettings
    {
        bool Shadows = true;
        /** The size of each cascade of the sun shadow, in texels */
        uint32 ShadowResolution = 2048;
        /** How far from the camera the sun casts shadows, in world units */
        float ShadowDistance = 60.0f;
        /** How many point lights can cast shadows in one frame (0 to MaxPointShadows) */
        uint32 PointShadows = 4;
        uint32 PointShadowResolution = 512;
        /** Smooth the edges (FXAA) */
        bool Fxaa = true;
        /** Each pixel reads only the lights of its cluster. Off: every light. The picture is the same */
        bool LightCulling = true;
        /** Scales the light that comes from all around */
        float AmbientStrength = 1.0f;
        /** The light from all around, in linear color, for a level with no skybox */
        glm::vec3 AmbientColor{0.15f, 0.17f, 0.2f};

        static constexpr uint32 MaxPointShadows = 4;

        /**
         * Set one value from text, as in EngineConf.ini: "off", "2048", "0.2 0.2 0.3". The values are kept in their
         * limits.
         *
         * @return False, and no change, when the key is not known or the value is not of its type
         */
        GRAPHICS_API bool Set(StringView t_Key, StringView t_Value);

        /**
         * Set values from a list such as "Shadows=off,Fxaa=off".
         *
         * @return False, with the bad item in t_OutError, when an item is wrong. The items before it are set
         */
        GRAPHICS_API bool Apply(StringView t_List, String& t_OutError);

        /** The defaults with the values of the [Graphics] section */
        static RenderSettings FromConfig();
    };
} // namespace Fling
