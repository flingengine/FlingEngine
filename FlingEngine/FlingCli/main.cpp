#include "FlingPaths.h"
#include "Json.h"
#include "Logger.h"
#include "Platform.h"
#include "RemoteClient.h"
#include "RemoteSession.h"
#include "Strings/String.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

#if FLING_WINDOWS
// Windows.h must be first: shellapi.h needs it
#include <shellapi.h>
#include <Windows.h>
#endif

using namespace Fling;

namespace
{
    /** The exit codes, for scripts. */
    enum Result : int
    {
        Success = 0,
        /** The game answered with an error: nothing changed. */
        Refused = 1,
        /** No game answered. */
        NoGame = 2,
        BadArguments = 3,
    };

    constexpr const char* Usage =
        "fling reads and changes a running game. Start the game with --remote first.\n"
        "\n"
        "  fling [options] <command> [values] [--parameter value]...\n"
        "\n"
        "  fling help                        The commands of the running game and their parameters\n"
        "  fling status\n"
        "  fling entities --name Lamp\n"
        "  fling get 12:0\n"
        "  fling spawn Cone 0,1,0 --components '{\"MeshRenderer\":{\"mesh\":\"Models/cone.obj\"}}'\n"
        "  fling move Cone 2,1,0\n"
        "  fling set Cone RigidBody.mass 2.5\n"
        "  fling destroy Cone\n"
        "  fling camera\n"
        "  fling screenshot shot.png --no-ui --position 0,5,10 --look-at 0,0,0\n"
        "  fling batch edits.jsonl           One edit on each line, all or nothing (- reads the input)\n"
        "  fling open Levels/Arena.json\n"
        "  fling save Levels/Arena.json --overwrite\n"
        "  fling play\n"
        "  fling press W --ticks 30\n"
        "\n"
        "  fling set --help                  The parameters of one command\n"
        "\n"
        "Options, before the command (--pretty also after it):\n"
        "  --port N         The game on this port, when more than one runs\n"
        "  --session FILE   The session file of the game (the game logs its path)\n"
        "  --timeout S      Wait at most S seconds for an answer (15)\n"
        "  --pretty         Print the answer on many lines, for people\n"
        "\n"
        "The answer is one line of JSON on standard output. An error is text on standard error.\n"
        "Exit codes: 0 done, 1 the game refused, 2 no game answered, 3 bad arguments.\n"
        "Detail: Skills/remote-control.md\n";

    struct Options
    {
        std::optional<uint32> Port;
        String Session;
        uint32 TimeoutSeconds = 15;
        bool Pretty = false;
    };

    int Fail(const Result t_Code, const StringView t_Message)
    {
        std::fprintf(stderr, "fling: %s\n", String(t_Message).c_str());
        return t_Code;
    }

    bool ParseNumber(const StringView t_Text, uint32& t_Out)
    {
        const std::from_chars_result Parsed = std::from_chars(t_Text.data(), t_Text.data() + t_Text.size(), t_Out);
        return Parsed.ec == std::errc() && Parsed.ptr == t_Text.data() + t_Text.size();
    }

    /** Connect to the game that the options name, or to the only one that runs. */
    bool ConnectToGame(const Options& t_Options, RemoteClient& t_Client, String& t_OutError)
    {
        const String Folder = RemoteSession::DefaultFolder();
        std::vector<String> Files;
        if (!t_Options.Session.empty())
        {
            Files.push_back(t_Options.Session);
        }
        else if (t_Options.Port)
        {
            Files.push_back(RemoteSession::PathFor(Folder, static_cast<uint16>(*t_Options.Port)));
        }
        else
        {
            Files = RemoteSession::FindFiles(Folder);
        }

        String LastError;
        std::vector<RemoteSession> Running;
        // A program that is stuck, or that has the port of a game that crashed, must not hold up the search
        const std::chrono::seconds ProbeTime(Files.size() > 1 ? 1 : t_Options.TimeoutSeconds);
        for (const String& File : Files)
        {
            RemoteSession Session;
            RemoteClient Probe;
            Probe.SetTimeout(ProbeTime);
            // A game that crashed leaves a file that nobody answers for
            if (RemoteSession::Load(File, Session, LastError) && Probe.Connect(Session, LastError))
            {
                Running.push_back(Session);
            }
        }
        if (Running.size() == 1)
        {
            return t_Client.Connect(Running.front(), t_OutError);
        }
        if (Running.empty())
        {
            t_OutError = "no running game found. Start it with --remote";
            t_OutError += LastError.empty() ? " (there is no session file in " + Folder + ")" : " (" + LastError + ")";
            return false;
        }
        t_OutError = "more than one game runs. Pick one with --port:";
        for (const RemoteSession& Session : Running)
        {
            t_OutError += " " + std::to_string(Session.Port);
        }
        return false;
    }

