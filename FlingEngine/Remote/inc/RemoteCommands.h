#pragma once

#include "FlingTypes.h"
#include "Json.h"
#include "RemoteProtocol.h"
#include "Strings/String.h"

#include <functional>
#include <memory>
#include <vector>

namespace Fling
{
    /** The value that a parameter of a command takes. The fling tool reads its arguments by it. */
    enum class RemoteParamKind : uint8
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
    };

    /** The name of a kind in the command list ("text", "path", "count", "numbers", "object", "any"). */
    StringView RemoteParamKindName(RemoteParamKind t_Kind);

    struct RemoteParam
    {
        String Name;
        RemoteParamKind Kind = RemoteParamKind::Text;
        bool Required = false;
        String Description;
    };

    /**
     * The answer to one request. Copy it and answer later, from any thread: the first Result or
     * Error is sent, and the others do nothing. If every copy is destroyed with no answer, the
     * client gets an error, so it never waits for nothing.
     */
    class RemoteReply
    {
    public:
        /** Sends the answer: the result, or an error with a code. Called once, on any thread. */
        using SendFn = std::function<void(bool t_Ok, int32 t_Code, String t_Message, Json t_Result)>;

        explicit RemoteReply(SendFn t_Send);

        void Result(Json t_Result) const;

        void Error(int32 t_Code, StringView t_Message) const;

    private:
        struct State;
        std::shared_ptr<State> m_State;
    };

    /** One command that a client can call. */
    struct RemoteCommand
    {
        /** The JSON-RPC method, and the word after "fling" on the command line. */
        String Name;

        /** One line for the list of commands. */
        String Description;

        /** In the order that the command line takes them without their names. */
        std::vector<RemoteParam> Params;

        /**
         * Runs on the main thread, in RemoteServer::Pump. The params are an object that has
         * only names from Params, each with a value of its kind, and all the required ones.
         */
        std::function<void(const Json& t_Params, const RemoteReply& t_Reply)> Run;
    };

    /**
     * The commands of a server. Each module that has something to control has one function
     * `void Register<Module>Commands(RemoteCommands&)`, and the application calls it. The
     * fling tool asks the server for this list, so a new command needs no change there.
     */
    class RemoteCommands
    {
    public:
        /** Adds "commands", which lists them all. */
        RemoteCommands();

        RemoteCommands(const RemoteCommands&) = delete;
        RemoteCommands& operator=(const RemoteCommands&) = delete;

        /** Add a command. A second one with the same name is a programming error: it is logged and ignored. */
        void Add(RemoteCommand t_Command);

        const std::vector<RemoteCommand>& All() const { return m_Commands; }

        /**
         * The command for a request, if its params are what the command takes (no params count as none given).
         * Null if not, with the code and the text of the error. Any thread, after the last Add.
         */
        const RemoteCommand*
        Check(StringView t_Method, const Json& t_Params, int32& t_OutCode, String& t_OutError) const;

        /** Run a command with params that passed Check. An exception is an error for the client, not for the game. */
        static void Run(const RemoteCommand& t_Command, const Json& t_Params, const RemoteReply& t_Reply);

        /** Check, then run it or answer with the error. */
        void Run(StringView t_Method, const Json& t_Params, const RemoteReply& t_Reply) const;

    private:
        const RemoteCommand* Find(StringView t_Name) const;

        std::vector<RemoteCommand> m_Commands;
    };
} // namespace Fling
