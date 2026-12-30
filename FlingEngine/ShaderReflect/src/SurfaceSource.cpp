#include "ShaderInterface.h"
#include "Strings/Hash.h"
#include "SurfaceSource.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <utility>

namespace Fling
{
    namespace
    {
        constexpr StringView Spaces = " \t\r";

        bool IsWord(const char t_C)
        {
            return (t_C >= 'a' && t_C <= 'z') || (t_C >= 'A' && t_C <= 'Z') || (t_C >= '0' && t_C <= '9') || t_C == '_';
        }

        /** Change everything in a range to spaces, but keep the lines */
        void Blank(String& t_Text, const size_t t_Begin, const size_t t_End)
        {
            for (size_t i = t_Begin; i < t_End; ++i)
            {
                if (t_Text[i] != '\n')
                {
                    t_Text[i] = ' ';
                }
            }
        }

        /** The same text with its comments blank, so that a search does not find a word in a comment */
        String WithoutComments(const StringView t_Text)
        {
            String Out(t_Text);
            for (size_t i = 0; i + 1 < Out.size(); ++i)
            {
                if (Out[i] != '/' || (Out[i + 1] != '/' && Out[i + 1] != '*'))
                {
                    continue;
                }
                const bool bLine = Out[i + 1] == '/';
                const size_t Found = Out.find(bLine ? "\n" : "*/", i + 2);
                const size_t End = Found == String::npos ? Out.size() : Found + (bLine ? 0 : 2);
                Blank(Out, i, End);
                // ++i then looks at End: another comment can start there
                i = End - 1;
            }
            return Out;
        }

        struct Range
        {
            size_t Begin = String::npos;
            size_t End = 0;
            bool IsFound() const { return Begin != String::npos; }
        };

        bool HasWord(const StringView t_Code, const StringView t_Word)
        {
            for (size_t At = t_Code.find(t_Word); At != StringView::npos; At = t_Code.find(t_Word, At + 1))
            {
                const size_t End = At + t_Word.size();
                if ((At == 0 || !IsWord(t_Code[At - 1])) && (End == t_Code.size() || !IsWord(t_Code[End])))
                {
                    return true;
                }
            }
            return false;
        }

        /** Find "void t_Name(...) { ... }" in a text with no comments */
        bool FindFunction(const StringView t_Code, const StringView t_Name, Range& t_Out)
        {
            for (size_t At = t_Code.find(t_Name); At != StringView::npos; At = t_Code.find(t_Name, At + 1))
            {
                const size_t After = t_Code.find_first_not_of(" \t\r\n", At + t_Name.size());
                const size_t Before = At == 0 ? StringView::npos : t_Code.find_last_not_of(" \t\r\n", At - 1);
                if (After == StringView::npos || t_Code[After] != '(' || Before == StringView::npos || Before < 3 ||
                    Before + 1 == At || t_Code.substr(Before - 3, 4) != "void" ||
                    (Before > 3 && IsWord(t_Code[Before - 4])))
                {
                    continue;
                }
                const size_t Open = t_Code.find_first_of("{;", After);
                if (Open == StringView::npos || t_Code[Open] == ';')
                {
                    continue;
                }
                int Depth = 0;
                for (size_t i = Open; i < t_Code.size(); ++i)
                {
                    Depth += t_Code[i] == '{' ? 1 : t_Code[i] == '}' ? -1 : 0;
                    if (Depth == 0)
                    {
                        t_Out = {Before - 3, i + 1};
                        return true;
                    }
                }
                // The braces do not match. The compiler says it better, so give it the rest of the file
                t_Out = {Before - 3, t_Code.size()};
                return true;
            }
            return false;
        }