    /** All the commands, or only the one with this name. */
    void PrintHelp(const Json& t_Commands, const StringView t_Only = {})
    {
        for (size_t i = 0; i < t_Commands.Size(); ++i)
        {
            const Json Command = t_Commands.At(i);
            if (!t_Only.empty() && Command.GetString("name") != t_Only)
            {
                continue;
            }
            const Json Params = Command.Get("params");
            String Line = Command.GetString("name");
            for (size_t k = 0; k < Params.Size(); ++k)
            {
                const Json Param = Params.At(k);
                const String Name = Param.GetString("name");
                Line += Param.GetBool("required") ? " <" + Name + ">" : " [" + Name + "]";
            }
            std::printf("%s\n    %s\n", Line.c_str(), Command.GetString("description").c_str());
            for (size_t k = 0; k < Params.Size(); ++k)
            {
                const Json Param = Params.At(k);
                std::printf("    --%-11s %-8s %s\n",
                            Param.GetString("name").c_str(),
                            Param.GetString("kind").c_str(),
                            Param.GetString("description").c_str());
            }
        }
    }

    /** "1,2,3" as [1,2,3]. Null if it is not a list of numbers. */
    Json ParseNumbers(const StringView t_Text)
    {
        Json List;
        String Ignored;
        const bool bIsList = !t_Text.empty() && t_Text.front() == '[';
        if (Json::TryParse(bIsList ? String(t_Text) : "[" + String(t_Text) + "]", List, Ignored))
        {
            for (size_t i = 0; i < List.Size(); ++i)
            {
                if (!List.At(i).IsNumber())
                {
                    return Json();
                }
            }
            return List;
        }
        return Json();
    }

    /** The JSON objects in a file, one on each line, or on the standard input for "-". Empty lines do not count. */
    bool ReadLines(const StringView t_File, Json& t_Out, String& t_OutError)
    {
        String Text;
        if (t_File == "-")
        {
            Text.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
        }
        else
        {
            std::ifstream File(PathFromUtf8(t_File), std::ios::binary);
            if (!File)
            {
                t_OutError = "cannot read " + String(t_File);
                return false;
            }
            Text.assign(std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>());
        }
        t_Out = Json::Array();
        size_t Number = 1;
        for (size_t Start = 0; Start < Text.size(); ++Number)
        {
            const size_t End = std::min(Text.find('\n', Start), Text.size());
            const String Line = Text.substr(Start, End - Start);
            Start = End + 1;
            if (Line.find_first_not_of(" \t\r") == String::npos)
            {
                continue;
            }
            Json Value;
            String Error;
            if (!Json::TryParse(Line, Value, Error) || !Value.IsObject())
            {
                t_OutError = "line " + std::to_string(Number) + " of " + String(t_File) + " is not a JSON object" +
                             (Error.empty() ? "" : ": " + Error);
                return false;
            }
            t_Out.PushBack(Value);
        }
        return true;
    }

