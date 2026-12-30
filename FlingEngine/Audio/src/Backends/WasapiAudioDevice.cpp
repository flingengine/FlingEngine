#include "Backends/AudioDevice.h"
#include "Platform.h"

#if FLING_WINDOWS

#include "AudioMixer.h"
#include "MathUtils.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>

// After Windows.h, which Platform.h includes
#include <audioclient.h>
#include <avrt.h>
#include <mmdeviceapi.h>
#include <objbase.h>

// Old SDK headers do not have these two flags
#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

namespace Fling
{
    namespace
    {
        /** Owns one reference to a COM object. */
        template <class T>
        class ComRef
        {
        public:
            ComRef() = default;
            ~ComRef() { Reset(); }

            ComRef(const ComRef&) = delete;
            ComRef& operator=(const ComRef&) = delete;

            T* Get() const { return m_Object; }
            T* operator->() const { return m_Object; }
            explicit operator bool() const { return m_Object != nullptr; }

            /** Where a function puts a new object. */
            T** Out()
            {
                Reset();
                return &m_Object;
            }

            void** OutVoid() { return reinterpret_cast<void**>(Out()); }

            void Reset()
            {
                if (m_Object != nullptr)
                {
                    m_Object->Release();
                    m_Object = nullptr;
                }
            }

        private:
            T* m_Object = nullptr;
        };

        /**
         * Hears that the user picked another default output device. The old device still works then, so its calls give
         * no error. Windows calls it on a thread of its own.
         */
        class DefaultDeviceListener final : public IMMNotificationClient
        {
        public:
            /** True one time after each change. */
            bool TakeChanged() { return m_Changed.exchange(false, std::memory_order_acq_rel); }

            ULONG STDMETHODCALLTYPE AddRef() override
            {
                return m_References.fetch_add(1, std::memory_order_relaxed) + 1;
            }

            ULONG STDMETHODCALLTYPE Release() override
            {
                const ULONG Left = m_References.fetch_sub(1, std::memory_order_acq_rel) - 1;
                if (Left == 0)
                {
                    delete this;
                }
                return Left;
            }

            HRESULT STDMETHODCALLTYPE QueryInterface(REFIID t_Id, void** t_Out) override
            {
                if (t_Id == __uuidof(IUnknown) || t_Id == __uuidof(IMMNotificationClient))
                {
                    AddRef();
                    *t_Out = static_cast<IMMNotificationClient*>(this);
                    return S_OK;
                }
                *t_Out = nullptr;
                return E_NOINTERFACE;
            }

            HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow t_Flow, ERole t_Role, LPCWSTR) override
            {
                if (t_Flow == eRender && t_Role == eConsole)
                {
                    m_Changed.store(true, std::memory_order_release);
                }
                return S_OK;
            }

            HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
            HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

        private:
            // Only Release destroys it
            ~DefaultDeviceListener() = default;

            std::atomic<ULONG> m_References{1};
            std::atomic<bool> m_Changed{false};
        };

        String Describe(const char* t_Call, const HRESULT t_Result)
        {
            char Text[96];
            std::snprintf(Text, sizeof(Text), "%s failed (0x%08lx)", t_Call, static_cast<unsigned long>(t_Result));
            return Text;
        }

        class WasapiAudioDevice final : public AudioDevice
        {
        public:
            ~WasapiAudioDevice() override { Close(); }

            AudioOpenResult Open(const AudioDeviceDesc& t_Desc, String& t_OutError) override
            {
                if (OpenClient(t_Desc, t_OutError))
                {
                    return AudioOpenResult::Ok;
                }
                Close();
                return AudioOpenResult::Failed;
            }

            uint32 GetSampleRate() const override { return m_SampleRate; }

