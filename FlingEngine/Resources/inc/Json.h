#pragma once

#include "FlingIntegers.h"
#include "FlingMath.h"
#include "Strings/String.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace Fling
{
    /**
     * Engine JSON document wrapper.
     *
     * Just a wrapper for nlohmann/json.hpp right now.
     */
    class Json
    {
    public:
        Json();
        Json(const Json& other);
        Json(Json&& other) noexcept;
        Json& operator=(const Json& other);
        Json& operator=(Json&& other) noexcept;
        ~Json();

        static Json Parse(StringView text);

        /** Parse text that can be wrong, without a log line. False, with the reason, if it is not valid JSON. */
        static bool TryParse(StringView text, Json& out, String& error);

        static Json Object();
        static Json Array();

        /** Text as a value of its own, for PushBack. */
        static Json Text(StringView text);

        /** Throws if a string is not valid UTF-8. */
        String Dump(int indent = 4) const;

        /** The value on one line, for a message. Never throws: bytes that are not UTF-8 become U+FFFD. */
        String DumpSafe() const;

        /** As DumpSafe, but at most about t_MaxBytes long: "..." stands for the rest. For the text of an error. */
        String DumpShort(std::size_t t_MaxBytes = 100) const;
        bool LoadFromFile(StringView path);
        bool SaveToFile(StringView path) const;

        bool Contains(StringView key) const;
        std::vector<String> Keys() const;
        std::size_t Size() const;

        /** Missing keys return a null Json (does not insert). */
        Json Get(StringView key) const;
        Json At(std::size_t index) const;
        void Set(StringView key, const Json& value);
        void Set(StringView key, Json&& value);
        void PushBack(const Json& value);
        void PushBack(Json&& value);

        String GetString(StringView key, StringView def = {}) const;
        float GetFloat(StringView key, float def = 0.f) const;
        bool GetBool(StringView key, bool def = false) const;
        int GetInt(StringView key, int def = 0) const;

        /** Whole numbers. A value that is not a whole number, or does not fit, gives def. */
        int64 GetInt64(StringView key, int64 def = 0) const;
        uint64 GetUInt64(StringView key, uint64 def = 0) const;
        double GetDouble(StringView key, double def = 0.0) const;

        glm::vec2 GetVec2(StringView key, const glm::vec2& def = {}) const;
        glm::vec3 GetVec3(StringView key, const glm::vec3& def = {}) const;
        glm::vec4 GetVec4(StringView key, const glm::vec4& def = {}) const;

        /** A quaternion saved as [x, y, z, w]. */
        glm::quat GetQuat(StringView key, const glm::quat& def = glm::quat(1.f, 0.f, 0.f, 0.f)) const;

        /**
         * The numbers of a key that holds a number, a bool (0 or 1), or a list of these of any length.
         *
         * @return False, and no change of out, when the key is missing or holds anything else
         */
        bool GetNumbers(StringView key, std::vector<double>& out) const;

        void Set(StringView key, const glm::vec2& v);

        void Set(StringView key, const glm::vec3& v);
        void Set(StringView key, const glm::vec4& v);
        /** Keeps a literal from picking the bool overload. */
        void Set(StringView key, const char* v);
        void Set(StringView key, StringView v);
        void Set(StringView key, float v);
        void Set(StringView key, bool v);
        void Set(StringView key, int v);
        void SetInt64(StringView key, int64 v);
        void SetUInt64(StringView key, uint64 v);
        void SetDouble(StringView key, double v);
        void SetQuat(StringView key, const glm::quat& v);

        /** Remove a key from an object. Does nothing if the key is missing. */
        void Remove(StringView key);

        /** True if the key holds a string. */
        bool IsString(StringView key) const;

        bool IsNull() const;
        bool IsObject() const;
        bool IsArray() const;
        bool IsBool() const;
        bool IsNumber() const;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_Impl;

        void EnsureObject();
    };
} // namespace Fling
