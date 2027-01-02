#include "DevTools/DevTools.h"
#include "FlingPaths.h"
#include "Logger.h"
#include "MathUtils.h"
#include "SessionDevTool.h"
#include "World.h"

#include <algorithm>
#include <filesystem>
#include <system_error>
#include <utility>

#if WITH_DEV_TOOLS
namespace Fling
{
    namespace
    {
        /** One step of the ticks is at most this long. A client waits for it. */
        constexpr uint64 MaxStepTicks = 10'000;

        /** How many lines or files an answer has when the request does not say, and the most it can have. */
        constexpr uint64 DefaultLimit = 100;
        constexpr uint64 MaxLimit = 1000;

        struct AssetKind
        {
            StringView Name;
            StringView Extension;
        };

        /** The kinds of files that a component or a command takes by path. */
        constexpr AssetKind AssetKinds[] = {
            {"mesh", ".obj"},
            {"material", ".mat"},
            {"surface", ".surface"},
            {"texture", ".png"},
            {"texture", ".jpg"},
            {"sound", ".wav"},
            {"sound", ".mp3"},
            {"sound", ".ogg"},
            {"level", ".json"},
        };

        Json DescribeSession(const World& t_World)
        {
            Json Out = Json::Object();
            Out.Set("playing", t_World.IsPlaying());
            Out.Set("paused", t_World.IsPaused());
            Out.SetUInt64("tick", t_World.GetTickCount());
            return Out;
        }

        /** Checks a level path from a client: a .json file in Assets/Levels, so that a client
         * writes nowhere else on the disk. Returns the error, or an empty text.
         */
        String CheckLevelPath(const StringView t_Level)
        {
            const std::filesystem::path Path = PathFromUtf8(t_Level);
            const bool bLeaves = Path.has_root_path() || std::find(Path.begin(), Path.end(), "..") != Path.end();
            if (bLeaves || !t_Level.starts_with("Levels/") || !t_Level.ends_with(".json"))
            {
                return "\"file\" must be Levels/<name>.json, in the Assets folder, not '" + String(t_Level) + "'";
            }
            return {};
        }

        bool AssetExists(const StringView t_Path)
        {
            std::error_code Ignored;
            return std::filesystem::is_regular_file(PathFromUtf8(FlingPaths::EngineAssetsDir() + "/" + String(t_Path)),
                                                    Ignored);
        }

        /** The level files can change only in Edit, as in the File menu of the editor. */
        String WhyLevelsAreLocked(const World& t_World)
        {
            return t_World.IsReadyForPlay() && !t_World.HasPendingPlayRequest()
                       ? String()
                       : String("the game is playing, and what play did would be in the level. Call stop first");
        }

        void OpenLevel(World& t_World, const StringView t_Level, const DevReply& t_Reply)
        {
            if (const String Locked = WhyLevelsAreLocked(t_World); !Locked.empty())
            {
                t_Reply.Error(DevError::NotPossible, Locked);
                return;
            }
            String Error = CheckLevelPath(t_Level);
            if (Error.empty() && !AssetExists(t_Level))
            {
                Error = "there is no level '" + String(t_Level) + "'. Call \"assets\" with the type level for the list";
            }
            if (!Error.empty())
            {
                t_Reply.Error(DevError::InvalidParams, Error);
                return;
            }
            if (!t_World.LoadLevelFile(t_Level))
            {
                t_Reply.Error(DevError::NotPossible, "the level did not load. Call \"log\" for the reason");
                return;
            }
            Json Out = Json::Object();
            Out.Set("file", t_Level);
            Out.SetUInt64("entityCount", t_World.GetPresentedStorage().EntityCount());
            t_Reply.Result(Out);
        }

