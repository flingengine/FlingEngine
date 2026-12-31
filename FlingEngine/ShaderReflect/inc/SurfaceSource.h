#pragma once

#include "FlingIntegers.h"
#include "ShaderReflectAPI.h"
#include "Strings/String.h"

namespace Fling
{
    /**
     * The two shaders that a .surface file makes, as text. A .surface file has only the author's functions: Surface,
     * which gives the color and the shape of a pixel, and an optional Vertex, which moves a vertex. The engine puts
     * them into its templates (Assets/Shaders/Surface/), which do the rest of the G-buffer pass.
     *
     * The build and a running game use the same function, so both compile the same text. See Skills/shaders.md.
     */
    struct SHADERREFLECT_API SurfaceSource
    {
        /** The line of a template that the text of the surface replaces */
        static constexpr const char* Marker = "#pragma fling surface";

        /** The end of the name of every surface */
        static constexpr const char* Extension = ".surface";

        String VertexText;
        String FragmentText;

        /** True if the surface has a Vertex function */
        bool HasVertex = false;

        /** #pragma fling max_offset: the farthest that Vertex moves a vertex, in world units */
        float MaxOffset = 0.0f;

        /**
         * True if the surface can give light by itself: its text, without the comments, has the word Emissive, or
         * includes a file, which can have it. The renderer makes no glow for a scene where no surface can.
         */
        bool HasEmissive = false;

        /** #pragma fling transparent: FragmentText is from the forward template */
        bool IsTransparent = false;

        /** #pragma fling alpha_cutoff: pixels with a smaller Alpha are holes. Less than 0: there are none */
        float AlphaCutoff = -1.0f;

        /**
         * A hash of both texts, which .program files keep (ProgramFile::SourceHash). It changes with the surface and
         * with the templates, but not with a file that they include.
         */
        uint64 Hash() const;

        /**
         * Put a surface into the templates. The compiler then reports an error with the name and the line of the
         * .surface file (#line).
         *
         * @param t_File  The name for messages, for example "Materials/Rust.surface"
         * @return False, with the reason in t_OutError, when the text has no Surface function or a wrong #pragma
         */
        static bool Assemble(StringView t_File,
                             StringView t_Text,
                             StringView t_VertexTemplate,
                             StringView t_FragmentTemplate,
                             SurfaceSource& t_Out,
                             String& t_OutError,
                             StringView t_ForwardTemplate = {});

        /**
         * Read a surface and the templates, and put them together.
         *
         * @param t_Path         The .surface file
         * @param t_TemplateDir  The folder of Surface.vert and Surface.frag
         * @param t_File         The name for messages
         */
        static bool
        Load(StringView t_Path, StringView t_TemplateDir, StringView t_File, SurfaceSource& t_Out, String& t_OutError);
    };
} // namespace Fling
