#pragma once

#include "AudioClip.h"
#include "FlingTypes.h"

#include <cstddef>
#include <memory>
#include <span>

namespace Fling
{
    /**
     * Reads the samples of an encoded sound from memory. One thread uses it at a time. Read and Seek do not
     * take memory from the heap, so the audio thread can call them.
     */
    class AudioDecoder
    {
    public:
        virtual ~AudioDecoder() = default;

        AudioDecoder(const AudioDecoder&) = delete;
        AudioDecoder& operator=(const AudioDecoder&) = delete;

        /**
         * Open a WAV, MP3 or Ogg Vorbis file that is in memory. The content decides the format, not a file name.
         *
         * @param t_Bytes   The file. It must outlive the decoder
         * @return Null when no decoder can read it, or when it is not mono or stereo
         */
        static std::unique_ptr<AudioDecoder> Open(std::span<const std::byte> t_Bytes);

        const AudioFormat& GetFormat() const { return m_Format; }

        /** The length of the sound in frames. A frame is one sample for each channel. */
        uint64 GetFrameCount() const { return m_FrameCount; }

        /**
         * Decode the next frames.
         *
         * @param t_Out     Room for t_Frames * Channels samples
         * @return The frames written. Less than t_Frames only at the end of the sound, or when the rest is damaged
         */
        virtual uint32 Read(float* t_Out, uint32 t_Frames) = 0;

        /** Go to a frame, so that the next Read starts there. */
        virtual bool Seek(uint64 t_Frame) = 0;

    protected:
        AudioDecoder() = default;

        AudioFormat m_Format;
        uint64 m_FrameCount = 0;
    };
} // namespace Fling