        void SaveLevel(World& t_World, const Json& t_Params, const DevReply& t_Reply)
        {
            if (const String Locked = WhyLevelsAreLocked(t_World); !Locked.empty())
            {
                t_Reply.Error(DevError::NotPossible, Locked);
                return;
            }
            const String Level = t_Params.GetString("file");
            String Error = CheckLevelPath(Level);
            const bool bExists = Error.empty() && AssetExists(Level);
            if (bExists && !t_Params.GetBool("overwrite"))
            {
                Error = Level + " exists already. Save it with \"overwrite\" to replace it";
            }
            if (!Error.empty())
            {
                t_Reply.Error(DevError::InvalidParams, Error);
                return;
            }
            if (!t_World.OutputLevelFile(Level))
            {
                t_Reply.Error(DevError::NotPossible, "the level was not saved. Is its folder there? Call \"log\"");
                return;
            }
            Json Out = Json::Object();
            Out.Set("file", Level);
            Out.Set("replaced", bExists);
            Out.SetUInt64("entityCount", t_World.GetPresentedStorage().EntityCount());
            t_Reply.Result(Out);
        }

        void ListAssets(const Json& t_Params, const DevReply& t_Reply)
        {
            const String Type = t_Params.GetString("type");
            const String NamePart = t_Params.GetString("name");
            const bool bKnown =
                Type.empty() || std::any_of(std::begin(AssetKinds),
                                            std::end(AssetKinds),
                                            [&](const AssetKind& t_Kind) { return t_Kind.Name == Type; });
            if (!bKnown)
            {
                t_Reply.Error(DevError::InvalidParams,
                              "\"type\" must be mesh, material, surface, texture or level, not '" + Type + "'");
                return;
            }

            const std::filesystem::path Root = PathFromUtf8(FlingPaths::EngineAssetsDir());
            std::vector<std::pair<String, StringView>> Found;
            std::error_code Error;
            using Walk = std::filesystem::recursive_directory_iterator;
            for (Walk Each(Root, std::filesystem::directory_options::skip_permission_denied, Error), End;
                 !Error && Each != End;
                 Each.increment(Error))
            {
                std::error_code Ignored;
                if (!Each->is_regular_file(Ignored))
                {
                    continue;
                }
                String Path = PathToUtf8(Each->path().lexically_relative(Root));
                // As the components write it, on Windows too
                std::replace(Path.begin(), Path.end(), '\\', '/');
                for (const AssetKind& Kind : AssetKinds)
                {
                    // Other .json files are not levels
                    const bool bLevel = Kind.Name != "level" || Path.starts_with("Levels/");
                    if (bLevel && Path.ends_with(Kind.Extension) && (Type.empty() || Type == Kind.Name) &&
                        Path.find(NamePart) != String::npos)
                    {
                        Found.emplace_back(Path, Kind.Name);
                    }
                }
            }
            // A folder has no order of its own
            std::sort(Found.begin(), Found.end());

            const uint64 Limit = Math::Min(t_Params.GetUInt64("limit", DefaultLimit), MaxLimit);
            Json List = Json::Array();
            for (size_t i = 0; i < Found.size() && i < Limit; ++i)
            {
                Json Item = Json::Object();
                Item.Set("path", Found[i].first);
                Item.Set("type", Found[i].second);
                List.PushBack(std::move(Item));
            }
            Json Out = Json::Object();
            Out.SetUInt64("total", Found.size());
            Out.Set("assets", std::move(List));
            t_Reply.Result(std::move(Out));
        }

        StringView LevelName(const spdlog::level::level_enum t_Level)
        {
            return t_Level >= spdlog::level::err ? "error" : t_Level == spdlog::level::warn ? "warn" : "info";
        }

        void ListLog(const Json& t_Params, const DevReply& t_Reply)
        {
            const String Level = t_Params.GetString("level", "info");
            if (Level != "info" && Level != "warn" && Level != "error")
            {
                t_Reply.Error(DevError::InvalidParams, "\"level\" must be info, warn or error, not '" + Level + "'");
                return;
            }
            const spdlog::level::level_enum Lowest = Level == "error"  ? spdlog::level::err
                                                     : Level == "warn" ? spdlog::level::warn
                                                                       : spdlog::level::trace;
            uint64 Next = t_Params.GetUInt64("since", 0);
            std::vector<RecentLogLine> Lines = Logger::GetRecentLines(Next);
            if (!Lines.empty())
            {
                Next = Lines.back().Number;
            }
            std::erase_if(Lines, [&](const RecentLogLine& t_Line) { return t_Line.Level < Lowest; });

            // The newest ones, in the order that they were logged
            const uint64 Limit = Math::Min(t_Params.GetUInt64("limit", DefaultLimit), MaxLimit);
            Json List = Json::Array();
            for (size_t i = Lines.size() > Limit ? Lines.size() - Limit : 0; i < Lines.size(); ++i)
            {
                Json Item = Json::Object();
                Item.Set("level", LevelName(Lines[i].Level));
                Item.Set("text", Lines[i].Text);
                List.PushBack(std::move(Item));
            }
            Json Out = Json::Object();
            Out.Set("lines", std::move(List));
            Out.SetUInt64("next", Next);
            t_Reply.Result(std::move(Out));
        }
    } // namespace

