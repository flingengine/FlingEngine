#include "GpuProfiler.h"

#if WITH_PROFILER

#include "CommandBuffer.h"
#include "FrameSync.h"
#include "GraphicsHelpers.h"
#include "LogicalDevice.h"
#include "PhyscialDevice.h"
#include "PlatformTime.h"
#include "Profiling/ProfilerBackend.h"

#include <algorithm>
#include <atomic>

namespace Fling
{
    namespace
    {
        /** Frames between two reads of the GPU clock: often enough that the two clocks do not drift apart. */
        constexpr uint32 CalibrationInterval = 64;

        struct GpuClock
        {
            VkDevice Device = VK_NULL_HANDLE;
            /** Nanoseconds in one tick of the GPU clock. 0: the queue has no timestamps. */
            double PeriodNs = 0.0;
            uint64 ValidMask = 0;
            /** True when the driver can say what the GPU clock is now. */
            bool Calibrated = false;
            /** The same moment on both clocks. */
            bool HasReference = false;
            uint64 ReferenceTicks = 0;
            int64 ReferenceNs = 0;
            uint32 FramesToCalibration = 0;
            bool On = false;

            int64 ToCpuNs(const uint64 t_Ticks) const
            {
                // The distance, sign included, on a clock that can wrap around
                uint64 Distance = (t_Ticks - ReferenceTicks) & ValidMask;
                const bool bBefore = Distance > ValidMask / 2;
                Distance = bBefore ? (ReferenceTicks - t_Ticks) & ValidMask : Distance;
                const int64 Ns = static_cast<int64>(static_cast<double>(Distance) * PeriodNs);
                return ReferenceNs + (bBefore ? -Ns : Ns);
            }
        };

        GpuClock s_Clock;
        std::vector<GpuPassTimer*> s_Waiting;
        std::atomic<uint64> s_Allocations{0};
        std::atomic<uint64> s_AllocatedBytes{0};

        bool HasExtension(const std::vector<VkExtensionProperties>& t_All, const StringView t_Name)
        {
            return std::ranges::any_of(t_All,
                                       [t_Name](const VkExtensionProperties& t_Each)
                                       { return StringView(t_Each.extensionName) == t_Name; });
        }

        void Calibrate()
        {
            VkCalibratedTimestampInfoEXT Info = {};
            Info.sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_EXT;
            Info.timeDomain = VK_TIME_DOMAIN_DEVICE_EXT;
            uint64 Ticks = 0;
            uint64 Deviation = 0;
            // The CPU time in the middle of the call, so no CPU time domain is needed
            const int64 BeforeNs = PlatformTime::SteadyNanoseconds();
            if (vkGetCalibratedTimestampsEXT(s_Clock.Device, 1, &Info, &Ticks, &Deviation) != VK_SUCCESS)
            {
                return;
            }
            const int64 AfterNs = PlatformTime::SteadyNanoseconds();
            s_Clock.ReferenceTicks = Ticks & s_Clock.ValidMask;
            s_Clock.ReferenceNs = BeforeNs + (AfterNs - BeforeNs) / 2;
            s_Clock.HasReference = true;
        }
    } // namespace

    // -------------------------------------------------------------------- GpuProfiler

