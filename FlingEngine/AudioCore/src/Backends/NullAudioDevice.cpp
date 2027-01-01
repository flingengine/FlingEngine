#include "Backends/AudioDevice.h"
#include "Threading/ThreadTypes.h"
#include "Threading/TickLimiter.h"

#include <optional>

namespace Fling
{
    namespace
    {
        /** Takes samples at the speed of a real device, and drops them. */
        class NullAudioDevice final : public AudioDevice
        {
        public:
            AudioOpenResult Open(const AudioDeviceDesc& t_Desc, String&) override
            {
                m_SampleRate = t_Desc.SampleRate;
                m_Pacer.emplace(
                    TickRate::Hz(static_cast<double>(t_Desc.SampleRate) / static_cast<double>(t_Desc.PeriodFrames)));
                return AudioOpenResult::Ok;
            }

            uint32 GetSampleRate() const override { return m_SampleRate; }

            AudioWriteResult Write(const float*, uint32) override
            {
                m_Pacer->WaitForNextTick();
                return AudioWriteResult::Waited;
            }

            void Close() override { m_Pacer.reset(); }

        private:
            uint32 m_SampleRate = 0;
            std::optional<TickLimiter> m_Pacer;
        };
    } // namespace

    std::unique_ptr<AudioDevice> CreateNullAudioDevice()
    {
        return std::make_unique<NullAudioDevice>();
    }

    std::unique_ptr<AudioDevice> CreatePlatformAudioDevice(const AudioBackend t_Backend)
    {
        switch (t_Backend)
        {
        case AudioBackend::Wasapi:
            return CreateWasapiAudioDevice();
        case AudioBackend::Pulse:
            return CreatePulseAudioDevice();
        case AudioBackend::Alsa:
            return CreateAlsaAudioDevice();
        case AudioBackend::Null:
            return CreateNullAudioDevice();
        case AudioBackend::Auto:
            break;
        }
        return nullptr;
    }
} // namespace Fling
