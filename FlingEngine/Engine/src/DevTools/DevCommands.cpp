#include "DevTools/DevCommands.h"
#include "Logger.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <utility>

#if WITH_DEV_TOOLS
namespace Fling
{
    struct DevReply::State
    {
        explicit State(SendFn t_Send) : Send(std::move(t_Send)) {}

        ~State()
        {
            if (!Sent.exchange(true))
            {
                Send(false, DevError::NotPossible, "the game dropped the request: it is closing", Json());
            }
        }

        SendFn Send;
        std::atomic<bool> Sent{false};
    };

    DevReply::DevReply(SendFn t_Send) : m_State(std::make_shared<State>(std::move(t_Send)))
    {
    }

    void DevReply::Result(Json t_Result) const
    {
        if (!m_State->Sent.exchange(true))
        {
            m_State->Send(true, DevError{}, String(), std::move(t_Result));
        }
    }

    void DevReply::Error(const DevError t_Code, const StringView t_Message) const
    {
        if (!m_State->Sent.exchange(true))
        {
            m_State->Send(false, t_Code, String(t_Message), Json());
        }
    }

    StringView DevParamKindName(const DevParamKind t_Kind)
    {
        switch (t_Kind)
        {
        case DevParamKind::Text:
            return "text";
        case DevParamKind::Path:
            return "path";
        case DevParamKind::Count:
            return "count";
        case DevParamKind::Numbers:
            return "numbers";
        case DevParamKind::Object:
            return "object";
        case DevParamKind::Any:
            return "any";
        case DevParamKind::Flag:
            return "flag";
        case DevParamKind::Lines:
            return "lines";
        }
        return "any";
    }

    namespace
    {
        /** What the parameter takes, if the value is not that. Empty if it is valid. */
        StringView CheckKind(const DevParam& t_Param, const Json& t_Params)
        {
            const Json Value = t_Params.Get(t_Param.Name);
            switch (t_Param.Kind)
            {
            case DevParamKind::Text:
            case DevParamKind::Path:
                return t_Params.IsString(t_Param.Name) ? "" : "text";
            case DevParamKind::Count:
                // Json gives the default for a value that is not a whole number
                return t_Params.GetUInt64(t_Param.Name, 0) == t_Params.GetUInt64(t_Param.Name, 1)
                           ? ""
                           : "a whole number, 0 or more";
            case DevParamKind::Numbers:
                for (size_t i = 0; Value.IsArray() && i < Value.Size(); ++i)
                {
                    if (!Value.At(i).IsNumber())
                    {
                        return "a list of numbers";
                    }
                }
                return Value.IsArray() ? "" : "a list of numbers";
            case DevParamKind::Object:
                return Value.IsObject() ? "" : "an object";
            case DevParamKind::Any:
                return "";
            case DevParamKind::Flag:
                return Value.IsBool() ? "" : "true or false";
            case DevParamKind::Lines:
                for (size_t i = 0; Value.IsArray() && i < Value.Size(); ++i)
                {
                    if (!Value.At(i).IsObject())
                    {
                        return "a list of objects";
                    }
                }
                return Value.IsArray() ? "" : "a list of objects";
            }
            return "";
        }

        Json DescribeCommand(const DevCommand& t_Command)
        {
            Json Params = Json::Array();
            for (const DevParam& Param : t_Command.Params)
            {
                Json Item = Json::Object();
                Item.Set("name", Param.Name);
                Item.Set("kind", DevParamKindName(Param.Kind));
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

    DevCommands::DevCommands()
    {
        Add(DevCommand{.Name = "commands",
                       .Description = "List the commands of this game and their parameters",
                       .Params = {},
                       .Run = [this](const Json&, const DevReply& t_Reply)
                       {
                           Json List = Json::Array();
                           for (const DevCommand& Command : m_Commands)
                           {
                               List.PushBack(DescribeCommand(Command));
                           }
                           Json Out = Json::Object();
                           Out.Set("commands", List);
                           t_Reply.Result(Out);
                       }});
    }

    void DevCommands::Add(DevCommand t_Command)
    {
        if (Find(t_Command.Name) != nullptr)
        {
            F_LOG_ERROR("Dev command '{}' is registered twice. The second one is ignored.", t_Command.Name);
            return;
        }
        m_Commands.push_back(std::move(t_Command));
    }

    const DevCommand* DevCommands::Find(const StringView t_Name) const
    {
        const auto Found = std::find_if(m_Commands.begin(),
                                        m_Commands.end(),
                                        [&](const DevCommand& t_Command) { return t_Command.Name == t_Name; });
        return Found == m_Commands.end() ? nullptr : &*Found;
    }

    const DevCommand*
    DevCommands::Check(const StringView t_Method, const Json& t_Params, DevError& t_OutCode, String& t_OutError) const
    {
        const DevCommand* Command = Find(t_Method);
        if (Command == nullptr)
        {
            t_OutCode = DevError::UnknownCommand;
            t_OutError = "there is no command " + Json::Text(t_Method).DumpShort() + ". Call \"commands\" for the list";
            return nullptr;
        }
        t_OutCode = DevError::InvalidParams;
        if (!t_Params.IsNull() && !t_Params.IsObject())
        {
            t_OutError = "\"params\" must be an object with a value for each name";
            return nullptr;
        }
        String Names;
        for (const DevParam& Param : Command->Params)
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
                                            [&](const DevParam& t_Param) { return t_Param.Name == Key; });
            if (!bKnown)
            {
                t_OutError = Command->Name + " has no parameter " + Json::Text(Key).DumpShort() +
                             ". It has: " + (Names.empty() ? String("none") : Names);
                return nullptr;
            }
        }
        return Command;
    }

    void DevCommands::Run(const DevCommand& t_Command, const Json& t_Params, const DevReply& t_Reply)
    {
        try
        {
            t_Command.Run(t_Params.IsNull() ? Json::Object() : t_Params, t_Reply);
        }
        catch (const std::exception& e)
        {
            // A tool must not end the game
            F_LOG_ERROR("Dev command '{}' failed: {}", t_Command.Name, e.what());
            t_Reply.Error(DevError::InternalError, String("the command failed: ") + e.what());
        }
    }

    void DevCommands::Run(const StringView t_Method, const Json& t_Params, const DevReply& t_Reply) const
    {
        DevError Code{};
        String Error;
        if (const DevCommand* Command = Check(t_Method, t_Params, Code, Error))
        {
            Run(*Command, t_Params, t_Reply);
        }
        else
        {
            t_Reply.Error(Code, Error);
        }
    }
} // namespace Fling
#endif // WITH_DEV_TOOLS