    void SessionDevTool::OnFrame()
    {
        std::erase_if(m_Waiting,
                      [this](const Waiting& t_Each)
                      {
                          if (t_Each.IsDone(*m_World))
                          {
                              t_Each.Reply.Result(DescribeSession(*m_World));
                              return true;
                          }
                          const String Error = t_Each.WhyNot(*m_World);
                          if (!Error.empty())
                          {
                              t_Each.Reply.Error(DevError::NotPossible, Error);
                          }
                          return !Error.empty();
                      });
    }

    bool SessionDevTool::RequirePlay(const DevReply& t_Reply) const
    {
        if (!m_World->IsPlaying())
        {
            t_Reply.Error(DevError::NotPossible, "the game is not playing. Call play first");
        }
        return m_World->IsPlaying();
    }

    void SessionDevTool::Play(const DevReply& t_Reply)
    {
        if (!m_World->IsPlaying())
        {
            m_World->RequestGameStart();
        }
        // The next Update starts it. If that did not work, the world is back in Edit
        m_Waiting.push_back({t_Reply,
                             [](const World& t_World) { return t_World.IsPlaying(); },
                             [](const World& t_World)
                             {
                                 return t_World.HasPendingPlayRequest()
                                            ? String()
                                            : String("play did not start. Call \"log\" for the reason");
                             }});
    }

    void SessionDevTool::Stop(const DevReply& t_Reply)
    {
        if (m_World->IsPlaying() || m_World->HasPendingPlayRequest())
        {
            m_World->RequestGameStop();
        }
        m_Waiting.push_back({t_Reply,
                             [](const World& t_World) { return !t_World.IsPlaying(); },
                             [](const World& t_World)
                             {
                                 return t_World.HasPendingPlayRequest() ? String() : String("play goes on");
                             }});
    }

    void SessionDevTool::Pause(const bool t_Pause, const DevReply& t_Reply)
    {
        if (!RequirePlay(t_Reply))
        {
            return;
        }
        if (t_Pause)
        {
            m_World->PauseTicks();
        }
        else
        {
            m_World->ResumeTicks();
        }
        m_Waiting.push_back({t_Reply,
                             [t_Pause](const World& t_World) { return t_World.IsPaused() == t_Pause; },
                             [](const World& t_World)
                             {
                                 return t_World.IsPlaying() ? String() : String("play stopped");
                             }});
    }

    void SessionDevTool::Step(const uint64 t_Ticks, const DevReply& t_Reply)
    {
        if (!RequirePlay(t_Reply))
        {
            return;
        }
        if (!m_World->IsPaused())
        {
            t_Reply.Error(DevError::NotPossible, "the game is not paused. Call pause first");
            return;
        }
        if (t_Ticks == 0 || t_Ticks > MaxStepTicks)
        {
            t_Reply.Error(DevError::InvalidParams, "\"ticks\" must be from 1 to " + std::to_string(MaxStepTicks));
            return;
        }
        // No tick runs in a pause, so this is the last one. The pause after the step goes first: with the
        // resume in front of it, a wake between the two would run too many ticks
        const uint64 Last = m_World->GetTickCount() + t_Ticks;
        m_World->SendClockCommand(ClockCommand{.Type = ClockCommandType::Pause, .BeforeTick = Last + 1});
        m_World->ResumeTicks();
        m_Waiting.push_back({t_Reply,
                             [Last](const World& t_World)
                             { return t_World.IsPaused() && t_World.GetTickCount() >= Last; },
                             [](const World& t_World)
                             {
                                 return t_World.IsPlaying() ? String() : String("play stopped");
                             }});
    }

