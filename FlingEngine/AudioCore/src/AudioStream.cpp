#include "AudioStream.h"
#include "MathUtils.h"
#include "Profiler.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace Fling
{
    namespace
    {
        /** The frames that one decode adds: about 21 ms at 48 kHz. */
        constexpr uint32 ChunkFrames = 1024;

        /** One chunk, and the frames that a caller can still read. */
        constexpr uint32 WindowFrames = ChunkFrames + 2;
    } // namespace

    AudioStream::AudioStream(std::shared_ptr<const AudioClip> t_Clip, const bool t_Loop)
        : m_Clip(std::move(t_Clip)), m_Loop(t_Loop)
    {
        FLING_PROFILE_SCOPE("Audio.OpenStream");
        m_Decoder = m_Clip ? m_Clip->CreateDecoder() : nullptr;
        m_Ended = m_Decoder == nullptr;
        if (m_Decoder)
        {
            m_Channels = m_Decoder->GetFormat().Channels;
            m_Window.resize(size_t{WindowFrames} * m_Channels);
        }
    }

    const float* AudioStream::GetFrame(const uint64 t_Frame)
    {
        if (t_Frame >= m_First + m_Count)
        {
            DecodeUntil(t_Frame);
        }
        if (t_Frame < m_First || t_Frame >= m_First + m_Count)
        {
            return nullptr;
        }
        return m_Window.data() + static_cast<size_t>(t_Frame - m_First) * m_Channels;
    }

    void AudioStream::DecodeUntil(const uint64 t_Frame)
    {
        FLING_PROFILE_SCOPE("Audio.Decode");
        while (!m_Ended && t_Frame >= m_First + m_Count)
        {
            // Keep the frame before t_Frame, if it is there. Everything before that is done
            const uint64 Keep = t_Frame > 0 ? t_Frame - 1 : 0;
            const uint32 Drop = static_cast<uint32>(Math::Min<uint64>(Keep - m_First, m_Count));
            const auto Begin = m_Window.begin();
            std::copy(Begin + static_cast<std::ptrdiff_t>(size_t{Drop} * m_Channels),
                      Begin + static_cast<std::ptrdiff_t>(size_t{m_Count} * m_Channels),
                      Begin);
            m_First += Drop;
            m_Count -= Drop;

            const uint32 Read = m_Decoder->Read(m_Window.data() + size_t{m_Count} * m_Channels, ChunkFrames);
            m_Count += Read;
            m_ReadSinceSeek = m_ReadSinceSeek || Read > 0;
            if (Read < ChunkFrames)
            {
                m_Ended = !m_Loop || !m_ReadSinceSeek || !m_Decoder->Seek(0);
                m_ReadSinceSeek = false;
            }
        }
    }
} // namespace Fling