    /** Turn the text of an argument into the kind of value that the command takes. */
    bool ReadValue(const Json& t_Param, const StringView t_Text, Json& t_Params, String& t_OutError)
    {
        const String Name = t_Param.GetString("name");
        const String Kind = t_Param.GetString("kind");
        if (Kind == "text")
        {
            t_Params.Set(Name, t_Text);
            return true;
        }
        if (Kind == "path")
        {
            // The game has another working folder
            std::error_code Error;
            const std::filesystem::path Full = std::filesystem::absolute(PathFromUtf8(t_Text), Error);
            t_Params.Set(Name, Error ? String(t_Text) : PathToUtf8(Full));
            return true;
        }
        if (Kind == "lines")
        {
            Json List;
            if (!ReadLines(t_Text, List, t_OutError))
            {
                return false;
            }
            t_Params.Set(Name, List);
            return true;
        }
        if (Kind == "numbers")
        {
            const Json List = ParseNumbers(t_Text);
            if (List.IsNull())
            {
                t_OutError = Name + " must be numbers with commas, such as 0,1.5,0, not '" + String(t_Text) + "'";
                return false;
            }
            t_Params.Set(Name, List);
            return true;
        }

        Json Value;
        String ParseError;
        if (Json::TryParse(t_Text, Value, ParseError))
        {
            t_Params.Set(Name, Value);
            return true;
        }
        if (Kind == "any")
        {
            // 1,2,3 is a list, and a word is text, so that a shell needs no quotes in quotes
            const Json List = ParseNumbers(t_Text);
            if (List.Size() > 1)
            {
                t_Params.Set(Name, List);
            }
            else
            {
                t_Params.Set(Name, t_Text);
            }
            return true;
        }
        t_OutError = Name + " must be JSON (" + Kind + "), not '" + String(t_Text) + "': " + ParseError;
        return false;
    }

    /** Give each argument to a parameter: by name after --, or the next one in order. */
    bool ReadParams(const Json& t_Command, const std::vector<String>& t_Arguments, Json& t_Params, String& t_OutError)
    {
        const Json Specs = t_Command.Get("params");
        size_t Next = 0;
        for (size_t i = 0; i < t_Arguments.size(); ++i)
        {
            const String& Argument = t_Arguments[i];
            Json Spec;
            String Text = Argument;
            if (Argument.starts_with("--"))
            {
                const size_t Equals = Argument.find('=');
                const String Name = Argument.substr(2, Equals == String::npos ? Equals : Equals - 2);
                for (size_t k = 0; k < Specs.Size(); ++k)
                {
                    if (Specs.At(k).GetString("name") == Name)
                    {
                        Spec = Specs.At(k);
                    }
                }
                if (Spec.IsNull())
                {
                    t_OutError = t_Command.GetString("name") + " has no --" + Name + ". See: fling help";
                    return false;
                }
                if (Equals != String::npos)
                {
                    Text = Argument.substr(Equals + 1);
                }
                else if (Spec.GetString("kind") == "flag")
                {
                    Text = "true";
                }
                else if (++i < t_Arguments.size())
                {
                    Text = t_Arguments[i];
                }
                else
                {
                    t_OutError = "--" + Name + " needs a value";
                    return false;
                }
            }
            else
            {
                // A flag is only set by its name
                while (Next < Specs.Size() && (t_Params.Contains(Specs.At(Next).GetString("name")) ||
                                               Specs.At(Next).GetString("kind") == "flag"))
                {
                    ++Next;
                }
                if (Next == Specs.Size())
                {
                    t_OutError = t_Command.GetString("name") + " does not take '" + Argument + "'. See: fling help";
                    return false;
                }
                Spec = Specs.At(Next);
            }
            if (t_Params.Contains(Spec.GetString("name")))
            {
                t_OutError = Spec.GetString("name") + " is given two times";
                return false;
            }
            if (!ReadValue(Spec, Text, t_Params, t_OutError))
            {
                return false;
            }
        }
        return true;
    }

#if FLING_WINDOWS
    /** The arguments as UTF-8. The ones of main are in the code page of the system, which has not every letter. */
    std::vector<String> WindowsArguments()
    {
        std::vector<String> Arguments;
        int Count = 0;
        wchar_t** Wide = CommandLineToArgvW(GetCommandLineW(), &Count);
        for (int i = 1; Wide != nullptr && i < Count; ++i)
        {
            const int Size = WideCharToMultiByte(CP_UTF8, 0, Wide[i], -1, nullptr, 0, nullptr, nullptr);
            String Text(static_cast<size_t>(Size), '\0');
            WideCharToMultiByte(CP_UTF8, 0, Wide[i], -1, Text.data(), Size, nullptr, nullptr);
            // Size counts the zero at the end
            Text.resize(Size > 0 ? static_cast<size_t>(Size) - 1 : 0);
            Arguments.push_back(std::move(Text));
        }
        LocalFree(static_cast<HLOCAL>(Wide));
        return Arguments;
    }
#endif