        /** Read and blank the "#pragma fling ..." lines of a surface */
        bool ReadPragmas(const StringView t_File,
                         const StringView t_Code,
                         String& t_InOutText,
                         bool& t_OutHasOffset,
                         float& t_OutOffset,
                         bool& t_OutTransparent,
                         float& t_OutCutoff,
                         String& t_OutError)
        {
            size_t LineNumber = 0;
            for (size_t At = 0; At < t_Code.size(); ++LineNumber)
            {
                const size_t End = std::min(t_Code.find('\n', At), t_Code.size());
                StringView Rest = t_Code.substr(At, End - At);
                const size_t Begin = At;
                At = End + 1;

                auto Next = [&]
                {
                    Rest.remove_prefix(std::min(Rest.find_first_not_of(Spaces), Rest.size()));
                    const StringView Word = Rest.substr(0, std::min(Rest.find_first_of(Spaces), Rest.size()));
                    Rest.remove_prefix(Word.size());
                    return Word;
                };
                if (Next() != "#pragma" || Next() != "fling")
                {
                    continue;
                }
                const StringView Option = Next();
                if (Option == "transparent" && Next().empty())
                {
                    t_OutTransparent = true;
                    Blank(t_InOutText, Begin, End);
                    continue;
                }
                const StringView Value = Next();
                float Number = 0.0f;
                const auto [Last, Code] = std::from_chars(Value.data(), Value.data() + Value.size(), Number);
                const bool bNumber = Next().empty() && Code == std::errc() && Last == Value.data() + Value.size() &&
                                     std::isfinite(Number) && Number >= 0.0f;
                if (bNumber && Option == "max_offset")
                {
                    t_OutHasOffset = true;
                    t_OutOffset = Number;
                }
                else if (bNumber && Option == "alpha_cutoff" && Number <= 1.0f)
                {
                    t_OutCutoff = Number;
                }
                else
                {
                    t_OutError = String(t_File) + ":" + std::to_string(LineNumber + 1) +
                                 ": the fling pragmas are: #pragma fling max_offset <world units, 0 or more>, "
                                 "#pragma fling transparent, #pragma fling alpha_cutoff <0 to 1>";
                    return false;
                }
                Blank(t_InOutText, Begin, End);
            }
            return true;
        }

        /** A float that GLSL reads back with the same bits */
        String FloatLiteral(const float t_Value)
        {
            char Text[64] = {};
            const auto [End, Error] = std::to_chars(Text, Text + sizeof(Text), t_Value);
            String Out(Text, End);
            return Out.find_first_of(".e") == String::npos ? Out + ".0" : Out;
        }

        bool Insert(const StringView t_Template,
                    const StringView t_TemplateName,
                    const StringView t_Prefix,
                    const StringView t_File,
                    const StringView t_Text,
                    String& t_Out,
                    String& t_OutError)
        {
            // A comment of the template can name the marker
            const size_t At = WithoutComments(t_Template).find(SurfaceSource::Marker);
            if (At == StringView::npos)
            {
                t_OutError = String(t_TemplateName) + " has no line \"" + SurfaceSource::Marker + "\"";
                return false;
            }
            const size_t End = std::min(t_Template.find('\n', At), t_Template.size());
            const auto Line = std::count(t_Template.begin(), t_Template.begin() + static_cast<ptrdiff_t>(At), '\n') + 1;
            t_Out = String(t_Template.substr(0, At));
            t_Out += t_Prefix;
            // #line gives the number of the next line
            t_Out += "#line 1 \"" + String(t_File) + "\"\n";
            t_Out += t_Text;
            t_Out += "\n#line " + std::to_string(Line + 1) + " \"" + String(t_TemplateName) + "\"";
            t_Out += t_Template.substr(End);
            return true;
        }
    } // namespace

    uint64 SurfaceSource::Hash() const
    {
        return HashText(VertexText + '\n' + FragmentText);
    }

