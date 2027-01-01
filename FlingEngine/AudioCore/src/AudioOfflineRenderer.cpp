#include "AudioEngine.h"
#include "AudioOfflineRenderer.h"
#include "WavWriter.h"

namespace Fling
{
    AudioOfflineRenderer::AudioOfflineRenderer(AudioEngine& t_Engine) : m_Engine(t_Engine)
    {
    }

    AudioOfflineRenderer::~AudioOfflineRenderer()
    {
        CloseFile();
    }

    bool AudioOfflineRenderer::OpenFile(const StringView t_Path)
    {
        m_File = std::make_unique<WavWriter>();
        if (!m_File->Open(t_Path, m_Engine.GetOfflineSampleRate()))
        {
            m_File.reset();
            return false;
        }
        return true;
    }

    void AudioOfflineRenderer::Render(const int64 t_TimeNs)
    {
        constexpr int64 SecondNs = 1'000'000'000;
        const int64 Total = t_TimeNs * m_Engine.GetOfflineSampleRate() + m_Rest;
        m_Rest = Total % SecondNs;
        m_Samples.resize(static_cast<size_t>(Total / SecondNs) * AudioOutputChannels);
        m_Engine.RenderOffline(m_Samples);
        if (m_File)
        {
            m_File->Write(m_Samples);
        }
    }

    bool AudioOfflineRenderer::CloseFile()
    {
        const std::unique_ptr<WavWriter> File = std::move(m_File);
        return !File || File->Close();
    }
} // namespace Fling
