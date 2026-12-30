#include "FlingPaths.h"
#include "Logger.h"
#include "LogicalDevice.h"
#include "ShaderReloader.h"
#include "SurfaceLibrary.h"
#include "Vertex.h"

#include <cassert>

namespace Fling
{
    namespace
    {
        constexpr StringView FallbackName = "Materials/Fallback.surface";
    }

    SurfaceLibrary::SurfaceLibrary(std::shared_ptr<ShaderProgram> t_Default,
                                   const LogicalDevice* t_Device,
                                   ShaderReloader* t_Reloader)
        : m_Default(std::move(t_Default)), m_Device(t_Device), m_Reloader(t_Reloader)
    {
    }

    void SurfaceLibrary::SetRenderPasses(const VkRenderPass t_GBuffer, const VkRenderPass t_Shadow)
    {
        m_RenderPass = t_GBuffer;
        m_ShadowRenderPass = t_Shadow;
        for (auto& [Name, Each] : m_Surfaces)
        {
            String Error;
            if (!Each.Pipeline->Build(t_GBuffer, Error) || !Each.ShadowPipeline->Build(t_Shadow, Error))
            {
                F_LOG_ERROR("Cannot make the pipeline of {} again: {}", Name, Error);
                F_LOG_FATAL("Failed to create a graphics pipeline");
            }
            ++Each.Version;
        }
    }

    const Surface* SurfaceLibrary::Get(const StringView t_Name)
    {
        assert(m_RenderPass != VK_NULL_HANDLE);
        if (const auto Found = m_Surfaces.find(t_Name); Found != m_Surfaces.end())
        {
            return &Found->second;
        }
        Surface& Out = m_Surfaces.try_emplace(String(t_Name)).first->second;
        Out.Name = t_Name;

        // Watch first: a change while the files load is then seen
        CompiledProgram Program;
        String Error;
        bool bWait = false;
#if WITH_SHADER_RELOAD
        if (m_Reloader != nullptr)
        {
            m_Reloader->WatchSurface(t_Name);
        }
        const ProgramCompiler& Compiler = ShaderReloader::Compiler();
        SurfaceSource Source;
        String SourceError;
        const bool bHasSource = Compiler.LoadSurface(t_Name, Source, SourceError);
        const bool bBuilt = Load(t_Name, Program, Error);
        if (bHasSource && (!bBuilt || Program.File.SourceHash != Source.Hash()))
        {
            if (m_Reloader != nullptr)
            {
                m_Reloader->CompileNow(t_Name);
                bWait = !bBuilt;
            }
            else
            {
                F_LOG_TRACE("Compiling {}: the build did not, or it has changed since", t_Name);
                CompiledProgram Newer;
                if (Compiler.CompileSurface(t_Name, Newer, Error))
                {
                    Program = std::move(Newer);
                }
                else if (bBuilt)
                {
                    F_LOG_ERROR("{} does not compile, so the version of the last build is used:\n{}", t_Name, Error);
                    Error.clear();
                }
            }
        }
        else if (!bHasSource && !bBuilt)
        {
            Error = SourceError;
        }
#else
        Load(t_Name, Program, Error);
#endif
        if (bWait || Program.Codes.empty() || !Use(Out, Program, Error))
        {
            if (!bWait)
            {
                F_LOG_ERROR("Cannot use {}: its meshes show the fallback surface.\n{}", t_Name, Error);
            }
            UseFallback(Out);
        }
        return &Out;
    }

    bool SurfaceLibrary::Load(const StringView t_Name, CompiledProgram& t_Out, String& t_OutError) const
    {
        const bool bLoaded = ShaderProgram::LoadFiles(
            FlingPaths::CompiledShaderDir(), t_Name, nullptr, t_Out.File, t_Out.Codes, t_OutError);
        if (!bLoaded)
        {
            t_Out = CompiledProgram{};
        }
        return bLoaded;
    }

    void SurfaceLibrary::UseFallback(Surface& t_Surface)
    {
        if (t_Surface.Name == FallbackName || t_Surface.Name == m_Default->GetDesc().Name)
        {
            // These come with the engine, and nothing can stand in for them
            F_LOG_FATAL("A surface of the engine does not load: see the error above");
        }
        const Surface* Fallback = Get(FallbackName);
        t_Surface.Program = Fallback->Program;
        t_Surface.Pipeline = Fallback->Pipeline;
        t_Surface.ShadowPipeline = Fallback->ShadowPipeline;
        t_Surface.MaxOffset = Fallback->MaxOffset;
        t_Surface.HasEmissive = Fallback->HasEmissive;
        t_Surface.IsFallback = true;
        ++t_Surface.Version;
    }