    bool SurfaceSource::Assemble(const StringView t_File,
                                 const StringView t_Text,
                                 const StringView t_VertexTemplate,
                                 const StringView t_FragmentTemplate,
                                 SurfaceSource& t_Out,
                                 String& t_OutError,
                                 const StringView t_ForwardTemplate)
    {
        t_Out = SurfaceSource{};
        // The same text on a machine where Git writes CRLF
        String Text(t_Text);
        std::erase(Text, '\r');
        // Some Windows editors write a byte order mark. GLSL does not take it after the first line.
        if (Text.starts_with("\xEF\xBB\xBF"))
        {
            Text.erase(0, 3);
        }
        const String Code = WithoutComments(Text);
        bool bHasOffset = false;
        if (!ReadPragmas(
                t_File, Code, Text, bHasOffset, t_Out.MaxOffset, t_Out.IsTransparent, t_Out.AlphaCutoff, t_OutError))
        {
            return false;
        }
        if (t_Out.IsTransparent && t_Out.AlphaCutoff >= 0.0f)
        {
            t_OutError = String(t_File) + ": a surface is transparent or has an alpha cutoff, not both";
            return false;
        }
        Range Surface;
        Range Vertex;
        if (!FindFunction(Code, "Surface", Surface))
        {
            t_OutError =
                String(t_File) + ": it has no function \"void Surface(in SurfaceInput i, inout SurfaceOutput o)\"";
            return false;
        }
        t_Out.HasVertex = FindFunction(Code, "Vertex", Vertex);
        if (t_Out.HasVertex != bHasOffset)
        {
            t_OutError =
                String(t_File) +
                (bHasOffset ? ": it has \"#pragma fling max_offset\" but no function \"void Vertex(in "
                              "VertexInput i, inout VertexOutput o)\""
                            : ": a surface with a Vertex function must say how far it moves a vertex, in world "
                              "units: #pragma fling max_offset 1.0 (0 when it changes only the normal)");
            return false;
        }

        t_Out.HasEmissive = HasWord(Code, "Emissive") || HasWord(Code, "include");

        // Each stage gets only its own function: Surface can use dFdx, which a vertex shader does not have
        String FragmentCode = Text;
        if (t_Out.HasVertex)
        {
            Blank(FragmentCode, Vertex.Begin, Vertex.End);
        }
        String VertexCode;
        if (t_Out.HasVertex)
        {
            VertexCode = Text;
            Blank(VertexCode, Surface.Begin, Surface.End);
        }
        String VertexTemplate(t_VertexTemplate);
        std::erase(VertexTemplate, '\r');
        String FragmentTemplate(t_Out.IsTransparent ? t_ForwardTemplate : t_FragmentTemplate);
        std::erase(FragmentTemplate, '\r');
        const String Prefix = String("#define FLING_VERTEX_STAGE 1\n#define FLING_HAS_VERTEX ") +
                              (t_Out.HasVertex ? "1" : "0") + "\n#define FLING_MAX_OFFSET " +
                              FloatLiteral(t_Out.MaxOffset) + "\n";
        return Insert(
                   VertexTemplate, "Surface/Surface.vert", Prefix, t_File, VertexCode, t_Out.VertexText, t_OutError) &&
               Insert(FragmentTemplate,
                      t_Out.IsTransparent ? "Surface/Forward.frag" : "Surface/Surface.frag",
                      t_Out.AlphaCutoff >= 0.0f ? "#define FLING_FRAGMENT_STAGE 1\n#define FLING_ALPHA_CUTOFF " +
                                                      FloatLiteral(t_Out.AlphaCutoff) + "\n"
                                                : String("#define FLING_FRAGMENT_STAGE 1\n"),
                      t_File,
                      FragmentCode,
                      t_Out.FragmentText,
                      t_OutError);
    }

    bool SurfaceSource::Load(const StringView t_Path,
                             const StringView t_TemplateDir,
                             const StringView t_File,
                             SurfaceSource& t_Out,
                             String& t_OutError)
    {
        String Text;
        String Vertex;
        String Fragment;
        String Forward;
        return ReadTextFile(t_Path, Text, t_OutError) &&
               ReadTextFile(String(t_TemplateDir) + "/Surface.vert", Vertex, t_OutError) &&
               ReadTextFile(String(t_TemplateDir) + "/Surface.frag", Fragment, t_OutError) &&
               ReadTextFile(String(t_TemplateDir) + "/Forward.frag", Forward, t_OutError) &&
               Assemble(t_File, Text, Vertex, Fragment, t_Out, t_OutError, Forward);
    }
} // namespace Fling
