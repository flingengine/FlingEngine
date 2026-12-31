#include "Logger.h"
#include "RemoteCommands.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <utility>

namespace Fling
{
    struct RemoteReply::State
    {
        explicit State(SendFn t_Send) : Send(std::move(t_Send)) {}

        ~State()
        {
            if (!Sent.exchange(true))
            {
                Send(false, RemoteProtocol::NotPossible, "the game dropped the request: it is closing", Json());
            }
        }

        SendFn Send;
        std::atomic<bool> Sent{false};
    };

    RemoteReply::RemoteReply(SendFn t_Send) : m_State(std::make_shared<State>(std::move(t_Send)))
    {
    }

    void RemoteReply::Result(Json t_Result) const
    {
        if (!m_State->Sent.exchange(true))
        {
            m_State->Send(true, 0, String(), std::move(t_Result));
        }
    }

    void RemoteReply::Error(const int32 t_Code, const StringView t_Message) const
    {
        if (!m_State->Sent.exchange(true))
        {
            m_State->Send(false, t_Code, String(t_Message), Json());
        }
    }

    StringView RemoteParamKindName(const RemoteParamKind t_Kind)
    {
        switch (t_Kind)
        {
        case RemoteParamKind::Text:
            return "text";
        case RemoteParamKind::Path:
            return "path";
        case RemoteParamKind::Count:
            return "count";
        case RemoteParamKind::Numbers:
            return "numbers";
        case RemoteParamKind::Object:
            return "object";
        case RemoteParamKind::Any:
            return "any";
        }
        return "any";
    }

    namespace
    {
        /** What the parameter takes, if the value is not that. Empty if it is valid. */
        StringView CheckKind(const RemoteParam& t_Param, const Json& t_Params)
        {
            const Json Value = t_Params.Get(t_Param.Name);
            switch (t_Param.Kind)
            {
            case RemoteParamKind::Text:
            case RemoteParamKind::Path:
                return t_Params.IsString(t_Param.Name) ? "" : "text";
            case RemoteParamKind::Count:
                // Json gives the default for a value that is not a whole number
                return t_Params.GetUInt64(t_Param.Name, 0) == t_Params.GetUInt64(t_Param.Name, 1)
                           ? ""
                           : "a whole number, 0 or more";
            case RemoteParamKind::Numbers:
                for (size_t i = 0; Value.IsArray() && i < Value.Size(); ++i)
                {
                    if (!Value.At(i).IsNumber())
                    {
                        return "a list of numbers";
                    }
                }
                return Value.IsArray() ? "" : "a list of numbers";
            case RemoteParamKind::Object:
                return Value.IsObject() ? "" : "an object";
            case RemoteParamKind::Any:
                return "";
            }
            return "";
        }

        Json DescribeCommand(const RemoteCommand& t_Command)
        {
            Json Params = Json::Array();
            for (const RemoteParam& Param : t_Command.Params)
            {
                Json Item = Json::Object();
                Item.Set("name", Param.Name);
                Item.Set("kind", RemoteParamKindName(Param.Kind));
                Item.Set("required", Param.Required);
                Item.Set("description", Param.Description);
                Params.PushBack(Item);
            }
            Json Out = Json::Object();
            Out.Set("name", t_Command.Name);
            Out.Set("description", t_Command.Description);
            Out.Set("params", Params);
            return Out;
        }
    } // namespace

    RemoteCommands::RemoteCommands()
    {
        Add(RemoteCommand{.Name = "commands",
                          .Description = "List the commands of this game and their parameters",
                          .Params = {},
                          .Run = [this](const Json&, const RemoteReply& t_Reply)
                          {
                              Json List = Json::Array();
                              for (const RemoteCommand& Command : m_Commands)
                              {
                                  List.PushBack(DescribeCommand(Command));
                              }
                              Json Out = Json::Object();
                              Out.Set("commands", List);
                              t_Reply.Result(Out);
                          }});
    }

    void RemoteCommands::Add(RemoteCommand t_Command)
    {
        if (Find(t_Command.Name) != nullptr)
        {
            F_LOG_ERROR("Remote command '{}' is registered twice. The second one is ignored.", t_Command.Name);
            return;
        }
        m_Commands.push_back(std::move(t_Command));
    }

    const RemoteCommand* RemoteCommands::Find(const StringView t_Name) const
    {
        const auto Found = std::find_if(m_Commands.begin(),
                                        m_Commands.end(),
                                        [&](const RemoteCommand& t_Command) { return t_Command.Name == t_Name; });
        return Found == m_Commands.end() ? nullptr : &*Found;
    }

    const RemoteCommand*
    RemoteCommands::Check(const StringView t_Method, const Json& t_Params, int32& t_OutCode, String& t_OutError) const
    {
        const RemoteCommand* Command = Find(t_Method);
        if (Command == nullptr)
        {
            t_OutCode = RemoteProtocol::MethodNotFound;
            t_OutError = "there is no command " + Json::Text(t_Method).DumpShort() + ". Call \"commands\" for the list";
            return nullptr;
        }
        t_OutCode = RemoteProtocol::InvalidParams;
        if (!t_Params.IsNull() && !t_Params.IsObject())
        {
            t_OutError = "\"params\" must be an object with a value for each name";
            return nullptr;
        }
        String Names;
        for (const RemoteParam& Param : Command->Params)
        {
            Names += (Names.empty() ? "" : ", ") + Param.Name;
            if (!t_Params.Contains(Param.Name))
            {
                if (Param.Required)
                {
                    t_OutError = Command->Name + " needs \"" + Param.Name + "\": " + Param.Description;
                    return nullptr;
                }
                continue;
            }
            if (const StringView Expected = CheckKind(Param, t_Params); !Expected.empty())
            {
                t_OutError = "\"" + Param.Name + "\" must be " + String(Expected) + ", not " +
                             t_Params.Get(Param.Name).DumpShort();
                return nullptr;
            }
        }
        for (const String& Key : t_Params.Keys())
        {
            const bool bKnown = std::any_of(Command->Params.begin(),
                                            Command->Params.end(),
                                            [&](const RemoteParam& t_Param) { return t_Param.Name == Key; });
            if (!bKnown)
            {
                t_OutError = Command->Name + " has no parameter " + Json::Text(Key).DumpShort() +
                             ". It has: " + (Names.empty() ? String("none") : Names);
                return nullptr;
            }
        }
        return Command;
    }

    void RemoteCommands::Run(const RemoteCommand& t_Command, const Json& t_Params, const RemoteReply& t_Reply)
    {
        try
        {
            t_Command.Run(t_Params.IsNull() ? Json::Object() : t_Params, t_Reply);
        }
        catch (const std::exception& e)
        {
            // A tool must not end the game
            F_LOG_ERROR("Remote command '{}' failed: {}", t_Command.Name, e.what());
            t_Reply.Error(RemoteProtocol::InternalError, String("the command failed: ") + e.what());
        }
    }

    void RemoteCommands::Run(const StringView t_Method, const Json& t_Params, const RemoteReply& t_Reply) const
    {
        int32 Code = 0;
        String Error;
        if (const RemoteCommand* Command = Check(t_Method, t_Params, Code, Error))
        {
            Run(*Command, t_Params, t_Reply);
        }
        else
        {
            t_Reply.Error(Code, Error);
        }
    }
} // namespace Fling