            AudioWriteResult Write(const float* t_Samples, const uint32 t_Frames) override
            {
                if (m_Listener->TakeChanged() && !IsDefaultEndpoint())
                {
                    return AudioWriteResult::Lost;
                }
                const ULONGLONG Deadline = GetTickCount64() + static_cast<ULONGLONG>(WriteTimeout.count());
                uint32 Done = 0;
                bool bWaited = false;
                while (Done < t_Frames)
                {
                    UINT32 Waiting = 0;
                    if (FAILED(m_Client->GetCurrentPadding(&Waiting)))
                    {
                        return AudioWriteResult::Lost;
                    }
                    const uint32 Room = m_BufferFrames > Waiting ? m_BufferFrames - Waiting : 0;
                    const uint32 Now = Math::Min(Room, t_Frames - Done);
                    if (Now > 0)
                    {
                        BYTE* Data = nullptr;
                        if (FAILED(m_Render->GetBuffer(Now, &Data)))
                        {
                            return AudioWriteResult::Lost;
                        }
                        std::memcpy(Data,
                                    t_Samples + size_t{Done} * AudioMixer::OutputChannels,
                                    size_t{Now} * AudioMixer::OutputChannels * sizeof(float));
                        if (FAILED(m_Render->ReleaseBuffer(Now, 0)))
                        {
                            return AudioWriteResult::Lost;
                        }
                        Done += Now;
                        continue;
                    }
                    const ULONGLONG Time = GetTickCount64();
                    if (Time >= Deadline)
                    {
                        return AudioWriteResult::Timeout;
                    }
                    bWaited = true;
                    // The device signals each time it has taken samples
                    WaitForSingleObject(m_Event, static_cast<DWORD>(Deadline - Time));
                }
                return bWaited ? AudioWriteResult::Waited : AudioWriteResult::Ok;
            }

            void Close() override
            {
                if (m_Client)
                {
                    m_Client->Stop();
                }
                m_Render.Reset();
                m_Client.Reset();
                if (m_Listener)
                {
                    m_Enumerator->UnregisterEndpointNotificationCallback(m_Listener.Get());
                    m_Listener.Reset();
                }
                m_Enumerator.Reset();
                m_EndpointId.clear();
                if (m_Event != nullptr)
                {
                    CloseHandle(m_Event);
                    m_Event = nullptr;
                }
                if (m_Task != nullptr)
                {
                    AvRevertMmThreadCharacteristics(m_Task);
                    m_Task = nullptr;
                }
                if (m_ComStarted)
                {
                    CoUninitialize();
                    m_ComStarted = false;
                }
            }

        private:
            static HRESULT GetId(IMMDevice* t_Endpoint, std::wstring& t_Out)
            {
                LPWSTR Id = nullptr;
                const HRESULT Result = t_Endpoint->GetId(&Id);
                if (SUCCEEDED(Result))
                {
                    t_Out = Id;
                    CoTaskMemFree(Id);
                }
                return Result;
            }

            /**
             * True when the open device is still the default. When a device goes away, its error can come before the
             * message about the new default. The new device is then open already, and must stay open.
             */
            bool IsDefaultEndpoint()
            {
                ComRef<IMMDevice> Endpoint;
                std::wstring Id;
                return SUCCEEDED(m_Enumerator->GetDefaultAudioEndpoint(eRender, eConsole, Endpoint.Out())) &&
                       SUCCEEDED(GetId(Endpoint.Get(), Id)) && Id == m_EndpointId;
            }

