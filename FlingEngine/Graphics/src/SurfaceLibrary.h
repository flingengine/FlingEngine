#pragma once

#include "FlingVulkan.h"
#include "FrameSync.h"
#include "GraphicsPipeline.h"
#include "ShaderInterface.h"
#include "ShaderProgram.h"

#include <map>
#include <memory>

namespace Fling
{
    class LogicalDevice;
    class ShaderReloader;

    /** The shader of a material: what a .surface file makes, ready to draw with */
    struct Surface
    {
        /** The path of the .surface file, relative to the assets folder */
        String Name;
        std::shared_ptr<ShaderProgram> Program;
        /** Draws into the G-buffer, or over the lit picture when Transparent */
        std::shared_ptr<GraphicsPipeline> Pipeline;
        /** Draws the depth into a shadow map. Null when Transparent: it casts no shadow */
        std::shared_ptr<GraphicsPipeline> ShadowPipeline;
        /** Lit and blended after the deferred pass (#pragma fling transparent) */
        bool Transparent = false;
        /** How far it can move a vertex, in world units: culling grows the bounds of its meshes by this */
        float MaxOffset = 0.0f;
        /** True if it can give light by itself (SurfaceOutput.Emissive): the frame then needs GlowSubpass */
        bool HasEmissive = false;
        /** Goes up when any of the above changes. Recordings and descriptor sets of an older version are out of date.
         */
        uint32 Version = 1;
        /** True while Program is the one of the fallback surface: this one did not compile, or is still compiling */
        bool IsFallback = false;
    };

    /**
     * Every surface that a material uses, by path. A surface comes from the compiled shader folder. A development build
     * also compiles one that is new, or newer than its compiled files: at once when nothing watches the files
     * (--unattended), so the first frame is complete, and else on the thread of the ShaderReloader, with the fallback
     * surface until it is done.
     *
     * Main (render) thread only.
     */
    class SurfaceLibrary
    {
    public:
        /**
         * @param t_Default   The program of the default surface as the build made it. Its set 0 is the one that every
         *                    surface must have, and the descriptor sets of the meshes are made with it.
         * @param t_Reloader  Null: files that change are not seen
         */
        SurfaceLibrary(std::shared_ptr<ShaderProgram> t_Default,
                       const LogicalDevice* t_Device,
                       ShaderReloader* t_Reloader);

        /** The render passes that the pipelines draw in: the G-buffer, a shadow map and the lit picture */
        struct Passes
        {
            VkRenderPass GBuffer = VK_NULL_HANDLE;
            VkRenderPass Shadow = VK_NULL_HANDLE;
            VkRenderPass Scene = VK_NULL_HANDLE;
        };

        /** Makes every pipeline again */
        void SetRenderPasses(const Passes& t_Passes);

        /** Get a surface, and load it the first time. Never null, and valid as long as this library. */
        const Surface* Get(StringView t_Name);

        /**
         * Use a surface that the ShaderReloader compiled.
         *
         * @return False, with the reason in t_OutError, when it cannot be used. The last version stays.
         */
        bool Replace(const CompiledProgram& t_Program, String& t_OutError);

        /** Destroy the replaced pipelines that no frame uses */
        void ReleaseRetired();

        /**
         * True if a surface has the engine's set 0 and writes the G-buffer as t_Default does (a transparent one: one
         * color). Everything in set 0 must be equal, stages included, so that one descriptor set works with every
         * surface.
         */
        static bool CheckInterface(const ProgramDesc& t_Default,
                                   const ProgramDesc& t_Surface,
                                   String& t_OutError,
                                   bool t_Transparent = false);

    private:
        /** Read a surface from the compiled shader folder, or compile it (a development build). */
        bool Load(StringView t_Name, CompiledProgram& t_Out, String& t_OutError) const;

        bool Use(Surface& t_Surface, const CompiledProgram& t_Program, String& t_OutError);

        /** Keep the pipelines of a surface until no frame uses them */
        void Retire(Surface& t_Surface);

        /** Make a surface look like the fallback surface */
        void UseFallback(Surface& t_Surface);

        std::shared_ptr<ShaderProgram> m_Default;
        const LogicalDevice* m_Device;
        ShaderReloader* m_Reloader;
        Passes m_Passes;
        /** The map never moves its values */
        std::map<String, Surface, std::less<>> m_Surfaces;
        RetireList<std::shared_ptr<GraphicsPipeline>> m_Retired;
    };
} // namespace Fling
