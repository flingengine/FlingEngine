#include "FlingConfig.h"
#include "Logger.h"
#include "RenderSettings.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace Fling
{
    namespace
    {
        bool ReadBool(const StringView t_Value, bool& t_Out)
        {
            if (t_Value == "on" || t_Value == "true" || t_Value == "1")
            {
                t_Out = true;
                return true;
            }
            if (t_Value == "off" || t_Value == "false" || t_Value == "0")
            {
                t_Out = false;
                return true;
            }
            return false;
        }

        template <typename T>
        bool ReadNumber(const StringView t_Value, const T t_Low, const T t_High, T& t_Out)
        {
            T Value{};
            const auto [End, Error] = std::from_chars(t_Value.data(), t_Value.data() + t_Value.size(), Value);
            if (Error != std::errc() || End != t_Value.data() + t_Value.size())
            {
                return false;
            }
            if constexpr (std::is_floating_point_v<T>)
            {
                if (!std::isfinite(Value))
                {
                    return false;
                }
            }
            t_Out = std::clamp(Value, t_Low, t_High);
            return true;
        }

        bool ReadColor(StringView t_Value, glm::vec3& t_Out)
        {
            glm::vec3 Color{0.0f};
            for (int32 i = 0; i < 3; ++i)
            {
                t_Value.remove_prefix(std::min(t_Value.find_first_not_of(' '), t_Value.size()));
                const StringView Word = t_Value.substr(0, std::min(t_Value.find(' '), t_Value.size()));
                t_Value.remove_prefix(Word.size());
                if (!ReadNumber(Word, 0.0f, 1000.0f, Color[i]))
                {
                    return false;
                }
            }
            if (t_Value.find_first_not_of(' ') != StringView::npos)
            {
                return false;
            }
            t_Out = Color;
            return true;
        }

        constexpr std::array<const char*, 9> SettingKeys = {"Shadows",
                                                            "ShadowResolution",
                                                            "ShadowDistance",
                                                            "PointShadows",
                                                            "PointShadowResolution",
                                                            "Fxaa",
                                                            "LightCulling",
                                                            "AmbientStrength",
                                                            "AmbientColor"};
    } // namespace

    bool RenderSettings::Set(const StringView t_Key, const StringView t_Value)
    {
        if (t_Key == "Shadows")
        {
            return ReadBool(t_Value, Shadows);
        }
        if (t_Key == "ShadowResolution")
        {
            return ReadNumber<uint32>(t_Value, 64, 8192, ShadowResolution);
        }
        if (t_Key == "ShadowDistance")
        {
            return ReadNumber(t_Value, 1.0f, 1000.0f, ShadowDistance);
        }
        if (t_Key == "PointShadows")
        {
            return ReadNumber<uint32>(t_Value, 0, MaxPointShadows, PointShadows);
        }
        if (t_Key == "PointShadowResolution")
        {
            return ReadNumber<uint32>(t_Value, 64, 2048, PointShadowResolution);
        }
        if (t_Key == "Fxaa")
        {
            return ReadBool(t_Value, Fxaa);
        }
        if (t_Key == "LightCulling")
        {
            return ReadBool(t_Value, LightCulling);
        }
        if (t_Key == "AmbientStrength")
        {
            return ReadNumber(t_Value, 0.0f, 100.0f, AmbientStrength);
        }
        if (t_Key == "AmbientColor")
        {
            return ReadColor(t_Value, AmbientColor);
        }
        return false;
    }

    bool RenderSettings::Apply(StringView t_List, String& t_OutError)
    {
        while (!t_List.empty())
        {
            const StringView Item = t_List.substr(0, std::min(t_List.find(','), t_List.size()));
            t_List.remove_prefix(std::min(Item.size() + 1, t_List.size()));
            const size_t Equals = Item.find('=');
            if (Equals == StringView::npos || !Set(Item.substr(0, Equals), Item.substr(Equals + 1)))
            {
                t_OutError = String(Item);
                return false;
            }
        }
        return true;
    }

    RenderSettings RenderSettings::FromConfig()
    {
        RenderSettings Out;
        for (const char* Key : SettingKeys)
        {
            const String Value = FlingConfig::GetString("Graphics", Key, "");
            if (!Value.empty() && !Out.Set(Key, Value))
            {
                F_LOG_ERROR("[Graphics] {}={} is not a value of this setting, so the default is used", Key, Value);
            }
        }
        return Out;
    }
} // namespace Fling
