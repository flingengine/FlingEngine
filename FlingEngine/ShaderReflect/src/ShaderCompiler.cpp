#include "Misc/Process.h"
#include "ShaderCompiler.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>

namespace Fling
{
    namespace
    {
        /** A new empty folder, which goes with everything in it at the end of the scope */
        class TempFolder
        {
        public:
            TempFolder()
            {
                std::error_code Error;
                const std::filesystem::path Base = std::filesystem::temp_directory_path(Error);
                auto Number = std::chrono::steady_clock::now().time_since_epoch().count();
                // create_directory is true for only one thread or process when two pick the same number
                for (int Try = 0; Try < 1000 && !m_Made; ++Try, ++Number)
                {
                    m_Path = Base / ("fling-shader-" + std::to_string(Number));
                    m_Made = std::filesystem::create_directory(m_Path, Error);
                }
            }

            ~TempFolder()
            {
                if (m_Made)
                {
                    std::error_code Error;
                    std::filesystem::remove_all(m_Path, Error);
                }
            }

            TempFolder(const TempFolder&) = delete;
            TempFolder& operator=(const TempFolder&) = delete;

            bool IsMade() const { return m_Made; }
            String File(const StringView t_Name) const { return PathToUtf8(m_Path / PathFromUtf8(t_Name)); }
            String Folder() const { return PathToUtf8(m_Path); }

        private:
            std::filesystem::path m_Path;
            bool m_Made = false;
        };

        /** The lines of the compiler that say what is wrong. It also prints file names and a summary. */
        String Messages(const StringView t_Output)
        {
            String Out;
            size_t At = 0;
            while (At < t_Output.size())
            {
                const size_t End = std::min(t_Output.find('\n', At), t_Output.size());
                StringView Line = t_Output.substr(At, End - At);
                At = End + 1;
                if (Line.ends_with('\r'))
                {
                    Line.remove_suffix(1);
                }
                if (Line.starts_with("ERROR:") && Line.find("No code generated") == StringView::npos)
                {
                    Out += Out.empty() ? "" : "\n";
                    Out += Line;
                }
            }
            return Out.empty() ? String(t_Output) : Out;
        }
    } // namespace

    bool ShaderCompiler::CompileFile(const StringView t_Path,
                                     const ShaderStage t_Stage,
                                     std::vector<uint32>& t_Out,
                                     String& t_OutError) const
    {
        const TempFolder Temp;
        if (!Temp.IsMade())
        {
            t_OutError = "cannot make a temporary folder for the compiler";
            return false;
        }
        return Run(Temp.Folder(), t_Path, t_Stage, t_Out, t_OutError);
    }

    bool ShaderCompiler::CompileText(const StringView t_Text,
                                     const ShaderStage t_Stage,
                                     std::vector<uint32>& t_Out,
                                     String& t_OutError) const
    {
        const TempFolder Temp;
        std::ofstream File;
        if (Temp.IsMade())
        {
            File.open(PathFromUtf8(Temp.File("source.glsl")), std::ios::binary);
            File.write(t_Text.data(), static_cast<std::streamsize>(t_Text.size()));
            File.close();
        }
        if (!Temp.IsMade() || !File)
        {
            t_OutError = "cannot write a temporary file for the compiler";
            return false;
        }
        return Run(Temp.Folder(), "source.glsl", t_Stage, t_Out, t_OutError);
    }

    bool ShaderCompiler::Run(const StringView t_Folder,
                             const StringView t_Source,
                             const ShaderStage t_Stage,
                             std::vector<uint32>& t_Out,
                             String& t_OutError) const
    {
        const char* Stage = t_Stage == ShaderStage::Vertex     ? "vert"
                            : t_Stage == ShaderStage::Fragment ? "frag"
                                                               : "comp";
        std::vector<String> Arguments = {"-V", "-S", Stage};
        for (const String& Folder : m_IncludeDirs)
        {
            Arguments.push_back("-I" + Folder);
        }
        Arguments.insert(Arguments.end(), {"-o", "out.spv", String(t_Source)});

        // It runs in the temporary folder, so the names there need no path
        const ProcessResult Result = RunProcess(m_Program, Arguments, t_Folder);
        if (!Result.Succeeded())
        {
            t_OutError = Result.Started ? Messages(Result.Output) : Result.Output;
            return false;
        }
        return ReadShaderCode(String(t_Folder) + "/out.spv", t_Out, t_OutError);
    }
} // namespace Fling