    int Run(const std::vector<String>& t_Arguments)
    {
        Options Settings;
        size_t At = 0;
        for (; At < t_Arguments.size() && t_Arguments[At].starts_with("-"); ++At)
        {
            const String& Flag = t_Arguments[At];
            if (Flag == "--help" || Flag == "-h")
            {
                std::fputs(Usage, stdout);
                return Success;
            }
            if (Flag == "--pretty")
            {
                Settings.Pretty = true;
                continue;
            }
            if ((Flag != "--port" && Flag != "--session" && Flag != "--timeout") || At + 1 == t_Arguments.size())
            {
                return Fail(BadArguments, "'" + Flag + "' is not an option, or has no value. See: fling --help");
            }
            const String& Value = t_Arguments[++At];
            uint32 Number = 0;
            if (Flag == "--session")
            {
                Settings.Session = Value;
                continue;
            }
            if (!ParseNumber(Value, Number) || Number == 0 || Number > 65535)
            {
                return Fail(BadArguments, Flag + " needs a number from 1 to 65535, not '" + Value + "'");
            }
            if (Flag == "--port")
            {
                Settings.Port = Number;
            }
            else
            {
                Settings.TimeoutSeconds = Number;
            }
        }
        if (At == t_Arguments.size())
        {
            std::fputs(Usage, stderr);
            return BadArguments;
        }

        const String Word = t_Arguments[At];
        std::vector<String> Rest(t_Arguments.begin() + static_cast<std::ptrdiff_t>(At) + 1, t_Arguments.end());
        const bool bWantsHelp = Rest.size() == 1 && (Rest[0] == "--help" || Rest[0] == "-h");
        // The last word is where a person adds it
        if (!Rest.empty() && Rest.back() == "--pretty")
        {
            Settings.Pretty = true;
            Rest.pop_back();
        }
        RemoteClient Client;
        Client.SetTimeout(std::chrono::seconds(Settings.TimeoutSeconds));
        String Error;
        if (!ConnectToGame(Settings, Client, Error))
        {
            if (Word == "help")
            {
                std::fputs(Usage, stdout);
            }
            return Fail(NoGame, Error);
        }

        // The game says which commands it has, so a new one works here with no change to this tool
        const RemoteResult Known = Client.Call("commands", Json::Object());
        if (!Known.Ok())
        {
            return Fail(NoGame, Known.Error);
        }
        const Json Commands = Known.Value.Get("commands");
        if (Word == "help")
        {
            PrintHelp(Commands);
            return Success;
        }
        Json Command;
        for (size_t i = 0; i < Commands.Size(); ++i)
        {
            if (Commands.At(i).GetString("name") == Word)
            {
                Command = Commands.At(i);
            }
        }
        if (Command.IsNull())
        {
            return Fail(BadArguments, "the game has no command '" + Word + "'. See: fling help");
        }

        if (bWantsHelp)
        {
            PrintHelp(Commands, Word);
            return Success;
        }

        Json Params = Json::Object();
        if (!ReadParams(Command, Rest, Params, Error))
        {
            return Fail(BadArguments, Error);
        }
        const RemoteResult Answer = Client.Call(Word, Params);
        if (!Answer.Ok())
        {
            return Fail(Answer.State == RemoteResult::Status::Refused ? Refused : NoGame, Answer.Error);
        }
        std::printf("%s\n", Answer.Value.Dump(Settings.Pretty ? 2 : -1).c_str());
        return Success;
    }
} // namespace

int main([[maybe_unused]] int argc, [[maybe_unused]] char* argv[])
{
    try
    {
#if FLING_WINDOWS
        return Run(WindowsArguments());
#else
        return Run(std::vector<String>(argv + 1, argv + argc));
#endif
    }
    catch (const std::exception& e)
    {
        return Fail(BadArguments, e.what());
    }
}