    void GpuProfiler::AddInstanceExtensions(std::vector<const char*>& t_Extensions)
    {
        uint32 Count = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &Count, nullptr);
        std::vector<VkExtensionProperties> All(Count);
        vkEnumerateInstanceExtensionProperties(nullptr, &Count, All.data());
        const auto IsSame = [](const StringView t_Each)
        {
            return t_Each == VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
        };
        if (HasExtension(All, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME) &&
            std::ranges::none_of(t_Extensions, IsSame))
        {
            t_Extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
        }
    }

    void GpuProfiler::AddDeviceExtensions(VkPhysicalDevice t_Device, std::vector<const char*>& t_Extensions)
    {
        uint32 Count = 0;
        vkEnumerateDeviceExtensionProperties(t_Device, nullptr, &Count, nullptr);
        std::vector<VkExtensionProperties> All(Count);
        vkEnumerateDeviceExtensionProperties(t_Device, nullptr, &Count, All.data());
        // Null when the instance does not have the extension that it needs
        if (!HasExtension(All, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) ||
            vkGetPhysicalDeviceCalibrateableTimeDomainsEXT == nullptr)
        {
            return;
        }
        vkGetPhysicalDeviceCalibrateableTimeDomainsEXT(t_Device, &Count, nullptr);
        std::vector<VkTimeDomainEXT> Domains(Count);
        vkGetPhysicalDeviceCalibrateableTimeDomainsEXT(t_Device, &Count, Domains.data());
        if (std::ranges::find(Domains, VK_TIME_DOMAIN_DEVICE_EXT) != Domains.end())
        {
            t_Extensions.push_back(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
        }
    }

    void GpuProfiler::Init(const LogicalDevice& t_Device)
    {
        s_Clock = GpuClock{};
        s_Clock.Device = t_Device.GetVkDevice();

        const VkPhysicalDevice Physical = t_Device.GetPhysicalDevice()->GetVkPhysicalDevice();
        uint32 Count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(Physical, &Count, nullptr);
        std::vector<VkQueueFamilyProperties> Families(Count);
        vkGetPhysicalDeviceQueueFamilyProperties(Physical, &Count, Families.data());
        const uint32 Bits = Families[t_Device.GetGraphicsFamily()].timestampValidBits;
        const VkPhysicalDeviceProperties& Props = t_Device.GetPhysicalDevice()->GetDeviceProps();
        if (Bits > 0)
        {
            s_Clock.PeriodNs = static_cast<double>(Props.limits.timestampPeriod);
            s_Clock.ValidMask = Bits >= 64 ? ~uint64{0} : (uint64{1} << Bits) - 1;
        }
        // The function is there only when the device was made with the extension
        s_Clock.Calibrated = vkGetCalibratedTimestampsEXT != nullptr && Bits > 0;

        ProfilerBackend::SetMetadata("gpu", Props.deviceName);
        ProfilerBackend::SetMetadata("gpuDriver", std::to_string(Props.driverVersion));
        ProfilerBackend::SetMetadata("gpuClock",
                                     Bits == 0 ? "none" : (s_Clock.Calibrated ? "calibrated" : "estimated"));
    }

    void GpuProfiler::Shutdown()
    {
        s_Clock = GpuClock{};
        s_Waiting.clear();
    }

    void GpuProfiler::BeginFrame()
    {
        ReadFinished();
        const bool bOn = ProfilerBackend::IsCapturing() && s_Clock.PeriodNs > 0.0;
        if (bOn && s_Clock.Calibrated && (!s_Clock.On || s_Clock.FramesToCalibration == 0))
        {
            Calibrate();
            s_Clock.FramesToCalibration = CalibrationInterval;
        }
        s_Clock.On = bOn;
        if (bOn)
        {
            s_Clock.FramesToCalibration -= s_Clock.FramesToCalibration > 0 ? 1 : 0;
            FLING_PROFILE_COUNTER("Vulkan.MemoryAllocations", s_Allocations.load(std::memory_order_relaxed));
            FLING_PROFILE_COUNTER("Vulkan.MemoryAllocatedBytes", s_AllocatedBytes.load(std::memory_order_relaxed));
        }
    }

    bool GpuProfiler::IsOn()
    {
        return s_Clock.On;
    }

    void GpuProfiler::OnSubmit(CommandBuffer& t_Buffer)
    {
        GpuPassTimer* const Timer = t_Buffer.GetPassTimer();
        if (!s_Clock.On || Timer == nullptr || Timer->m_Passes.empty())
        {
            return;
        }
        // If the submission before was not read yet, its queries are reset by this one, so it is lost
        Timer->m_Frame = FrameSync::Frame();
        Timer->m_ProfileFrame = ProfilerBackend::CurrentFrame();
        Timer->m_SubmitNs = PlatformTime::SteadyNanoseconds();
        if (!Timer->m_Waiting)
        {
            Timer->m_Waiting = true;
            s_Waiting.push_back(Timer);
        }
    }

    void GpuProfiler::ReadFinished(const bool t_All)
    {
        if (s_Waiting.empty())
        {
            return;
        }
        FLING_PROFILE_SCOPE("Profiler.ReadGpuTimes");
        std::erase_if(s_Waiting,
                      [t_All](GpuPassTimer* t_Timer)
                      {
                          if (!t_All && !FrameSync::IsDone(t_Timer->m_Frame))
                          {
                              return false;
                          }
                          t_Timer->Read();
                          t_Timer->m_Waiting = false;
                          return true;
                      });
    }

    void GpuProfiler::OnMemoryAllocated(const VkDeviceSize t_Bytes)
    {
        s_Allocations.fetch_add(1, std::memory_order_relaxed);
        s_AllocatedBytes.fetch_add(t_Bytes, std::memory_order_relaxed);
    }

    // -------------------------------------------------------------------- GpuPassTimer

    GpuPassTimer::~GpuPassTimer()
    {
        std::erase(s_Waiting, this);
        if (m_Pool != VK_NULL_HANDLE)
        {
            vkDestroyQueryPool(s_Clock.Device, m_Pool, nullptr);
        }
    }

    void GpuPassTimer::OnBegin(VkCommandBuffer t_Commands)
    {
        m_Passes.clear();
        m_Open.clear();
        m_Ended.clear();
        if (!GpuProfiler::IsOn())
        {
            return;
        }
        if (m_Pool == VK_NULL_HANDLE)
        {
            VkQueryPoolCreateInfo Info = {};
            Info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
            Info.queryType = VK_QUERY_TYPE_TIMESTAMP;
            Info.queryCount = MaxPasses * 2;
            VK_CHECK_RESULT(vkCreateQueryPool(s_Clock.Device, &Info, nullptr, &m_Pool));
        }
        vkCmdResetQueryPool(t_Commands, m_Pool, 0, MaxPasses * 2);
    }

    void GpuPassTimer::BeginPass(VkCommandBuffer t_Commands, const StringView t_Name)
    {
        if (!GpuProfiler::IsOn() || m_Passes.size() == MaxPasses)
        {
            m_Open.push_back(NotTimed);
            return;
        }
        const uint32 Index = static_cast<uint32>(m_Passes.size());
        m_Passes.push_back({ProfilerBackend::RegisterName(t_Name), static_cast<uint32>(m_Open.size())});
        m_Open.push_back(Index);
        vkCmdWriteTimestamp(t_Commands, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m_Pool, Index * 2);
    }

    void GpuPassTimer::EndPass(VkCommandBuffer t_Commands)
    {
        if (m_Open.empty())
        {
            return;
        }
        const uint32 Index = m_Open.back();
        m_Open.pop_back();
        if (Index != NotTimed)
        {
            vkCmdWriteTimestamp(t_Commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_Pool, Index * 2 + 1);
            m_Ended.push_back(Index);
        }
    }

    void GpuPassTimer::Read()
    {
        struct Result
        {
            uint64 Ticks;
            uint64 Available;
        };
        Result Results[MaxPasses * 2] = {};
        const uint32 Count = static_cast<uint32>(m_Passes.size()) * 2;
        if (Count == 0)
        {
            return;
        }
        // No wait: a query that is not available gives 0
        vkGetQueryPoolResults(s_Clock.Device,
                              m_Pool,
                              0,
                              Count,
                              sizeof(Results),
                              Results,
                              sizeof(Result),
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        for (const uint32 i : m_Ended)
        {
            const Result& Start = Results[i * 2];
            const Result& End = Results[i * 2 + 1];
            if (Start.Available == 0 || End.Available == 0)
            {
                continue;
            }
            const uint64 StartTicks = Start.Ticks & s_Clock.ValidMask;
            if (!s_Clock.Calibrated)
            {
                // The GPU cannot start before the submit. The submission that waited the least gives the best estimate
                if (!s_Clock.HasReference)
                {
                    s_Clock.HasReference = true;
                    s_Clock.ReferenceTicks = StartTicks;
                    s_Clock.ReferenceNs = m_SubmitNs;
                }
                s_Clock.ReferenceNs += std::max<int64>(m_SubmitNs - s_Clock.ToCpuNs(StartTicks), 0);
            }
            if (!s_Clock.HasReference)
            {
                continue;
            }
            const uint64 Ticks = (End.Ticks - Start.Ticks) & s_Clock.ValidMask;
            ProfilerBackend::RecordGpuScope(m_Passes[i].Name,
                                            s_Clock.ToCpuNs(StartTicks),
                                            static_cast<int64>(static_cast<double>(Ticks) * s_Clock.PeriodNs),
                                            m_Passes[i].Depth,
                                            m_ProfileFrame);
        }
    }
} // namespace Fling

#endif // WITH_PROFILER
