#include "FlingConfig.h"
#include "Logger.h"
#include "Platform.h"
#include "Strings/String.h"

#include <cstdio>

namespace Fling
{
    FlingConfig& FlingConfig::Get()
    {
        static FlingConfig Instance;
        return Instance;
    }

    INIReader FlingConfig::m_IniReader;

    namespace
    {
        /** INIReader(path) opens with fopen, which does not read a UTF-8 path on Windows. */
        std::FILE* OpenConfigFile(const StringView t_File)
        {
            const std::filesystem::path Path = PathFromUtf8(t_File);
#if FLING_WINDOWS
            std::FILE* File = nullptr;
            return _wfopen_s(&File, Path.c_str(), L"r") == 0 ? File : nullptr;
#else
            return std::fopen(Path.c_str(), "r");
#endif
        }
    } // namespace

    void FlingConfig::Init()
    {
    }

    void FlingConfig::Shutdown()
    {
    }

    //////////////////////////////////////////////////////////////////////////
    // Config file settings

    bool FlingConfig::LoadConfigFile(const StringView t_File)
    {
        std::FILE* File = OpenConfigFile(t_File);
        // A file that does not open leaves no values, as a failed INIReader did
        m_IniReader = File ? INIReader(File) : INIReader(String());
        if (File)
        {
            std::fclose(File);
        }

        if (!File || m_IniReader.ParseError() != 0)
        {
            F_LOG_ERROR("Cannot load config file: {} ", t_File);
            return false;
        }
        else
        {
            F_LOG_TRACE("Loaded config file {}", t_File);
        }
        return true;
    }

    String
    FlingConfig::GetStringImpl(const StringView t_Section, const StringView t_Key, const StringView t_Default) const
    {
        return m_IniReader.Get(String(t_Section), String(t_Key), String(t_Default));
    }

    int
    FlingConfig::GetIntImpl(const StringView t_Section, const StringView t_Key, const int t_DefaultVal /*=-1*/) const
    {
        return m_IniReader.GetInteger(String(t_Section), String(t_Key), t_DefaultVal);
    }

    bool FlingConfig::GetBoolImpl(const StringView t_Section,
                                  const StringView t_Key,
                                  const bool t_DefaultVal /* =false */) const
    {
        return m_IniReader.GetBoolean(String(t_Section), String(t_Key), t_DefaultVal);
    }

    float FlingConfig::GetFloatImpl(const StringView t_Section,
                                    const StringView t_Key,
                                    const float t_DefaultVal /*=0.0f*/) const
    {
        return static_cast<float>(m_IniReader.GetReal(String(t_Section), String(t_Key), t_DefaultVal));
    }

    double FlingConfig::GetDoubleImpl(const StringView t_Section,
                                      const StringView t_Key,
                                      const double t_DefaultVal /*= 0.0*/) const
    {
        return m_IniReader.GetReal(String(t_Section), String(t_Key), t_DefaultVal);
    }

} // namespace Fling