#pragma once

#include "AudioClip.h"
#include "AudioDecoder.h"
#include "FlingTypes.h"

#include <memory>
#include <vector>

namespace Fling
{
    /**
     * Decodes a Stream clip while it plays, a small piece at a time.
     *
     * The main thread makes it, with all the memory it needs. The audio thread then reads it, and sends it back to the
     * main thread, which destroys it.
     */
    class AudioStream
    {
    public:
        /** t_Clip is a Stream clip that is loaded. */
        AudioStream(std::shared_ptr<const AudioClip> t_Clip, bool t_Loop);

        /** False when the clip cannot be decoded. Then every frame is past the end. */
        bool IsValid() const { return m_Decoder != nullptr; }

        /**
         * The samples of a frame, counted from the start of play, on through each loop. Null past the end of the sound.
         *
         * The frame of a call can be 1 less than that of the call before, and not less than that. So a caller can read
         * a frame and the next one, then go on.
         */
        const float* GetFrame(uint64 t_Frame);

    private:
        /** Decode until t_Frame is there, or the sound ends. Keeps the frame before t_Frame. */
        void DecodeUntil(uint64 t_Frame);

        std::shared_ptr<const AudioClip> m_Clip;
        std::unique_ptr<AudioDecoder> m_Decoder;
        uint32 m_Channels = 1;
        bool m_Loop = false;
        bool m_Ended = false;

        /** False right after a seek to the start: a clip that then gives nothing cannot loop. */
        bool m_ReadSinceSeek = false;

        /** The decoded frames from m_First on, m_Count of them. */
        std::vector<float> m_Window;
        uint64 m_First = 0;
        uint32 m_Count = 0;
    };
} // namespace Fling