            bool OpenClient(const AudioDeviceDesc& t_Desc, String& t_OutError)
            {
                const auto Failed = [&t_OutError](const char* t_Call, const HRESULT t_Result)
                {
                    if (FAILED(t_Result))
                    {
                        t_OutError = Describe(t_Call, t_Result);
                    }
                    return FAILED(t_Result);
                };

                const HRESULT ComResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                if (Failed("CoInitializeEx", ComResult))
                {
                    return false;
                }
                m_ComStarted = true;

                if (Failed("CoCreateInstance",
                           CoCreateInstance(__uuidof(MMDeviceEnumerator),
                                            nullptr,
                                            CLSCTX_ALL,
                                            __uuidof(IMMDeviceEnumerator),
                                            m_Enumerator.OutVoid())))
                {
                    return false;
                }

                // Before the default device is read, so a change after that is not missed
                *m_Listener.Out() = new DefaultDeviceListener();
                if (Failed("RegisterEndpointNotificationCallback",
                           m_Enumerator->RegisterEndpointNotificationCallback(m_Listener.Get())))
                {
                    m_Listener.Reset();
                    return false;
                }

                ComRef<IMMDevice> Endpoint;
                if (Failed("GetDefaultAudioEndpoint",
                           m_Enumerator->GetDefaultAudioEndpoint(eRender, eConsole, Endpoint.Out())) ||
                    Failed("IMMDevice::GetId", GetId(Endpoint.Get(), m_EndpointId)) ||
                    Failed("IMMDevice::Activate",
                           Endpoint->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, m_Client.OutVoid())))
                {
                    return false;
                }

                WAVEFORMATEX Format{};
                Format.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
                Format.nChannels = static_cast<WORD>(AudioMixer::OutputChannels);
                Format.nSamplesPerSec = t_Desc.SampleRate;
                Format.wBitsPerSample = 32;
                Format.nBlockAlign = static_cast<WORD>(AudioMixer::OutputChannels * sizeof(float));
                Format.nAvgBytesPerSec = Format.nSamplesPerSec * Format.nBlockAlign;

                // Three periods, in units of 100 ns. Windows converts to the format of the device
                const REFERENCE_TIME BufferTime =
                    static_cast<REFERENCE_TIME>(uint64{t_Desc.PeriodFrames} * 3 * 10'000'000 / t_Desc.SampleRate);
                const DWORD Flags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                    AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
                UINT32 BufferFrames = 0;
                if (Failed("IAudioClient::Initialize",
                           m_Client->Initialize(AUDCLNT_SHAREMODE_SHARED, Flags, BufferTime, 0, &Format, nullptr)) ||
                    Failed("IAudioClient::GetBufferSize", m_Client->GetBufferSize(&BufferFrames)))
                {
                    return false;
                }
                m_BufferFrames = BufferFrames;

                m_Event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                if (m_Event == nullptr)
                {
                    t_OutError = "CreateEvent failed";
                    return false;
                }
                if (Failed("IAudioClient::SetEventHandle", m_Client->SetEventHandle(m_Event)) ||
                    Failed("IAudioClient::GetService",
                           m_Client->GetService(__uuidof(IAudioRenderClient), m_Render.OutVoid())) ||
                    Failed("IAudioClient::Start", m_Client->Start()))
                {
                    return false;
                }

                // The scheduler then runs this thread on time, also when every core is busy. It works without it too
                DWORD TaskIndex = 0;
                m_Task = AvSetMmThreadCharacteristicsW(L"Pro Audio", &TaskIndex);
                m_SampleRate = t_Desc.SampleRate;
                return true;
            }

            bool m_ComStarted = false;
            ComRef<IMMDeviceEnumerator> m_Enumerator;
            ComRef<DefaultDeviceListener> m_Listener;

            /** The device that is open. */
            std::wstring m_EndpointId;
            ComRef<IAudioClient> m_Client;
            ComRef<IAudioRenderClient> m_Render;
            HANDLE m_Event = nullptr;
            HANDLE m_Task = nullptr;
            uint32 m_BufferFrames = 0;
            uint32 m_SampleRate = 0;
        };
    } // namespace

    std::unique_ptr<AudioDevice> CreateWasapiAudioDevice()
    {
        return std::make_unique<WasapiAudioDevice>();
    }
} // namespace Fling

#else

namespace Fling
{
    std::unique_ptr<AudioDevice> CreateWasapiAudioDevice()
    {
        return nullptr;
    }
} // namespace Fling

#endif // FLING_WINDOWS
