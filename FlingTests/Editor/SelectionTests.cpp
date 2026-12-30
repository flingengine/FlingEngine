#include "Components/Name.hpp"
#include "Components/Transform.h"
#include "Ecs/EntityStorage.h"
#include "Ecs/ModuleRegistration.h"
#include "Ecs/RegisterEngine.h"
#include "EditorWidgets.h"
#include "EntityEditorPanel.h"
#include "Game.h"
#include "HierarchyUtil.h"
#include "Logger.h"
#include "World.h"
#include "WorldOutlinePanel.h"

#include <catch2/catch_all.hpp>
#include <imgui.h>
#include <imgui_internal.h>

// The editor panels with real ImGui input and no window or renderer.

using namespace Fling;

namespace
{
    /** The World Outline and the Entity Editor, drawn as BaseEditor draws them. */
    class Panels
    {
    public:
        Panels()
        {
            ImGui::CreateContext();
            ImGuiIO& Io = ImGui::GetIO();
            Io.IniFilename = nullptr;
            Io.DisplaySize = ImVec2(1280.0f, 720.0f);
            Io.DeltaTime = 1.0f / 60.0f;
            Io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
        }

        ~Panels()
        {
            for (ImTextureData* Texture : ImGui::GetPlatformIO().Textures)
            {
                Texture->SetStatus(ImTextureStatus_Destroyed);
            }
            ImGui::DestroyContext();
        }

        void Frame()
        {
            ImGui::NewFrame();
            Outline.Draw(Storage);
            ImGui::SetNextWindowPos(ImVec2(400.0f, 30.0f), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(500.0f, 600.0f), ImGuiCond_Always);
            Editor.SetTargetEntity(Outline.GetSelectedEntity());
            Editor.Draw(Storage);
            ImGui::Render();
        }

        /** Move the mouse over a window until it is on the item, then click it. */
        void Click(const char* t_Window, const ImGuiID t_Item)
        {
            const ImGuiWindow* Window = ImGui::FindWindowByName(t_Window);
            REQUIRE(Window != nullptr);
            INFO("Window " << t_Window);
            REQUIRE(TryClick(Window, t_Item));
        }

        /** As Click. False if the window has no such item. */
        bool TryClick(const ImGuiWindow* Window, const ImGuiID t_Item, const float t_X = 80.0f)
        {
            // Off every window first, so the item under the mouse is not the one from an earlier click
            ImGui::GetIO().AddMousePosEvent(-100.0f, -100.0f);
            Frame();
            Frame();
            for (float Y = Window->Pos.y + 4.0f; Y < Window->Pos.y + Window->Size.y; Y += 4.0f)
            {
                ImGui::GetIO().AddMousePosEvent(Window->Pos.x + t_X, Y);
                Frame();
                if (ImGui::GetCurrentContext()->HoveredIdPreviousFrame == t_Item)
                {
                    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, true);
                    Frame();
                    ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, false);
                    Frame();
                    Frame();
                    return true;
                }
            }
            return false;
        }

        EntityStorage Storage;
        WorldOutlinePanel Outline;
        EntityEditorPanel Editor;
    };

    Entity MakeNamed(EntityStorage& t_Storage, const StringView t_Name)
    {
        const Entity Made = t_Storage.Create();
        t_Storage.Add<NameComponent>(Made).Name = Name(t_Name);
        return Made;
    }

    /** A component that can be turned off. */
    struct Stunned
    {
        static constexpr ComponentInfo Component{.Name = "Test.Stunned", .Storage = ComponentStorage::Enableable};
        int32 Seconds = 3;
    };

    class EmptyGame final : public Game
    {
    public:
        void Init(EntityStorage&) override {}
        void Register(ModuleRegistration& t_Modules) override
        {
            RegisterEngine(t_Modules);
            t_Modules.Component<Stunned>([](TypeBuilder<Stunned>& t_Type)
                                         { t_Type.Field("seconds", &Stunned::Seconds); });
        }
        void OnStartGame(EntityStorage&) override {}
        void OnStopGame(EntityStorage&) override {}
        void Shutdown(EntityStorage&) override {}
    };

    ImGuiID OutlineItem(const Entity t_Entity, const char* t_Label)
    {
        const int32 Index = static_cast<int32>(t_Entity.Index);
        const ImGuiID Seed = ImGui::FindWindowByName("World Outline")->ID;
        return ImHashStr(t_Label, 0, ImHashData(&Index, sizeof(Index), Seed));
    }
} // namespace

