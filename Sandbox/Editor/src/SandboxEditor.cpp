#if WITH_EDITOR

#include "Ecs/TypeRegistry.h"
#include "FirstPersonCamera.h"
#include "Logger.h"
#include "Misc/CommandLine.h"
#include "SandboxEditor.h"
#include "Strings/String.h"
#include "VulkanApp.h"
#include "World.h"

namespace Sandbox
{
    void SandboxEditor::Init(Fling::EntityStorage& t_Reg,
                             const std::shared_ptr<Fling::World>& t_World,
                             const std::shared_ptr<Fling::Game>& t_Game,
                             Fling::RunControls& t_Controls)
    {
        Fling::BaseEditor::Init(t_Reg, t_World, t_Game, t_Controls);
        m_DisplayGpuOptions = Fling::CommandLine::Get().GetValueAs<bool>("play", false);
    }

    void SandboxEditor::Draw(Fling::EntityStorage& t_Reg, float DeltaTime)
    {
        Fling::BaseEditor::Draw(t_Reg, DeltaTime);

        ImGui::Begin("Demo Info");
        // Set it up in a nice spot
        ImGui::SetWindowPos(ImVec2(0.0f, 500.0f), ImGuiCond_FirstUseEver);

        ImGui::Text("Press 'Play' to start, 'Esc' or 'Stop' to stop");
        ImGui::Text("Press 'M' to hide the mouse cursor");
        ImGui::Text("Press 'Space' to move lights around");
        ImGui::Text("Press 'T' to rotate the models");
        ImGui::Text("Press 'WASD' Move");
        ImGui::Text("Right Click and drag to rotate camera");
        ImGui::Text("Press 'F' to freeze the camera, 'G' for 2 s of stasis, '-' / '=' look speed");
        DrawCameraStatus();

        // Gamma correction settings
        float GammaLevel = Fling::VulkanApp::Get().GetCamera()->GetGamma();
        ImGui::SliderFloat("Gamma", &GammaLevel, .01f, 5.0f);
        Fling::VulkanApp::Get().GetCamera()->SetGamma(GammaLevel);

        // Exposure settings
        float ExposureSetting = Fling::VulkanApp::Get().GetCamera()->GetExposure();
        ImGui::SliderFloat("Exposure", &ExposureSetting, 0.0f, 100.0f);
        Fling::VulkanApp::Get().GetCamera()->SetExposure(ExposureSetting);

        ImGui::End();
    }

    void SandboxEditor::DrawCameraStatus()
    {
        // The frame side's copy (the mirror in Inline and Threaded play), which Sandbox.CameraStatus
        // wrote from published state this frame. It runs only in play. Read by reflection: the
        // editor is in the executable, and a hot reload can give the game's types a new layout.
        const std::shared_ptr<Fling::World> ShownWorld = OwningWorld();
        const Fling::TypeDesc* Type = ShownWorld->GetTypes().Find("CameraStatus");
        const Fling::FieldDesc* Mode = Type != nullptr ? Type->FindField("mode") : nullptr;
        const void* Status = Mode != nullptr && Mode->Size == sizeof(uint8) && ShownWorld->IsPlaying()
                                 ? Type->GetSingletonConst(ShownWorld->GetPresentedStorage())
                                 : nullptr;
        if (Status == nullptr)
        {
            return;
        }
        const int64 Value = *static_cast<const uint8*>(Mode->Address(Status));
        for (const Fling::EnumEntry& Entry : Mode->EnumEntries)
        {
            if (Entry.Value != Value || Entry.Name == "none")
            {
                continue;
            }
            const Fling::FieldDesc* Left = Entry.Name == "stasis" ? Type->FindField("stasisSecondsLeft") : nullptr;
            if (Left != nullptr && Left->Kind == Fling::FieldKind::Float)
            {
                ImGui::Text("Camera: stasis %.1f s", *static_cast<const float*>(Left->Address(Status)));
            }
            else
            {
                ImGui::Text("Camera: %s", Entry.Name.c_str());
            }
        }
    }

    void SandboxEditor::OnLoadLevel(Fling::String t_FileName)
    {
        F_LOG_TRACE("Load file {}", t_FileName);

        OwningWorld()->LoadLevelFile(t_FileName);
    }

    void SandboxEditor::OnSaveLevel(Fling::String t_FileName)
    {
        // File pop up to load the level file
        F_LOG_TRACE("Save to file {}", t_FileName);

        OwningWorld()->OutputLevelFile(t_FileName);
    }
} // namespace Sandbox

#endif // WITH_EDITOR