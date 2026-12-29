#include "Logger.h"
#include "Material.h"
#include "ResourceManager.h"

#include <algorithm>
#include <array>
#include <utility>

namespace Fling
{
    namespace
    {
        constexpr auto TypeNames = std::to_array<std::pair<StringView, Material::Type>>({
            {"DEFAULT", Material::Type::Default},
            {"CUBEMAP", Material::Type::Cubemap},
            {"REFLECTION", Material::Type::Reflection},
            {"DEBUG", Material::Type::Debug},
        });
    } // namespace

    std::shared_ptr<Fling::Material> Material::Create(const AssetPath& t_Path)
    {
        return ResourceManager::LoadResource<Fling::Material>(t_Path);
    }

    std::shared_ptr<Fling::Material> Material::GetDefaultMat()
    {
        return Material::Create(AssetPath("Materials/Default.mat"));
    }

    Material::Material(const AssetPath& t_Path) : JsonFile(t_Path)
    {
        ReadValues();
    }

    bool Material::Reload()
    {
        Json Data;
        if (!Data.LoadFromFile(GetFilepathReleativeToAssets()) || !Data.IsObject())
        {
            F_LOG_ERROR("{} is not valid JSON: the material keeps its last values", GetAssetPath());
            return false;
        }
        m_JsonData = std::move(Data);
        ReadValues();
        return true;
    }

    void Material::ReadValues()
    {
        ++m_ParamVersion;
        ++m_BindingVersion;
        m_Params.clear();
        m_Textures.clear();
        ReadLight();
        m_Type = GetTypeFromStr(m_JsonData.GetString("pipeline", "DEFAULT"));
        m_Surface = AssetPath(m_JsonData.GetString("surface", DefaultSurface)).GetText();

        // The textures of the default surface can be keys of the file itself, as in files older than surfaces
        for (const char* Key : {"albedo", "normal", "metal", "rough"})
        {
            if (m_JsonData.IsString(Key))
            {
                m_Textures[Key] = m_JsonData.GetString(Key);
            }
        }
        m_ColorSpaces.clear();
        const Json Spaces = m_JsonData.Get("colorSpace");
        for (const String& Key : Spaces.Keys())
        {
            const String Space = Spaces.GetString(Key);
            if (Space == "srgb" || Space == "linear")
            {
                m_ColorSpaces[Key] = Space == "srgb";
            }
            else
            {
                F_LOG_ERROR("{}: the color space of {} is \"srgb\" or \"linear\"", GetAssetPath(), Key);
            }
        }
        const Json Files = m_JsonData.Get("textures");
        for (const String& Key : Files.Keys())
        {
            if (Files.IsString(Key))
            {
                m_Textures[Key] = Files.GetString(Key);
            }
            else
            {
                F_LOG_ERROR("{}: texture {} is not the path of a file", GetAssetPath(), Key);
            }
        }
        const Json Values = m_JsonData.Get("params");
        for (const String& Key : Values.Keys())
        {
            if (std::vector<double> Numbers; Values.GetNumbers(Key, Numbers))
            {
                m_Params[Key] = std::move(Numbers);
            }
            else
            {
                F_LOG_ERROR("{}: parameter {} is not a number or a list of numbers", GetAssetPath(), Key);
            }
        }
    }

    bool Material::IsColorTexture(const StringView t_Name) const
    {
        if (const auto Said = m_ColorSpaces.find(t_Name); Said != m_ColorSpaces.end())
        {
            return Said->second;
        }
        String Lower(t_Name);
        std::ranges::transform(Lower,
                               Lower.begin(),
                               [](const char t_C)
                               { return t_C >= 'A' && t_C <= 'Z' ? static_cast<char>(t_C - 'A' + 'a') : t_C; });
        for (const StringView Data : {"normal", "metal", "rough", "height", "mask", "occlusion"})
        {
            if (Lower.find(Data) != String::npos)
            {
                return false;
            }
        }
        return Lower != "ao";
    }

    void Material::ReadLight()
    {
        m_Light = EmissiveLight{};
        if (m_JsonData.Contains("light") && !EmissiveLight::FromJson(m_JsonData.Get("light"), m_Light))
        {
            F_LOG_ERROR("{}: \"light\" can have only color (3 numbers), intensity (0 or more), range (more than 0) and "
                        "offset (3 numbers). The material throws no light",
                        GetAssetPath());
        }
    }

    void Material::SetParam(const StringView t_Name, const std::span<const double> t_Values)
    {
        auto Found = m_Params.find(t_Name);
        if (Found == m_Params.end())
        {
            Found = m_Params.emplace(t_Name, std::vector<double>()).first;
        }
        else if (std::ranges::equal(Found->second, t_Values))
        {
            return;
        }
        Found->second.assign(t_Values.begin(), t_Values.end());
        ++m_ParamVersion;
    }

    void Material::SetTexture(const StringView t_Name, const StringView t_Path)
    {
        const auto Found = m_Textures.find(t_Name);
        if (Found == m_Textures.end())
        {
            m_Textures.emplace(t_Name, t_Path);
        }
        else if (Found->second != t_Path)
        {
            Found->second = t_Path;
        }
        else
        {
            return;
        }
        ++m_BindingVersion;
    }

    Material::Type Material::GetTypeFromStr(const StringView t_Str)
    {
        const auto Found = std::ranges::find(TypeNames, t_Str, &std::pair<StringView, Type>::first);
        return Found != TypeNames.end() ? Found->second : Type::Default;
    }

    StringView Material::GetStringFromType(const Material::Type t_Type)
    {
        const auto Found = std::ranges::find(TypeNames, t_Type, &std::pair<StringView, Type>::second);
        return Found != TypeNames.end() ? Found->first : "DEFAULT";
    }
} // namespace Fling
