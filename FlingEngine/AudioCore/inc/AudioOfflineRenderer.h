#pragma once

#include "AudioCoreAPI.h"
#include "FlingTypes.h"
#include "Strings/String.h"

#include <memory>
#include <vector>

namespace Fling
{
    class AudioEngine;
    class WavWriter;

    /**
     * Takes the place of the audio thread when an AudioEngine has none: it mixes as much sound as the time that went
     * by, and can write it to a WAV file.
     */
    class AUDIOCORE_API AudioOfflineRenderer
    {
    public:
        /** @param t_Engine  It must outlive the renderer */
        explicit AudioOfflineRenderer(AudioEngine& t_Engine);
        ~AudioOfflineRenderer();

        AudioOfflineRenderer(const AudioOfflineRenderer&) = delete;
        AudioOfflineRenderer& operator=(const AudioOfflineRenderer&) = delete;

        /** Write the sound to a WAV file from now on. Call it after AudioEngine::Start. False when it cannot be
         * written. */
        bool OpenFile(StringView t_Path);

        /** Mix the next t_TimeNs of sound. The parts of a sample add up, so the sound does not drift from the time. */
        void Render(int64 t_TimeNs);

        /** Finish the file. False when some of it could not be written. True when no file is open. */
        bool CloseFile();

    private:
        AudioEngine& m_Engine;

        /** Null when no file is open. */
        std::unique_ptr<WavWriter> m_File;
        std::vector<float> m_Samples;

        /** The time that is not mixed yet, in 1 / 1,000,000,000 of a sample. Less than one sample. */
        int64 m_Rest = 0;
    };
} // namespace Fling