    bool SurfaceLibrary::Use(Surface& t_Surface, const CompiledProgram& t_Program, String& t_OutError)
    {
        const ProgramDesc& Desc = t_Program.File.Desc;
        if (!CheckInterface(m_Default->GetDesc(), Desc, t_OutError))
        {
            return false;
        }
        std::shared_ptr<ShaderProgram> Program = ShaderProgram::Create(Desc, t_Program.Codes, m_Device, t_OutError);
        if (!Program)
        {
            return false;
        }
        const PipelineState State = {.Vertices = &Vertex::Layout()};
        auto Pipeline = std::make_shared<GraphicsPipeline>(Program, State, m_Device->GetVkDevice());
        if (!Pipeline->Build(m_RenderPass, t_OutError))
        {
            return false;
        }
        // Both faces cast, and the bias keeps a lit surface from shadowing itself
        const PipelineState ShadowState = {.Cull = VK_CULL_MODE_NONE,
                                           .FragmentStage = false,
                                           .DepthOnly = true,
                                           .DepthBiasConstant = 1.25f,
                                           .DepthBiasSlope = 1.75f,
                                           .Vertices = &Vertex::Layout()};
        auto ShadowPipeline = std::make_shared<GraphicsPipeline>(Program, ShadowState, m_Device->GetVkDevice());
        if (!ShadowPipeline->Build(m_ShadowRenderPass, t_OutError))
        {
            return false;
        }
        if (t_Surface.Pipeline)
        {
            m_Retired.Add(std::move(t_Surface.Pipeline));
            m_Retired.Add(std::move(t_Surface.ShadowPipeline));
        }
        t_Surface.Program = std::move(Program);
        t_Surface.Pipeline = std::move(Pipeline);
        t_Surface.ShadowPipeline = std::move(ShadowPipeline);
        t_Surface.MaxOffset = t_Program.File.MaxOffset;
        t_Surface.HasEmissive = t_Program.File.HasEmissive;
        t_Surface.IsFallback = false;
        ++t_Surface.Version;
        return true;
    }

    bool SurfaceLibrary::Replace(const CompiledProgram& t_Program, String& t_OutError)
    {
        const auto Found = m_Surfaces.find(t_Program.File.Desc.Name);
        if (Found == m_Surfaces.end())
        {
            return true;
        }
        if (!Use(Found->second, t_Program, t_OutError))
        {
            return false;
        }
        if (Found->first == FallbackName)
        {
            // The surfaces that show it take the new one
            for (auto& [Name, Each] : m_Surfaces)
            {
                if (Each.IsFallback)
                {
                    m_Retired.Add(std::move(Each.Pipeline));
                    m_Retired.Add(std::move(Each.ShadowPipeline));
                    UseFallback(Each);
                }
            }
        }
        return true;
    }

    void SurfaceLibrary::ReleaseRetired()
    {
        m_Retired.Release([](std::shared_ptr<GraphicsPipeline>& t_Pipeline) { t_Pipeline.reset(); });
    }

    bool SurfaceLibrary::CheckInterface(const ProgramDesc& t_Default, const ProgramDesc& t_Surface, String& t_OutError)
    {
        const std::vector<ShaderBinding> Engine = t_Default.BindingsOf(0);
        bool bSame = t_Surface.BindingsOf(0) == Engine;
        for (const ShaderBinding& Each : Engine)
        {
            const ShaderStruct* Want = t_Default.FindStruct(Each.StructName);
            const ShaderStruct* Have = t_Surface.FindStruct(Each.StructName);
            bSame = bSame && (Want == nullptr) == (Have == nullptr) && (Want == nullptr || *Want == *Have);
        }
        if (!bSame || t_Surface.Outputs != t_Default.Outputs || t_Surface.Push.Size != t_Default.Push.Size)
        {
            t_OutError = t_Surface.Name + " does not have the engine data (set 0) or the G-buffer outputs that this "
                                          "program was built with. When a template in Assets/Shaders/Surface has "
                                          "changed, build the C++ code again";
            return false;
        }
        return true;
    }
} // namespace Fling
