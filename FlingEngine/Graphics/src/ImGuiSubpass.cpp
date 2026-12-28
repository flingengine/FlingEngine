// Only built with ImGui. VulkanApp creates this subpass only when WITH_IMGUI is on.
#if WITH_IMGUI

#include "CommandBuffer.h"
#include "Components/Transform.h"
#include "FirstPersonCamera.h"
#include "FlingIntegers.h"
#include "FlingVulkan.h"
#include "FlingWindow.h"
#include "FrameBuffer.h"
#include "GraphicsHelpers.h"
#include "IDebugUI.h"
#include "ImGuiInputBinding.hpp"
#include "ImGuiSubpass.h"
#include "Logger.h"
#include "LogicalDevice.h"
#include "MeshRenderer.h"
#include "PhyscialDevice.h"
#include "Shaders/imgui/ui.h"
#include "SwapChain.h"
#include "VulkanApp.h"
#include "VulkanAppState.h"

#include <algorithm>
#include <cstddef>
#include <imgui.h>

namespace Fling
{
    namespace Ui = Shaders::imgui::ui;

    namespace
    {
        PipelineState UiState()
        {
            // The color is 4 bytes in memory and a vec4 in the shader
            static constexpr VertexField Fields[] = {
                {0, VK_FORMAT_R32G32_SFLOAT, offsetof(ImDrawVert, pos)},
                {1, VK_FORMAT_R32G32_SFLOAT, offsetof(ImDrawVert, uv)},
                {2, VK_FORMAT_R8G8B8A8_UNORM, offsetof(ImDrawVert, col)},
            };
            static constexpr VertexLayout Vertices = {sizeof(ImDrawVert), Fields};
            return {.Cull = VK_CULL_MODE_NONE,
                    .DepthTest = false,
                    .DepthWrite = false,
                    .Blend = PipelineState::AlphaBlend(),
                    .Vertices = &Vertices};
        }
    } // namespace

    ImGuiSubpass::ImGuiSubpass(const LogicalDevice* t_Dev,
                               const Swapchain* t_Swap,
                               Fling::EntityStorage& t_reg,
                               FlingWindow* t_Window,
                               VkRenderPass t_GlobalRenderPass,
                               std::shared_ptr<Fling::IDebugUI> t_DebugUI,
                               std::shared_ptr<ShaderProgram> t_Program)
        : Subpass(t_Dev, t_Swap, std::move(t_Program)),
          m_EditorStorage(&t_reg),
          m_Window(t_Window),
          m_DebugUI(t_DebugUI),
          m_GlobalRenderPass(t_GlobalRenderPass)
    {
        assert(m_Window);

        // Set the clear values for the G Buffer
        m_ClearValues.resize(2);
        m_ClearValues[0].color = {0.0f, 0.0f, 0.0f, 0.2F};
        m_ClearValues[1].depthStencil = {1.0f, ~0U};

        // Initialize ImGui
        if (!ImGui::GetCurrentContext())
        {
            ImGui::CreateContext();
        }

        // Chain ImGui's GLFW callbacks onto the window
        InternalImGui::SetImGuiCallbacks(m_Window);

        PrepareResources();

        PrepImGuiStyleSettings();
    }

    ImGuiSubpass::~ImGuiSubpass()
    {
        ImGui::DestroyContext();

        VkDevice logicalDevice = m_Device->GetVkDevice();

        vkDestroyImage(logicalDevice, m_fontImage, nullptr);
        vkDestroyImageView(logicalDevice, m_fontImageView, nullptr);
        vkFreeMemory(logicalDevice, m_fontMemory, nullptr);
        vkDestroySampler(logicalDevice, m_sampler, nullptr);
    }

