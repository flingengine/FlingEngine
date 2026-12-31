#include "ShaderReloader.h"

#if WITH_SHADER_RELOAD

#include "FlingPaths.h"
#include "Strings/Hash.h"

#include <algorithm>
#include <filesystem>
#include <utility>

namespace Fling
{
    const ProgramCompiler& ShaderReloader::Compiler()
    {
        static const ProgramCompiler Value(
            FLING_GLSLANG_VALIDATOR, FLING_SHADER_SOURCE_DIR, FlingPaths::EngineAssetsDir());
        return Value;
    }

    ShaderReloader::ShaderReloader(const ProgramCompiler& t_Compiler, const std::chrono::milliseconds t_Period)
        : m_Compiler(t_Compiler), m_Period(t_Period)
    {
        // Null when the thread cannot start: files are then not watched, which only costs a restart
        m_Thread =
            Thread::Create({.Name = "Shader Reload", .Priority = ThreadPriority::BelowNormal}, [this] { Run(); });
    }

    ShaderReloader::~ShaderReloader()
    {
        m_Stop.store(true);
        m_Wake.Signal();
        if (m_Thread)
        {
            m_Thread->Join();
        }
    }

    void ShaderReloader::Watch(Item t_Item)
    {
        t_Item.Done = t_Item.Seen = StateOf(t_Item);
        ScopedLock Lock(m_Mutex);
        const bool bKnown = std::ranges::any_of(
            m_Items, [&](const Item& I) { return I.Type == t_Item.Type && I.Desc.Name == t_Item.Desc.Name; });
        if (!bKnown)
        {
            m_Items.push_back(std::move(t_Item));
        }
    }

    void ShaderReloader::WatchProgram(const ProgramDesc& t_Desc)
    {
        Item Out;
        Out.Type = Kind::Program;
        Out.Desc = t_Desc;
        for (const ShaderStageFile& Stage : t_Desc.Stages)
        {
            Out.Sources.push_back(m_Compiler.SourceOf(Stage));
        }
        Out.HeaderDirs = {m_Compiler.GetShaderDir()};
        Watch(std::move(Out));
    }

    void ShaderReloader::WatchSurface(const StringView t_Name)
    {
        Item Out;
        Out.Type = Kind::Surface;
        Out.Desc.Name = t_Name;
        const String Path = m_Compiler.SurfacePath(t_Name);
        Out.Sources = {Path,
                       m_Compiler.GetShaderDir() + "/Surface/Surface.vert",
                       m_Compiler.GetShaderDir() + "/Surface/Surface.frag",
                       m_Compiler.GetShaderDir() + "/Surface/Forward.frag"};
        Out.HeaderDirs = {m_Compiler.GetShaderDir(), Path.substr(0, Path.rfind('/'))};
        Watch(std::move(Out));
    }

    void ShaderReloader::WatchFile(const StringView t_Name)
    {
        Item Out;
        Out.Desc.Name = t_Name;
        Out.Sources = {m_Compiler.GetAssetDir() + "/" + String(t_Name)};
        Watch(std::move(Out));
    }

    void ShaderReloader::CompileNow(const StringView t_Name)
    {
        {
            ScopedLock Lock(m_Mutex);
            for (Item& Each : m_Items)
            {
                Each.Forced = Each.Forced || (Each.Type == Kind::Surface && Each.Desc.Name == t_Name);
            }
        }
        m_Wake.Signal();
    }

    ShaderReloader::Changes ShaderReloader::Take()
    {
        Changes Out;
        if (m_HasChanges.load(std::memory_order_acquire))
        {
            ScopedLock Lock(m_Mutex);
            std::swap(Out, m_Changes);
            m_HasChanges.store(false, std::memory_order_relaxed);
        }
        return Out;
    }

    uint64 ShaderReloader::StateOf(const Item& t_Item)
    {
        String Text;
        auto Add = [&Text](const std::filesystem::path& t_Path)
        {
            std::error_code TimeError;
            std::error_code SizeError;
            const auto Time = std::filesystem::last_write_time(t_Path, TimeError);
            const auto Size = std::filesystem::file_size(t_Path, SizeError);
            Text += PathToUtf8(t_Path);
            Text += TimeError || SizeError
                        ? " none\n"
                        : " " + std::to_string(Time.time_since_epoch().count()) + " " + std::to_string(Size) + "\n";
        };
        for (const String& Each : t_Item.Sources)
        {
            Add(PathFromUtf8(Each));
        }
        for (const String& Dir : t_Item.HeaderDirs)
        {
            std::vector<std::filesystem::path> Headers;
            std::error_code Error;
            std::filesystem::recursive_directory_iterator It(PathFromUtf8(Dir), Error);
            for (const std::filesystem::recursive_directory_iterator End; !Error && It != End; It.increment(Error))
            {
                const std::filesystem::path Extension = It->path().extension();
                if (Extension == ".h" || Extension == ".glsl")
                {
                    Headers.push_back(It->path());
                }
            }
            // The order of a folder is not fixed
            std::ranges::sort(Headers);
            std::ranges::for_each(Headers, Add);
        }
        return HashText(Text);
    }

    void ShaderReloader::Run()
    {
        while (!m_Stop.load())
        {
            m_Wake.WaitFor(m_Period);
            size_t Count = 0;
            {
                ScopedLock Lock(m_Mutex);
                Count = m_Items.size();
            }
            // Items are only added at the end, so an index stays valid with no lock
            for (size_t i = 0; i < Count && !m_Stop.load(); ++i)
            {
                Item Each;
                {
                    ScopedLock Lock(m_Mutex);
                    Each = m_Items[i];
                    m_Items[i].Forced = false;
                }
                const uint64 State = StateOf(Each);
                // An editor can write a file in more than one step: wait until it is the same for two looks
                const bool bReady = Each.Forced || (State != Each.Done && State == Each.Seen);
                {
                    ScopedLock Lock(m_Mutex);
                    m_Items[i].Seen = State;
                    m_Items[i].Done = bReady ? State : Each.Done;
                }
                if (!bReady)
                {
                    continue;
                }
                Result Out;
                Out.Name = Each.Desc.Name;
                if (Each.Type == Kind::Program)
                {
                    m_Compiler.CompileProgram(Each.Desc, Out.Program, Out.Error);
                }
                else if (Each.Type == Kind::Surface)
                {
                    m_Compiler.CompileSurface(Each.Desc.Name, Out.Program, Out.Error);
                }
                ScopedLock Lock(m_Mutex);
                if (Each.Type == Kind::File)
                {
                    m_Changes.Files.push_back(Each.Desc.Name);
                }
                else
                {
                    m_Changes.Programs.push_back(std::move(Out));
                }
                m_HasChanges.store(true, std::memory_order_release);
            }
        }
    }
} // namespace Fling

#endif
