#include "GraphicsPipeline.h"

#include <algorithm>
#include <array>
#include <cassert>

namespace Fling
{
    VkPipelineColorBlendAttachmentState PipelineState::Opaque()
    {
        VkPipelineColorBlendAttachmentState Out = {};
        Out.colorWriteMask =
            VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        return Out;
    }

    VkPipelineColorBlendAttachmentState PipelineState::AlphaBlend()
    {
        VkPipelineColorBlendAttachmentState Out = Opaque();
        Out.blendEnable = VK_TRUE;
        Out.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        Out.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        Out.colorBlendOp = VK_BLEND_OP_ADD;
        Out.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        Out.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        Out.alphaBlendOp = VK_BLEND_OP_ADD;
        return Out;
    }

    VkPipelineColorBlendAttachmentState PipelineState::PremultipliedBlend()
    {
        VkPipelineColorBlendAttachmentState Out = AlphaBlend();
        Out.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        return Out;
    }

    VkPipelineColorBlendAttachmentState PipelineState::ScreenBlend()
    {
        VkPipelineColorBlendAttachmentState Out = Opaque();
        Out.blendEnable = VK_TRUE;
        Out.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
        Out.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
        Out.colorBlendOp = VK_BLEND_OP_ADD;
        Out.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
        Out.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        Out.alphaBlendOp = VK_BLEND_OP_ADD;
        return Out;
    }

    GraphicsPipeline::GraphicsPipeline(std::shared_ptr<ShaderProgram> t_Program,
                                       const PipelineState& t_State,
                                       const VkDevice t_Device,
                                       std::vector<uint32> t_Constants)
        : m_Program(std::move(t_Program)), m_State(t_State), m_Device(t_Device), m_Constants(std::move(t_Constants))
    {
        assert(m_Program && !m_Program->GetDesc().IsCompute());
    }

    GraphicsPipeline::~GraphicsPipeline()
    {
        m_Retired.ReleaseAll([this](const VkPipeline t_Old) { vkDestroyPipeline(m_Device, t_Old, nullptr); });
        vkDestroyPipeline(m_Device, m_Pipeline, nullptr);
    }

    void GraphicsPipeline::Bind(const VkCommandBuffer t_Cmd) const
    {
        vkCmdBindPipeline(t_Cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_Pipeline);
    }

    bool GraphicsPipeline::SelectInputs(const ProgramDesc& t_Desc,
                                        const VertexLayout* t_Layout,
                                        std::vector<VkVertexInputAttributeDescription>& t_Out,
                                        String& t_OutError)
    {
        t_Out.clear();
        for (const ShaderVarying& Input : t_Desc.Inputs)
        {
            const VertexField* Found = nullptr;
            for (const VertexField& Field : t_Layout != nullptr ? t_Layout->Fields : std::span<const VertexField>())
            {
                Found = Field.Location == Input.Location ? &Field : Found;
            }
            if (Found == nullptr)
            {
                t_OutError = "the vertex shader reads " + Input.Name + " at location " +
                             std::to_string(Input.Location) + ", which the vertices of this pass do not have";
                return false;
            }
            t_Out.push_back({Input.Location, 0, Found->Format, Found->Offset});
        }
        return true;
    }