    void ImGuiSubpass::Draw(CommandBuffer& t_CmdBuf,
                            uint32 t_ActiveFrameInFlight,
                            const RenderSnapshot& t_Snapshot,
                            float DeltaTime)
    {
        InternalImGui::UpdateImGuiIO(m_Window);

        ImGui::NewFrame();
        InternalImGui::UpdateInputCapture();

        (void)t_Snapshot;
        if (m_DebugUI)
        {
            // The editor is the one part of the renderer that changes the world
            m_DebugUI->Draw(*m_EditorStorage, DeltaTime);
        }

        ImGui::Render();

        UpdateUniforms();

        BuildCommandBuffer(t_CmdBuf.GetHandle());
    }

    void ImGuiSubpass::BuildCommandBuffer(VkCommandBuffer t_commandBuffer)
    {
        ImGuiIO& io = ImGui::GetIO();

        m_Program->BindSet(t_commandBuffer, m_descriptorSet);
        m_GraphicsPipeline->Bind(t_commandBuffer);

        // The viewport is in framebuffer pixels. ImGui's coordinates are in screen coordinates,
        // which differ when the display is scaled.
        const ImVec2 fbScale = io.DisplayFramebufferScale;
        float displayWidth = io.DisplaySize.x * fbScale.x;
        float displayHeight = io.DisplaySize.y * fbScale.y;
        // for minimizing screen
        displayWidth = displayWidth ? displayWidth : .0001f;
        displayHeight = displayHeight ? displayHeight : .0001f;

        VkViewport viewport = Initializers::Viewport(displayWidth, displayHeight, 0.0f, 1.0f);
        vkCmdSetViewport(t_commandBuffer, 0, 1, &viewport);

        // UI scale and translate via push constants
        m_Program->Push(t_commandBuffer,
                        Ui::PushConstants{.scale = glm::vec2(2.0f / io.DisplaySize.x, 2.0f / io.DisplaySize.y),
                                          .translate = glm::vec2(-1.0f)});

        // Render commands
        ImDrawData* imDrawData = ImGui::GetDrawData();
        uint32 vertexOffset = 0;
        uint32 indexOffset = 0;

        if (imDrawData->CmdListsCount > 0)
        {
            VkDeviceSize offsets[1] = {0};
            vkCmdBindVertexBuffers(t_commandBuffer, 0, 1, &m_vertexBuffer[FrameSync::Slot()]->GetVkBuffer(), offsets);

            vkCmdBindIndexBuffer(
                t_commandBuffer, m_indexBuffer[FrameSync::Slot()]->GetVkBuffer(), 0, VK_INDEX_TYPE_UINT16);

            for (int32 i = 0; i < imDrawData->CmdListsCount; ++i)
            {
                const ImDrawList* cmd_list = imDrawData->CmdLists[i];
                for (int32 j = 0; j < cmd_list->CmdBuffer.Size; ++j)
                {
                    const ImDrawCmd* pcmd = &cmd_list->CmdBuffer[j];
                    const float clipMinX = std::max(pcmd->ClipRect.x * fbScale.x, 0.0f);
                    const float clipMinY = std::max(pcmd->ClipRect.y * fbScale.y, 0.0f);
                    const float clipMaxX = std::min(pcmd->ClipRect.z * fbScale.x, displayWidth);
                    const float clipMaxY = std::min(pcmd->ClipRect.w * fbScale.y, displayHeight);
                    if (clipMaxX <= clipMinX || clipMaxY <= clipMinY)
                    {
                        indexOffset += pcmd->ElemCount;
                        continue;
                    }
                    VkRect2D scissorRect;
                    scissorRect.offset.x = (int32)clipMinX;
                    scissorRect.offset.y = (int32)clipMinY;
                    scissorRect.extent.width = (uint32)(clipMaxX - clipMinX);
                    scissorRect.extent.height = (uint32)(clipMaxY - clipMinY);
                    vkCmdSetScissor(t_commandBuffer, 0, 1, &scissorRect);
                    vkCmdDrawIndexed(t_commandBuffer, pcmd->ElemCount, 1, indexOffset, vertexOffset, 0);
                    indexOffset += pcmd->ElemCount;
                }

                vertexOffset += cmd_list->VtxBuffer.Size;
            }
        }
    }

