#pragma once

#include "FlingTypes.h"
#include "Json.h"
#include "Strings/String.h"

#include <functional>
#include <memory>
#include <vector>

// Not in shipping builds (see WITH_DEV_TOOLS in Core/CMakeLists.txt)
#if WITH_DEV_TOOLS
namespace Fling
{
    /** Why a command did not work. The numbers are the ones of JSON-RPC, which remote control sends. */
    enum class DevError : int32
    {
        UnknownCommand = -32601,
        InvalidParams = -32602,
        InternalError = -32603,

        /** The command is valid, but the game cannot do it now (it is paused, there is no renderer). */
        NotPossible = -32000,
    };

    /** The value that a parameter of a command takes. The fling tool (remote control) reads its arguments by it. */
    enum class DevParamKind : uint8
    {
        /** Text. */
        Text,
        /** A file. The fling tool makes it relative to its own folder, not to the game's. */
        Path,
        /** A whole number, 0 or more. */
        Count,
        /** A list of numbers, such as a position. */
        Numbers,
        /** A JSON object. */
        Object,
        /** Any JSON value. */
        Any,
        /** True or false. On the command line --name alone is true. */
        Flag,
        /** A list of JSON objects. On the command line it is a file with one on each line, or - for the input. */
        Lines,
    };

    /** The name of a kind in the command list ("text", "path", "count", "numbers", "object", "any", "flag", "lines").
     */
    StringView DevParamKindName(DevParamKind t_Kind);

    struct DevParam
    {
        String Name;
        DevParamKind Kind = DevParamKind::Text;
        bool Required = false;
        String Description;
    };

    /**
     * The answer to one request. Copy it and answer later, from any thread: the first Result or
     * Error is sent, and the others do nothing. If every copy is destroyed with no answer, the
     * client gets an error, so it never waits for nothing.
     */
    class DevReply
    {
    public:
        /** Sends the answer: the result, or an error with a code. Called once, on any thread. */
        using SendFn = std::function<void(bool t_Ok, DevError t_Code, String t_Message, Json t_Result)>;

        explicit DevReply(SendFn t_Send);

        void Result(Json t_Result) const;

        void Error(DevError t_Code, StringView t_Message) const;

    private:
        struct State;
        std::shared_ptr<State> m_State;
    };

    /** One command that a client can call. */
    struct DevCommand
    {
        /** The JSON-RPC method, and the word after "fling" on the command line. */
        String Name;

        /** One line for the list of commands. */
        String Description;

        /** In the order that the command line takes them without their names. */
        std::vector<DevParam> Params;

        /**
         * Runs on the main thread (RemoteServer::Pump for remote control). The params are an object that has
         * only names from Params, each with a value of its kind, and all the required ones.
         */
        std::function<void(const Json& t_Params, const DevReply& t_Reply)> Run;
    };

    /**
     * The commands of a world's dev tools (DevTools::Commands). They do not know who calls them: remote
     * control, a test, or a panel. The fling tool asks the game for this list, so a new command
     * needs no change there.
     */
    class DevCommands
    {
    public:
        /** Adds "commands", which lists them all. */
        DevCommands();

        DevCommands(const DevCommands&) = delete;
        DevCommands& operator=(const DevCommands&) = delete;

        /** Add a command. A second one with the same name is a programming error: it is logged and ignored. */
        void Add(DevCommand t_Command);

        const std::vector<DevCommand>& All() const { return m_Commands; }

        /**
         * The command for a request, if its params are what the command takes (no params count as none given).
         * Null if not, with the code and the text of the error. Any thread, after the last Add.
         */
        const DevCommand*
        Check(StringView t_Method, const Json& t_Params, DevError& t_OutCode, String& t_OutError) const;

        /** Run a command with params that passed Check. An exception is an error for the client, not for the game. */
        static void Run(const DevCommand& t_Command, const Json& t_Params, const DevReply& t_Reply);

        /** Check, then run it or answer with the error. */
        void Run(StringView t_Method, const Json& t_Params, const DevReply& t_Reply) const;

    private:
        const DevCommand* Find(StringView t_Name) const;

        std::vector<DevCommand> m_Commands;
    };
} // namespace Fling
#endif // WITH_DEV_TOOLS
