#include "FlingPaths.h"
#include "FrameUploader.h"
#include "GpuMaterial.h"
#include "Logger.h"
#include "MaterialParams.h"
#include "ShaderBindings.h"
#include "Texture.h"

#include <algorithm>
#include <cstring>
#include <filesystem>

namespace Fling
{
    namespace
    {
        constexpr const char* MissingTexture = "Textures/DefaultTexture.png";
    }

    GpuMaterial::~GpuMaterial()
    {
        // The device is idle. Vulkan ignores a null handle
        m_RetiredPools.ReleaseAll([this](const VkDescriptorPool t_Pool)
                                  { vkDestroyDescriptorPool(m_Device, t_Pool, nullptr); });
        vkDestroyDescriptorPool(m_Device, m_Pool, nullptr);
    }

    bool GpuMaterial::Update(SurfaceLibrary& t_Surfaces, FrameUploader& t_Uploader)
    {
        m_RetiredPools.Release([this](const VkDescriptorPool t_Pool)
                               { vkDestroyDescriptorPool(m_Device, t_Pool, nullptr); });
        m_RetiredBuffers.Release([](std::unique_ptr<Buffer>& t_Buffer) { t_Buffer.reset(); });

        if (m_Surface == nullptr || m_Surface->Name != m_Material->GetSurface())
        {
            m_Surface = t_Surfaces.Get(m_Material->GetSurface());
            m_SurfaceVersion = 0;
        }
        const bool bNewSet =
            m_SurfaceVersion != m_Surface->Version || m_BindingVersion != m_Material->GetBindingVersion();
        if (bNewSet)
        {
            MakeSet();
        }
        if (bNewSet || m_ParamVersion != m_Material->GetParamVersion())
        {
            UploadParams(t_Uploader);
        }
        m_SurfaceVersion = m_Surface->Version;
        m_BindingVersion = m_Material->GetBindingVersion();
        m_ParamVersion = m_Material->GetParamVersion();
        return bNewSet;
    }

    void GpuMaterial::MakeSet()
    {
        // A frame on the GPU can still use the old ones
        if (m_Pool != VK_NULL_HANDLE)
        {
            m_RetiredPools.Add(m_Pool);
        }
        if (m_Params)
        {
            m_RetiredBuffers.Add(std::move(m_Params));
        }
        m_Pool = VK_NULL_HANDLE;
        m_Set = VK_NULL_HANDLE;

        const ShaderProgram& Program = *m_Surface->Program;
        const std::vector<ShaderBinding> Bindings = Program.GetDesc().BindingsOf(1);
        if (Bindings.empty())
        {
            return;
        }
        m_Pool = Program.CreatePool(1, 1);
        m_Set = Program.AllocateSet(m_Pool, 1);

        DescriptorWriter Writer;
        for (const ShaderBinding& Each : Bindings)
        {
            if (Each.Kind == BindingKind::UniformBuffer)
            {
                m_Params =
                    std::make_unique<Buffer>(Each.ElementSize,
                                             VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                             VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                Writer.AddUniform(Each.Binding, {m_Params->GetVkBuffer(), 0, m_Params->GetSize()});
            }
            else
            {
                Writer.Add(Each.Binding, SampledRef(TextureFor(Each.Name)));
            }
        }
        Writer.Flush(m_Device, m_Set);

        if (!m_Surface->IsFallback)
        {
            for (const auto& [Name, Path] : m_Material->GetTextures())
            {
                if (std::ranges::find(Bindings, Name, &ShaderBinding::Name) == Bindings.end())
                {
                    F_LOG_ERROR("{}: {} has no texture {}", m_Material->GetAssetPath(), m_Surface->Name, Name);
                }
            }
        }
    }

    VkDescriptorImageInfo GpuMaterial::TextureFor(const StringView t_Name) const
    {
        const auto Found = m_Material->GetTextures().find(t_Name);
        AssetPath Path(MissingTexture);
        std::error_code Error;
        if (Found == m_Material->GetTextures().end() || Found->second.empty())
        {
            F_LOG_WARN("{}: texture {} of {} has no file, so a default texture is used",
                       m_Material->GetAssetPath(),
                       t_Name,
                       m_Surface->Name);
        }
        else if (const AssetPath Wanted(Found->second); !std::filesystem::is_regular_file(
                     PathFromUtf8(FlingPaths::EngineAssetsDir() + "/" + Wanted.GetText()), Error))
        {
            F_LOG_ERROR("{}: there is no file {} for texture {}, so a default texture is used",
                        m_Material->GetAssetPath(),
                        Wanted,
                        t_Name);
        }
        else
        {
            Path = Wanted;
        }
        const std::shared_ptr<Texture> Loaded = Texture::Create(Path);
        return m_Material->IsColorTexture(t_Name) ? Loaded->GetColorDescriptorInfo() : *Loaded->GetDescriptorInfo();
    }

    void GpuMaterial::UploadParams(FrameUploader& t_Uploader)
    {
        std::vector<String> Problems;
        if (const ShaderStruct* Block = MaterialParams::FindBlock(m_Surface->Program->GetDesc()))
        {
            const std::vector<uint8> Bytes = MaterialParams::Pack(*Block, m_Material->GetParams(), Problems);
            std::memcpy(t_Uploader.Stage(*m_Params, 0, Bytes.size()), Bytes.data(), Bytes.size());
        }
        else
        {
            for (const auto& [Name, Values] : m_Material->GetParams())
            {
                Problems.push_back("the surface has no parameter " + Name);
            }
        }
        if (m_Surface->IsFallback)
        {
            return;
        }
        String Text;
        for (const String& Each : Problems)
        {
            Text += "\n  " + Each;
        }
        if (!Text.empty() && Text != m_Problems)
        {
            F_LOG_ERROR("{} does not fit {}:{}", m_Material->GetAssetPath(), m_Surface->Name, Text);
        }
        m_Problems = std::move(Text);
    }
} // namespace Fling