    void ImGuiSubpass::CreateDescriptorSets()
    {
        m_descriptorSet = AllocateSets(1)[0];
        m_Program->Write(m_descriptorSet, Ui::Bindings{.fontSampler = {m_sampler, m_fontImageView}});
    }

    void ImGuiSubpass::CreateFontImage()
    {
        ImGuiIO& io = ImGui::GetIO();
        unsigned char* fontData;
        int texWidth;
        int texHeight;
        VkDevice logicalDevice = m_Device->GetVkDevice();
        io.Fonts->GetTexDataAsRGBA32(&fontData, &texWidth, &texHeight);
        VkDeviceSize uploadSize = texWidth * texHeight * 4 * sizeof(char);

        Fling::GraphicsHelpers::CreateVkImage(logicalDevice,
                                              texWidth,
                                              texHeight,
                                              VK_FORMAT_R8G8B8A8_UNORM,
                                              VK_IMAGE_TILING_OPTIMAL,
                                              VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                              VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                                              m_fontImage,
                                              m_fontMemory);

        m_fontImageView =
            Fling::GraphicsHelpers::CreateVkImageView(m_fontImage, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT);

        Buffer stagingBuffer = Buffer(uploadSize,
                                      VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                      fontData);

        // Copy buffer data to font image
        VkCommandBuffer copycmd = GraphicsHelpers::BeginSingleTimeCommands();

        GraphicsHelpers::SetImageLayout(copycmd,
                                        m_fontImage,
                                        VK_IMAGE_ASPECT_COLOR_BIT,
                                        VK_IMAGE_LAYOUT_UNDEFINED,
                                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                        VK_PIPELINE_STAGE_HOST_BIT,
                                        VK_PIPELINE_STAGE_TRANSFER_BIT);

        // Copy
        VkBufferImageCopy bufferCopyRegion = {};
        bufferCopyRegion.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        bufferCopyRegion.imageSubresource.layerCount = 1;
        bufferCopyRegion.imageExtent.width = texWidth;
        bufferCopyRegion.imageExtent.height = texHeight;
        bufferCopyRegion.imageExtent.depth = 1;

        vkCmdCopyBufferToImage(copycmd,
                               stagingBuffer.GetVkBuffer(),
                               m_fontImage,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               1,
                               &bufferCopyRegion);

        GraphicsHelpers::SetImageLayout(copycmd,
                                        m_fontImage,
                                        VK_IMAGE_ASPECT_COLOR_BIT,
                                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                        VK_PIPELINE_STAGE_TRANSFER_BIT,
                                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

        GraphicsHelpers::EndSingleTimeCommands(copycmd);

        Fling::GraphicsHelpers::CreateVkSampler(VK_FILTER_LINEAR,
                                                VK_FILTER_LINEAR,
                                                VK_SAMPLER_MIPMAP_MODE_LINEAR,
                                                VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                                VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                                VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
                                                VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE,
                                                m_sampler);
    }

    void ImGuiSubpass::CreateGraphicsPipeline()
    {
        CreateFontImage();
        SetPipeline(UiState(), m_GlobalRenderPass);
    }

    void ImGuiSubpass::OnSwapchainResized()
    {
        m_GlobalRenderPass = VulkanApp::Get().GetState().m_RenderPass;
        SetPipeline(UiState(), m_GlobalRenderPass);
    }

    void ImGuiSubpass::CleanUp()
    {
        // Do we need this?
    }

    void ImGuiSubpass::PrepImGuiStyleSettings()
    {
        // Color scheme
        ImGuiStyle& style = ImGui::GetStyle();
        style.Colors[ImGuiCol_TitleBg] = ImVec4(1.0f, 0.0f, 0.0f, 0.6f);
        style.Colors[ImGuiCol_TitleBgActive] = ImVec4(1.0f, 0.0f, 0.0f, 0.8f);
        style.Colors[ImGuiCol_MenuBarBg] = ImVec4(1.0f, 0.0f, 0.0f, 0.4f);
        style.Colors[ImGuiCol_Header] = ImVec4(1.0f, 0.0f, 0.0f, 0.4f);
        style.Colors[ImGuiCol_CheckMark] = ImVec4(0.0f, 1.0f, 0.0f, 1.0f);
        // Dimensions
        ImGuiIO& io = ImGui::GetIO();
        io.DisplaySize = ImVec2((float)m_Window->GetWindowWidth(), (float)m_Window->GetWindowHeight());
        io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);
        if (io.DisplaySize.x > 0.0f && io.DisplaySize.y > 0.0f)
        {
            io.DisplayFramebufferScale = ImVec2((float)m_Window->GetFramebufferWidth() / io.DisplaySize.x,
                                                (float)m_Window->GetFramebufferHeight() / io.DisplaySize.y);
        }
    }

