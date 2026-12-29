#pragma once

#include "AssetPath.h"
#include "FlingTypes.h"
#include "Resource.h"

#include <cstddef>
#include <memory>
#include <span>
#include <vector>

namespace Fling
{
    /** The shape of a clip's samples. The samples are float32, and the channels of a frame are side by side. */
    struct AudioFormat
    {
        uint32 SampleRate = 0;

        /** 1 (mono) or 2 (left, right). */
        uint32 Channels = 0;

        friend bool operator==(const AudioFormat&, const AudioFormat&) = default;
    };

    /** How a clip keeps its file in memory. */
    enum class AudioLoadMode : uint8
    {
        /** Decode the whole file at load. For sound effects. */
        Decode,

        /** Keep the encoded bytes, and decode while the clip plays. For music. */
        Stream,
    };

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

    /**
     * A sound file: WAV, MP3 or Ogg Vorbis, mono or stereo.
     *
     * A clip does not change after it loads, so the audio thread can read it while the main thread does. A bad or
     * missing file logs an error, and IsLoaded is false.
     */
    class AudioClip : public Resource
    {
    public:
        /**
         * Get the clip at t_Path from the resource manager. The first call loads it. Main thread only.
         *
         * The manager has one resource for each path, so a path has one mode: the first one that was asked for. Another
         * mode is an error in the log (one time), and gives the clip as it is.
         *
         * @return Null when the path already names a resource that is not a sound. A file that cannot be read gives a
         *         clip that is not loaded, so the error is logged only one time
         */
        static std::shared_ptr<AudioClip> Load(const AssetPath& t_Path, AudioLoadMode t_Mode);

        /** Load a file from the assets folder. Load calls this through the resource manager. */
        AudioClip(const AssetPath& t_Path, AudioLoadMode t_Mode);

        /** Make a clip from samples, for generated sounds and tests. It is a Decode clip. */
        AudioClip(const AssetPath& t_Path, const AudioFormat& t_Format, std::vector<float> t_Samples);

        bool IsLoaded() const { return m_FrameCount > 0; }

        AudioLoadMode GetMode() const { return m_Mode; }

        const AudioFormat& GetFormat() const { return m_Format; }

        /** The length in frames. */
        uint64 GetFrameCount() const { return m_FrameCount; }

        /** All the samples of a Decode clip. Empty for a Stream clip. */
        std::span<const float> GetSamples() const { return m_Samples; }

        /**
         * A new decoder at the start of a Stream clip. The clip must outlive it. Null for a Decode clip, and for a
         * clip that is not loaded.
         */
        std::unique_ptr<AudioDecoder> CreateDecoder() const;

    private:
        void LoadFile();

        AudioLoadMode m_Mode = AudioLoadMode::Decode;
        AudioFormat m_Format;
        uint64 m_FrameCount = 0;

        /** Load logged that somebody asked for the other mode. A cue asks each time that it plays. */
        bool m_ToldOtherMode = false;

        /** Decode: every sample. */
        std::vector<float> m_Samples;

        /** Stream: the file as it is on disk. */
        std::vector<std::byte> m_Encoded;
    };
} // namespace Fling
