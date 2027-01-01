#include "MathUtils.h"
#include "WavWriter.h"

#include <cmath>

namespace Fling
{
    namespace
    {
        constexpr uint32 Channels = 2;
        constexpr uint32 BytesPerSample = 2;

        /** The header after the first 8 bytes. */
        constexpr uint32 HeaderBytes = 36;
        constexpr uint32 MaxDataBytes = 0xFFFFFFFFu - HeaderBytes - 3;

        void AddNumber(std::vector<char>& t_Out, const uint32 t_Value, const uint32 t_Bytes)
        {
            for (uint32 i = 0; i < t_Bytes; ++i)
            {
                t_Out.push_back(static_cast<char>((t_Value >> (8 * i)) & 0xFFu));
            }
        }

        void AddText(std::vector<char>& t_Out, const StringView t_Text)
        {
            t_Out.insert(t_Out.end(), t_Text.begin(), t_Text.end());
        }
    } // namespace

    bool WavWriter::Open(const StringView t_Path, const uint32 t_SampleRate)
    {
        m_SampleRate = t_SampleRate;
        m_DataBytes = 0;
        m_Full = false;
        m_File = std::ofstream(PathFromUtf8(t_Path), std::ios::binary | std::ios::trunc);
        if (!m_File)
        {
            return false;
        }
        WriteHeader();
        return m_File.good();
    }

    void WavWriter::Write(const std::span<const float> t_Samples)
    {
        if (!IsOpen() || t_Samples.size() * BytesPerSample > MaxDataBytes - m_DataBytes)
        {
            m_Full = true;
            return;
        }
        m_Bytes.clear();
        for (const float Sample : t_Samples)
        {
            const int32 Value = static_cast<int32>(std::lround(Math::Clamp(Sample, -1.0f, 1.0f) * 32767.0f));
            AddNumber(m_Bytes, static_cast<uint32>(Value), BytesPerSample);
        }
        m_File.write(m_Bytes.data(), static_cast<std::streamsize>(m_Bytes.size()));
        m_DataBytes += static_cast<uint32>(m_Bytes.size());
    }

    bool WavWriter::Close()
    {
        if (!IsOpen())
        {
            return false;
        }
        m_File.seekp(0);
        WriteHeader();
        m_File.close();
        return !m_File.fail() && !m_Full;
    }

    void WavWriter::WriteHeader()
    {
        m_Bytes.clear();
        AddText(m_Bytes, "RIFF");
        AddNumber(m_Bytes, HeaderBytes + m_DataBytes, 4);
        AddText(m_Bytes, "WAVEfmt ");
        AddNumber(m_Bytes, 16, 4);
        AddNumber(m_Bytes, 1, 2); // PCM
        AddNumber(m_Bytes, Channels, 2);
        AddNumber(m_Bytes, m_SampleRate, 4);
        AddNumber(m_Bytes, m_SampleRate * Channels * BytesPerSample, 4);
        AddNumber(m_Bytes, Channels * BytesPerSample, 2);
        AddNumber(m_Bytes, 8 * BytesPerSample, 2);
        AddText(m_Bytes, "data");
        AddNumber(m_Bytes, m_DataBytes, 4);
        m_File.write(m_Bytes.data(), static_cast<std::streamsize>(m_Bytes.size()));
    }
} // namespace Fling