TEST_CASE("Editor: a name being typed goes to the entity it was typed for", "[editor]")
{
    Panels Ui;
    const Entity Alpha = MakeNamed(Ui.Storage, "Alpha");
    const Entity Beta = MakeNamed(Ui.Storage, "Beta");
    Ui.Outline.SetSelectedEntity(Alpha);
    Ui.Frame();
    Ui.Frame();

    Ui.Click("Entity Editor", ImGui::FindWindowByName("Entity Editor")->GetID("Name"));
    ImGui::GetIO().AddKeyEvent(ImGuiKey_End, true);
    Ui.Frame();
    ImGui::GetIO().AddKeyEvent(ImGuiKey_End, false);
    ImGui::GetIO().AddInputCharactersUTF8("X");
    Ui.Frame();
    Ui.Frame();

    // Select the other entity with the text box still open
    Ui.Click("World Outline", OutlineItem(Beta, "Beta"));
    Ui.Frame();

    REQUIRE(Ui.Outline.GetSelectedEntity() == Beta);
    CHECK(Ui.Storage.Get<NameComponent>(Beta).Name.ToView() == "Beta");
    CHECK(Ui.Storage.Get<NameComponent>(Alpha).Name.ToView() == "AlphaX");
}

TEST_CASE("Editor: a number being typed does not go to the next selected entity", "[editor]")
{
    Logger::Get().Init();
    Logger::GetCurrentConsole()->set_level(spdlog::level::off);
    Logger::GetCurrentLogFile()->set_level(spdlog::level::off);
    const std::shared_ptr<World> Level = std::make_shared<World>(std::make_shared<EmptyGame>());
    REQUIRE(Level->Init());
    EditorWidgets Widgets;

    Panels Ui;
    Ui.Editor.SetWorld(Level, &Widgets);
    const Entity Alpha = MakeNamed(Ui.Storage, "Alpha");
    const Entity Beta = MakeNamed(Ui.Storage, "Beta");
    Ui.Storage.Add<Transform>(Alpha);
    Ui.Storage.Add<Transform>(Beta);
    Ui.Outline.SetSelectedEntity(Alpha);
    Ui.Frame();
    Ui.Frame();

    const ImGuiWindow* Window = ImGui::FindWindowByName("Entity Editor");
    const ImGuiID Header = ImHashStr("Transform", 0, ImHashStr("Transform", 0, Window->ID));
    Ui.Click("Entity Editor", Header);

    // Double click down the panel until a number field opens for text
    ImGuiIO& Io = ImGui::GetIO();
    for (float Y = Window->Pos.y + 90.0f; Y < Window->Pos.y + Window->Size.y && !Io.WantTextInput; Y += 8.0f)
    {
        Io.AddMousePosEvent(Window->Pos.x + 80.0f, Y);
        Ui.Frame();
        for (int32 Click = 0; Click < 2; ++Click)
        {
            Io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
            Ui.Frame();
            Io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
            Ui.Frame();
        }
        Ui.Frame();
    }
    REQUIRE(Io.WantTextInput);
    Io.AddInputCharactersUTF8("7");
    Ui.Frame();
    Ui.Frame();

    const Transform Before = Ui.Storage.Get<Transform>(Beta);
    Ui.Click("World Outline", OutlineItem(Beta, "Beta"));
    Ui.Frame();

    REQUIRE(Ui.Outline.GetSelectedEntity() == Beta);
    const Transform& After = Ui.Storage.Get<Transform>(Beta);
    CHECK(After.Position == Before.Position);
    CHECK(After.Rotation == Before.Rotation);
    CHECK(After.Scale == Before.Scale);
    const Transform& Typed = Ui.Storage.Get<Transform>(Alpha);
    INFO("Alpha " << Typed.Position.x << " " << Typed.Position.y << " " << Typed.Position.z);
    CHECK((Typed.Position != Before.Position || Typed.Rotation != Before.Rotation || Typed.Scale != Before.Scale));
}