    void ImGuiSubpass::PrepareResources()
    {
        // Create vert and index buffers for use with imgui geometry
        for (uint32 f = 0; f < FrameSync::FramesInFlight; ++f)
        {
            m_indexBuffer[f] = std::make_unique<Buffer>();
            m_vertexBuffer[f] = std::make_unique<Buffer>();
        }
    }

    void ImGuiSubpass::UpdateUniforms()
    {
        ImDrawData* imDrawData = ImGui::GetDrawData();
        const uint32 Slot = FrameSync::Slot();

        VkDeviceSize vertexBufferSize = imDrawData->TotalVtxCount * sizeof(ImDrawVert);
        VkDeviceSize indexBufferSize = imDrawData->TotalIdxCount * sizeof(ImDrawIdx);

        if ((vertexBufferSize == 0) || (indexBufferSize == 0))
        {
            return;
        }

        if ((m_vertexBuffer[Slot]->GetVkBuffer() == VK_NULL_HANDLE) ||
            (m_vertexCount[Slot] != imDrawData->TotalVtxCount))
        {
            m_vertexBuffer[Slot]->UnmapMemory();
            m_vertexBuffer[Slot]->Release();

            m_vertexBuffer[Slot]->CreateBuffer(
                vertexBufferSize, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, true);
            m_vertexCount[Slot] = imDrawData->TotalVtxCount;
            m_vertexBuffer[Slot]->MapMemory();
        }

        if ((m_indexBuffer[Slot]->GetVkBuffer() == VK_NULL_HANDLE) || (m_indexCount[Slot] < imDrawData->TotalIdxCount))
        {
            m_indexBuffer[Slot]->UnmapMemory();
            m_indexBuffer[Slot]->Release();

            m_indexBuffer[Slot]->CreateBuffer(
                indexBufferSize, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, true);
            m_indexCount[Slot] = imDrawData->TotalIdxCount;
            m_indexBuffer[Slot]->MapMemory();
        }

        ImDrawVert* vtxDst = (ImDrawVert*)m_vertexBuffer[Slot]->m_MappedMem;
        ImDrawIdx* idxDst = (ImDrawIdx*)m_indexBuffer[Slot]->m_MappedMem;

        for (int n = 0; n < imDrawData->CmdListsCount; ++n)
        {
            const ImDrawList* cmd_list = imDrawData->CmdLists[n];
            memcpy(vtxDst, cmd_list->VtxBuffer.Data, cmd_list->VtxBuffer.Size * sizeof(ImDrawVert));
            memcpy(idxDst, cmd_list->IdxBuffer.Data, cmd_list->IdxBuffer.Size * sizeof(ImDrawIdx));
            vtxDst += cmd_list->VtxBuffer.Size;
            idxDst += cmd_list->IdxBuffer.Size;
        }

        m_vertexBuffer[Slot]->Flush(VK_WHOLE_SIZE, 0);
        m_indexBuffer[Slot]->Flush(VK_WHOLE_SIZE, 0);
    }
} // namespace Fling

#endif // WITH_IMGUI
