#pragma once

#include "CoreAPI.h"
#include "FlingIntegers.h"
#include "Strings/String.h"

#include <vector>

namespace Fling
{
    /** What a finished process gave */
    struct ProcessResult
    {
        /** False when the process could not start: Output then says why */
        bool Started = false;
        int32 ExitCode = -1;
        /** Its standard output and standard error, in the order they were written */
        String Output;

        bool Succeeded() const { return Started && ExitCode == 0; }
    };

    /**
     * Run a program and wait until it ends. No shell is used, so an argument needs no quotes. No window opens.
     * For development tools (a compiler), never for a shipped game or a frame that must not wait. Any thread.
     *
     * @param t_Program     The path of the program, or a name to look for on PATH
     * @param t_Arguments   The arguments, without the name of the program
     * @param t_WorkingDir  The folder it runs in. Empty: the folder of this process
     */
    CORE_API ProcessResult RunProcess(StringView t_Program,
                                      const std::vector<String>& t_Arguments,
                                      StringView t_WorkingDir = {});

    /**
     * Show a folder in the file manager of the desktop. Does not wait for the file manager. For development
     * tools. Any thread.
     *
     * @return False if the folder does not exist, or if no file manager could be started. On Linux, true says
     *         that xdg-open started, not that a window opened
     */
    CORE_API bool OpenFolder(StringView t_Folder);
} // namespace Fling
