#pragma once

#include "AudioCoreAPI.h"
#include "FlingTypes.h"
#include "Strings/String.h"

#include <fstream>
#include <span>
#include <vector>

namespace Fling
{
    /** Writes float32 stereo samples to a WAV file with 16 bits for each sample. The same samples give the same file.
     */
    class AUDIOCORE_API WavWriter
    {
    public:
        /** Make the file. False when it cannot be written. */
        bool Open(StringView t_Path, uint32 t_SampleRate);

        /** Add samples (left, right). */
        void Write(std::span<const float> t_Samples);

        /** Write the length in the header and close the file. False when some of it could not be written. */
        bool Close();

        bool IsOpen() const { return m_File.is_open(); }

    private:
        void WriteHeader();

        std::ofstream m_File;
        std::vector<char> m_Bytes;
        uint32 m_SampleRate = 0;
        uint32 m_DataBytes = 0;

        /** The file has no more room: the length in a WAV header has 32 bits. */
        bool m_Full = false;
    };
} // namespace Fling