    void SessionDevTool::Register(DevTools& t_Tools)
    {
        DevCommands& Commands = t_Tools.Commands();
        Commands.Add({.Name = "assets",
                      .Description = "List the files in the Assets folder that a component or a command takes",
                      .Params = {{.Name = "type", .Description = "mesh, material, surface, texture, sound or level"},
                                 {.Name = "name", .Description = "only paths that have this text in them"},
                                 {.Name = "limit",
                                  .Kind = DevParamKind::Count,
                                  .Description = "at most this many (100, up to 1000)"}},
                      .Run = [](const Json& t_Params, const DevReply& t_Reply)
                      {
                          ListAssets(t_Params, t_Reply);
                      }});

        Commands.Add({.Name = "log",
                      .Description = "The last lines of the game's log",
                      .Params = {{.Name = "level", .Description = "info, warn or error: this one and worse (info)"},
                                 {.Name = "since",
                                  .Kind = DevParamKind::Count,
                                  .Description = "only lines after this one: \"next\" of the answer before"},
                                 {.Name = "limit",
                                  .Kind = DevParamKind::Count,
                                  .Description = "at most this many, the newest (100, up to 1000)"}},
                      .Run = [](const Json& t_Params, const DevReply& t_Reply)
                      {
                          ListLog(t_Params, t_Reply);
                      }});

        m_World = t_Tools.GetWorld();
        if (m_World == nullptr)
        {
            return;
        }
        Commands.Add({.Name = "play",
                      .Description = "Start play. The level is kept, and stop puts it back",
                      .Params = {},
                      .Run = [this](const Json&, const DevReply& t_Reply)
                      {
                          Play(t_Reply);
                      }});

        Commands.Add({.Name = "stop",
                      .Description = "Stop play, and put the level back as it was before",
                      .Params = {},
                      .Run = [this](const Json&, const DevReply& t_Reply)
                      {
                          Stop(t_Reply);
                      }});

        Commands.Add({.Name = "pause",
                      .Description = "Stop the ticks of play. The window goes on",
                      .Params = {},
                      .Run = [this](const Json&, const DevReply& t_Reply)
                      {
                          Pause(true, t_Reply);
                      }});

        Commands.Add({.Name = "resume",
                      .Description = "Let the ticks run again after a pause",
                      .Params = {},
                      .Run = [this](const Json&, const DevReply& t_Reply)
                      {
                          Pause(false, t_Reply);
                      }});

        Commands.Add({.Name = "step",
                      .Description = "Run some ticks in a pause, at their normal speed, and pause again",
                      .Params = {{.Name = "ticks", .Kind = DevParamKind::Count, .Description = "how many (1)"}},
                      .Run = [this](const Json& t_Params, const DevReply& t_Reply)
                      {
                          Step(t_Params.GetUInt64("ticks", 1), t_Reply);
                      }});

        const DevParam File{
            .Name = "file", .Required = true, .Description = "Levels/<name>.json, in the Assets folder"};
        Commands.Add({.Name = "open",
                      .Description = "Open a level (Levels/EmptyLevel.json for a new one). What is not saved is lost",
                      .Params = {File},
                      .Run = [this](const Json& t_Params, const DevReply& t_Reply)
                      {
                          OpenLevel(*m_World, t_Params.GetString("file"), t_Reply);
                      }});

        Commands.Add({.Name = "save",
                      .Description = "Save the level. Not in play: what play did would be in it",
                      .Params = {File,
                                 {.Name = "overwrite",
                                  .Kind = DevParamKind::Flag,
                                  .Description = "replace the file if it exists"}},
                      .Run = [this](const Json& t_Params, const DevReply& t_Reply)
                      {
                          SaveLevel(*m_World, t_Params, t_Reply);
                      }});
    }
} // namespace Fling
#endif // WITH_DEV_TOOLS
