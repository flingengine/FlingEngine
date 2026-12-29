#pragma once

#include "GraphicsAPI.h"
#include "JsonFile.h"
#include "Lighting/EmissiveLight.h"
#include "Strings/String.h"

#include <initializer_list>
#include <map>
#include <memory>
#include <span>
#include <vector>

namespace Fling
{
    /**
     * A .mat file: a surface (the shader, a .surface file) and the values and textures that the surface asks for by
     * name. Many materials can share one surface. See Skills/shaders.md.
     *
     *     {
     *       "surface": "Materials/Rust.surface",
     *       "params": { "rustColor": [0.5, 0.2, 0.1, 1.0], "amount": 0.7 },
     *       "textures": { "baseMap": "Textures/Metal.png" }
     *     }
     *
     * A material that gives light can also have a "light": see EmissiveLight.
     *
     * A file with no "surface" uses Materials/Default.surface, whose textures are the keys "albedo", "normal", "metal"
     * and "rough" of the file itself.
     *
     * This class holds data only. The renderer reads it before each frame and sends what changed to the GPU
     * (GpuMaterial), so a name that the surface does not have is found there and logged. Main thread only.
     */
    class Material : public JsonFile
    {
    public:
        enum class Type : uint8
        {
            Default,
            Cubemap,
            Reflection,
            Debug
        };

        /** The numbers of a parameter: 1 for a float, 4 for a vec4, 16 for a mat4 (by column), and so on */
        using Params = std::map<String, std::vector<double>, std::less<>>;
        /** The path of each texture, relative to the assets folder */
        using Textures = std::map<String, String, std::less<>>;

        static constexpr const char* DefaultSurface = "Materials/Default.surface";

        GRAPHICS_API static std::shared_ptr<Fling::Material> Create(const AssetPath& t_Path);

        GRAPHICS_API static std::shared_ptr<Fling::Material> GetDefaultMat();

        GRAPHICS_API explicit Material(const AssetPath& t_Path);

        /** Read the file again: its values replace the ones that are set. @return False, and no change, when it is bad
         */
        GRAPHICS_API bool Reload();

        /** The path of the .surface file, relative to the assets folder */
        const String& GetSurface() const { return m_Surface; }
        const Params& GetParams() const { return m_Params; }
        const Textures& GetTextures() const { return m_Textures; }

        /**
         * True when the pixels of this texture are colors, stored as sRGB: the GPU then gives the shader linear
         * light. False for data: a normal, metal, roughness, height, mask or ambient occlusion map, which its name
         * says. The "colorSpace" of the .mat file decides for a name: { "flow": "linear" }.
         */
        GRAPHICS_API bool IsColorTexture(StringView t_Name) const;

        /** The light that each mesh with this material throws on its surroundings. Off when the file has no "light". */
        const EmissiveLight& GetLight() const { return m_Light; }
        void SetLight(const EmissiveLight& t_Light) { m_Light = t_Light; }

        /**
         * Set a parameter of the surface. Every mesh with this material changes. The cost is one small write: nothing
         * compiles, and nothing is recorded again.
         */
        GRAPHICS_API void SetParam(StringView t_Name, std::span<const double> t_Values);
        void SetParam(const StringView t_Name, const std::initializer_list<double> t_Values)
        {
            SetParam(t_Name, std::span(t_Values.begin(), t_Values.size()));
        }
        void SetParam(const StringView t_Name, const double t_Value) { SetParam(t_Name, {t_Value}); }

        /** Use another texture. t_Path is relative to the assets folder. */
        GRAPHICS_API void SetTexture(StringView t_Name, StringView t_Path);

        /** Goes up with each change of a parameter */
        uint32 GetParamVersion() const { return m_ParamVersion; }

        /** Goes up with each change of the surface or of a texture */
        uint32 GetBindingVersion() const { return m_BindingVersion; }

        Material::Type GetType() const { return m_Type; }

        GRAPHICS_API static Material::Type GetTypeFromStr(StringView t_Str);

        GRAPHICS_API static StringView GetStringFromType(const Material::Type);

    private:
        /** Take the values of m_JsonData */
        void ReadValues();
        void ReadLight();

        String m_Surface;
        Params m_Params;
        Textures m_Textures;
        /** The "colorSpace" of the file: true for "srgb" */
        std::map<String, bool, std::less<>> m_ColorSpaces;
        EmissiveLight m_Light;
        uint32 m_ParamVersion = 1;
        uint32 m_BindingVersion = 1;

        Material::Type m_Type = Type::Default;
    };
} // namespace Fling