    bool GraphicsPipeline::Build(const VkRenderPass t_RenderPass, String& t_OutError)
    {
        m_Retired.Release([this](const VkPipeline t_Old) { vkDestroyPipeline(m_Device, t_Old, nullptr); });
        const ProgramDesc& Desc = m_Program->GetDesc();

        std::vector<VkVertexInputAttributeDescription> Attributes;
        if (!SelectInputs(Desc, m_State.Vertices, Attributes, t_OutError))
        {
            t_OutError = Desc.Name + ": " + t_OutError;
            return false;
        }
        // A program with no inputs gets no vertex buffer. A pipeline that declares input that it is never given
        // reads unbound memory, and software drivers such as llvmpipe crash on it
        const VkVertexInputBindingDescription Vertices = {
            0, m_State.Vertices != nullptr ? m_State.Vertices->Stride : 0, VK_VERTEX_INPUT_RATE_VERTEX};
        VkPipelineVertexInputStateCreateInfo VertexInput = {};
        VertexInput.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        VertexInput.vertexBindingDescriptionCount = Attributes.empty() ? 0 : 1;
        VertexInput.pVertexBindingDescriptions = &Vertices;
        VertexInput.vertexAttributeDescriptionCount = static_cast<uint32>(Attributes.size());
        VertexInput.pVertexAttributeDescriptions = Attributes.data();

        VkPipelineInputAssemblyStateCreateInfo Assembly = {};
        Assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        Assembly.topology = m_State.Topology;

        VkPipelineViewportStateCreateInfo Viewport = {};
        Viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        Viewport.viewportCount = 1;
        Viewport.scissorCount = 1;

        VkPipelineRasterizationStateCreateInfo Raster = {};
        Raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        Raster.polygonMode = m_State.Fill;
        Raster.cullMode = m_State.Cull;
        Raster.frontFace = m_State.FrontFace;
        Raster.lineWidth = 1.0f;
        Raster.depthBiasEnable = m_State.DepthBiasConstant != 0.0f || m_State.DepthBiasSlope != 0.0f;
        Raster.depthBiasConstantFactor = m_State.DepthBiasConstant;
        Raster.depthBiasSlopeFactor = m_State.DepthBiasSlope;

        VkPipelineMultisampleStateCreateInfo Samples = {};
        Samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        Samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        VkPipelineDepthStencilStateCreateInfo Depth = {};
        Depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        Depth.depthTestEnable = m_State.DepthTest ? VK_TRUE : VK_FALSE;
        Depth.depthWriteEnable = m_State.DepthWrite ? VK_TRUE : VK_FALSE;
        Depth.depthCompareOp = m_State.DepthCompare;

        // Every color output of the shader needs a blend state: without one nothing is written to it
        const std::vector<VkPipelineColorBlendAttachmentState> Blends(m_State.DepthOnly ? 0 : Desc.Outputs.size(),
                                                                      m_State.Blend);
        VkPipelineColorBlendStateCreateInfo Blend = {};
        Blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        Blend.attachmentCount = static_cast<uint32>(Blends.size());
        Blend.pAttachments = Blends.data();

        constexpr std::array<VkDynamicState, 2> DynamicStates = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo Dynamic = {};
        Dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        Dynamic.dynamicStateCount = static_cast<uint32>(DynamicStates.size());
        Dynamic.pDynamicStates = DynamicStates.data();

        const ShaderProgram::Stages Stages(*m_Program, m_Constants);
        VkGraphicsPipelineCreateInfo Info = {};
        Info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        std::vector<VkPipelineShaderStageCreateInfo> Used;
        for (const VkPipelineShaderStageCreateInfo& Each : Stages.Infos())
        {
            if (m_State.FragmentStage || Each.stage != VK_SHADER_STAGE_FRAGMENT_BIT)
            {
                Used.push_back(Each);
            }
        }
        Info.stageCount = static_cast<uint32>(Used.size());
        Info.pStages = Used.data();
        Info.pVertexInputState = &VertexInput;
        Info.pInputAssemblyState = &Assembly;
        Info.pViewportState = &Viewport;
        Info.pRasterizationState = &Raster;
        Info.pMultisampleState = &Samples;
        Info.pDepthStencilState = &Depth;
        Info.pColorBlendState = &Blend;
        Info.pDynamicState = &Dynamic;
        Info.layout = m_Program->GetPipelineLayout();
        Info.renderPass = t_RenderPass;

        VkPipeline Pipeline = VK_NULL_HANDLE;
        if (vkCreateGraphicsPipelines(m_Device, VK_NULL_HANDLE, 1, &Info, nullptr, &Pipeline) != VK_SUCCESS)
        {
            t_OutError = Desc.Name + ": the driver cannot make its pipeline";
            return false;
        }
        if (m_Pipeline != VK_NULL_HANDLE)
        {
            m_Retired.Add(m_Pipeline);
        }
        m_Pipeline = Pipeline;
        m_RenderPass = t_RenderPass;
        return true;
    }
} // namespace Fling
