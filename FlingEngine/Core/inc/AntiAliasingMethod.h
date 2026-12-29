#pragma once

#include "FlingTypes.h"
#include "Strings/String.h"

namespace Fling
{
    /**
     * How the renderer softens the edges of the scene ([Graphics] AntiAliasing, --anti-aliasing and the editor's GPU
     * Options window). Presentation only: the simulation never reads it.
     */
    enum class AntiAliasingMethod : uint8
    {
        /** No pass: the pixels are those of the lit picture. */
        Off,

        /** FXAA that follows each edge to its ends. */
        Fxaa,

        /** A cheaper FXAA that looks only next to the pixel. It softens textures and thin details more. */
        FxaaFast,
    };

    /** "off", "fxaa" or "fxaa-fast". */
    constexpr const char* AntiAliasingMethodName(const AntiAliasingMethod t_Method)
    {
        switch (t_Method)
        {
        case AntiAliasingMethod::Fxaa:
            return "fxaa";
        case AntiAliasingMethod::FxaaFast:
            return "fxaa-fast";
        case AntiAliasingMethod::Off:
        default:
            return "off";
        }
    }

    /**
     * Read "off", "fxaa", "fxaa-fast", or "on", which is "fxaa". Returns false, and t_Out unchanged, for any other
     * text.
     */
    inline bool ParseAntiAliasingMethod(const StringView t_Text, AntiAliasingMethod& t_Out)
    {
        if (t_Text == "on")
        {
            t_Out = AntiAliasingMethod::Fxaa;
            return true;
        }
        for (const AntiAliasingMethod Method :
             {AntiAliasingMethod::Off, AntiAliasingMethod::Fxaa, AntiAliasingMethod::FxaaFast})
        {
            if (t_Text == AntiAliasingMethodName(Method))
            {
                t_Out = Method;
                return true;
            }
        }
        return false;
    }
} // namespace Fling
