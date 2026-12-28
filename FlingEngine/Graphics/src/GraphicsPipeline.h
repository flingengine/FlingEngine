#pragma once

#include "FlingVulkan.h"
#include "FrameSync.h"
#include "ShaderProgram.h"

#include <memory>
#include <span>
#include <vector>

namespace Fling
{
    /** Where one vertex input of a shader is in the memory of a vertex, and in which format */
    struct VertexField
    {
        /** layout(location = N) in the vertex shader */
        uint32 Location;
        VkFormat Format;
        uint32 Offset;
    };

    /**
     * The layout of a vertex type. A vertex type states it once, with every field it has, and each program takes the
     * fields that it reads.
     */
    struct VertexLayout
    {
        uint32 Stride = 0;
        std::span<const VertexField> Fields;
    };

    /**
     * Everything about a graphics pipeline that its shaders do not say. A pass gives it when it makes its
     * GraphicsPipeline. The viewport and the scissor are always dynamic.
     */
    struct PipelineState
    {
        VkCullModeFlags Cull = VK_CULL_MODE_BACK_BIT;
        VkFrontFace FrontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        VkPolygonMode Fill = VK_POLYGON_MODE_FILL;
        VkPrimitiveTopology Topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        bool DepthTest = true;
        bool DepthWrite = true;
        VkCompareOp DepthCompare = VK_COMPARE_OP_LESS_OR_EQUAL;

        /** The blend of every color output. The default writes the color with no blend. */
        VkPipelineColorBlendAttachmentState Blend = Opaque();

        /** False: only the vertex stage, for a pass that writes depth alone */
        bool FragmentStage = true;
        /** The render pass has no color attachment */
        bool DepthOnly = false;
        /** Pushes the depth away from the camera, more on a slope (a shadow map). 0 and 0: no bias */
        float DepthBiasConstant = 0.0f;
        float DepthBiasSlope = 0.0f;

        /** Needed only when the vertex shader has inputs. It must live as long as the pipeline (a static table). */
        const VertexLayout* Vertices = nullptr;

        static VkPipelineColorBlendAttachmentState Opaque();
        /** The new color over the old one, by its alpha */
        static VkPipelineColorBlendAttachmentState AlphaBlend();
        /** The new color, already multiplied by its alpha, over the old one */
        static VkPipelineColorBlendAttachmentState PremultipliedBlend();
        /** Brighter by the new color, and never over 1: black changes nothing */
        static VkPipelineColorBlendAttachmentState ScreenBlend();
    };

    /** The pipeline of a graphics program with one PipelineState. Main (render) thread only. */
    class GraphicsPipeline
    {
    public:
        /**
         * @param t_Constants  A value for each of ProgramDesc::Constants (Constants::Bits), or empty for the defaults
         */
        GraphicsPipeline(std::shared_ptr<ShaderProgram> t_Program,
                         const PipelineState& t_State,
                         VkDevice t_Device,
                         std::vector<uint32> t_Constants = {});
        ~GraphicsPipeline();
        GraphicsPipeline(const GraphicsPipeline&) = delete;
        GraphicsPipeline& operator=(const GraphicsPipeline&) = delete;

        /**
         * Make the pipeline for a render pass, or make it again for a new one or for new shader code. The old pipeline
         * goes when the frames that use it are done. Command buffers that hold it must be recorded again.
         *
         * @return False, with the reason in t_OutError, when it cannot be made. The old pipeline stays.
         */
        bool Build(VkRenderPass t_RenderPass, String& t_OutError);

        /** Build for the same render pass as the last time */
        bool Rebuild(String& t_OutError) { return Build(m_RenderPass, t_OutError); }

        void Bind(VkCommandBuffer t_Cmd) const;

        const std::shared_ptr<ShaderProgram>& GetProgram() const { return m_Program; }

        /**
         * The vertex inputs that a program reads, from the layout of the vertex type.
         *
         * @return False, with the reason in t_OutError, when the program reads an input that the layout does not have
         */
        static bool SelectInputs(const ProgramDesc& t_Desc,
                                 const VertexLayout* t_Layout,
                                 std::vector<VkVertexInputAttributeDescription>& t_Out,
                                 String& t_OutError);

    private:
        std::shared_ptr<ShaderProgram> m_Program;
        PipelineState m_State;
        VkDevice m_Device;
        std::vector<uint32> m_Constants;
        VkRenderPass m_RenderPass = VK_NULL_HANDLE;
        VkPipeline m_Pipeline = VK_NULL_HANDLE;
        RetireList<VkPipeline> m_Retired;
    };
} // namespace Fling
