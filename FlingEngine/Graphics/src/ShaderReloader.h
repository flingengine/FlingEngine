#pragma once

#if WITH_SHADER_RELOAD

#include "ProgramCompiler.h"
#include "ShaderInterface.h"
#include "Strings/String.h"
#include "Threading/Event.h"
#include "Threading/Mutex.h"
#include "Threading/Thread.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <vector>

namespace Fling
{
    /**
     * Watches shader sources, .surface files and .mat files, and compiles the shaders that change on a thread of its
     * own. The renderer takes the results between two frames (VulkanApp). It has no Vulkan calls.
     *
     * Development builds only, and never in an --unattended run: a file change comes at a time that nobody can repeat.
     */
    class ShaderReloader
    {
    public:
        /** A program that compiled, or did not */
        struct Result
        {
            String Name;
            /** What is wrong, with the file and the line. Empty: Program is ready. */
            String Error;
            CompiledProgram Program;
        };

        struct Changes
        {
            std::vector<Result> Programs;
            /** The files of WatchFile that changed */
            std::vector<String> Files;
        };

        /** The compiler for the source folders of this build */
        static const ProgramCompiler& Compiler();

        /** @param t_Period  The time between two looks at the files. A change must be the same for two looks. */
        explicit ShaderReloader(const ProgramCompiler& t_Compiler,
                                std::chrono::milliseconds t_Period = std::chrono::milliseconds(150));

        /** Waits for a compile that runs */
        ~ShaderReloader();

        ShaderReloader(const ShaderReloader&) = delete;
        ShaderReloader& operator=(const ShaderReloader&) = delete;

        /** Compile an engine program when one of its sources, or an included file, changes from now on */
        void WatchProgram(const ProgramDesc& t_Desc);

        /** The same for a surface, or for a change of the templates */
        void WatchSurface(StringView t_Name);

        /** Report a file of the assets folder when it changes from now on */
        void WatchFile(StringView t_Name);

        /** Compile a surface of WatchSurface soon, changed or not */
        void CompileNow(StringView t_Name);

        /** What changed since the last call. Costs one atomic load when nothing did. */
        Changes Take();

    private:
        enum class Kind : uint8
        {
            Program,
            Surface,
            File
        };

        struct Item
        {
            Kind Type = Kind::File;
            ProgramDesc Desc;
            /** The files whose changes count */
            std::vector<String> Sources;
            /** The folders in which every shared header counts (the compiler does not say which ones it read) */
            std::vector<String> HeaderDirs;
            /** The state of the files that is compiled or reported */
            uint64 Done = 0;
            /** The state at the last look */
            uint64 Seen = 0;
            bool Forced = false;
        };

        void Watch(Item t_Item);
        void Run();

        /** A number that changes when a file of the item is written, made or removed */
        static uint64 StateOf(const Item& t_Item);

        const ProgramCompiler m_Compiler;
        const std::chrono::milliseconds m_Period;
        Event m_Wake{EventReset::Auto};
        std::atomic<bool> m_Stop{false};
        std::atomic<bool> m_HasChanges{false};
        Mutex m_Mutex;
        std::vector<Item> m_Items FLING_GUARDED_BY(m_Mutex);
        Changes m_Changes FLING_GUARDED_BY(m_Mutex);
        std::shared_ptr<Thread> m_Thread;
    };
} // namespace Fling

#endif