TEST_CASE("Editor: the Entity Editor keeps Parent and Children in step", "[editor]")
{
    Logger::Get().Init();
    Logger::GetCurrentConsole()->set_level(spdlog::level::off);
    Logger::GetCurrentLogFile()->set_level(spdlog::level::off);
    const std::shared_ptr<World> Level = std::make_shared<World>(std::make_shared<EmptyGame>());
    REQUIRE(Level->Init());
    EditorWidgets Widgets;

    Panels Ui;
    Ui.Editor.SetWorld(Level, &Widgets);
    const Entity Root = MakeNamed(Ui.Storage, "Root");
    const Entity Child = MakeNamed(Ui.Storage, "Child");
    REQUIRE(HierarchyUtil::SetParent(Ui.Storage, Child, Root));

    const auto RemoveButton = [](const char* t_Type)
    {
        return ImHashStr("-", 0, ImHashStr(t_Type, 0, ImGui::FindWindowByName("Entity Editor")->ID));
    };
    const auto Select = [&Ui](const Entity t_Entity)
    {
        Ui.Outline.SetSelectedEntity(t_Entity);
        Ui.Frame();
        Ui.Frame();
    };

    SECTION("Removing Parent detaches the child")
    {
        Select(Child);
        REQUIRE(Ui.TryClick(ImGui::FindWindowByName("Entity Editor"), RemoveButton("Parent"), 14.0f));
        CHECK_FALSE(Ui.Storage.Has<Parent>(Child));
        CHECK_FALSE(Ui.Storage.Has<Children>(Root));
    }
    SECTION("Children has no remove button")
    {
        Select(Root);
        CHECK_FALSE(Ui.TryClick(ImGui::FindWindowByName("Entity Editor"), RemoveButton("Children"), 14.0f));
        CHECK(Ui.Storage.Has<Children>(Root));
    }
    SECTION("Parent is not a component to add")
    {
        Select(Root);
        Ui.Click("Entity Editor", ImGui::FindWindowByName("Entity Editor")->GetID("+ Add Component"));
        REQUIRE(ImGui::GetCurrentContext()->OpenPopupStack.Size == 1);
        const ImGuiWindow* Popup = ImGui::GetCurrentContext()->OpenPopupStack[0].Window;
        CHECK_FALSE(Ui.TryClick(Popup, ImHashStr("Parent", 0, Popup->ID), 20.0f));
        CHECK_FALSE(Ui.Storage.Has<Parent>(Root));
    }
}

TEST_CASE("Editor: the check box of an Enableable component turns it off and on", "[editor]")
{
    Logger::Get().Init();
    Logger::GetCurrentConsole()->set_level(spdlog::level::off);
    Logger::GetCurrentLogFile()->set_level(spdlog::level::off);
    const std::shared_ptr<World> Level = std::make_shared<World>(std::make_shared<EmptyGame>());
    REQUIRE(Level->Init());
    EditorWidgets Widgets;

    Panels Ui;
    Ui.Editor.SetWorld(Level, &Widgets);
    const Entity Target = MakeNamed(Ui.Storage, "Target");
    Ui.Storage.Add<Stunned>(Target);
    Ui.Outline.SetSelectedEntity(Target);
    Ui.Frame();
    Ui.Frame();

    const ImGuiWindow* Window = ImGui::FindWindowByName("Entity Editor");
    const ImGuiID Box = ImHashStr("##enabled", 0, ImHashStr("Test.Stunned", 0, Window->ID));
    REQUIRE(Ui.TryClick(Window, Box, 36.0f));
    CHECK_FALSE(Ui.Storage.IsEnabled<Stunned>(Target));
    CHECK(Ui.Storage.Has<Stunned>(Target));
    REQUIRE(Ui.TryClick(Window, Box, 36.0f));
    CHECK(Ui.Storage.IsEnabled<Stunned>(Target));
}
