#include "GpuProfiler.h"

#if WITH_PROFILER

#include "CommandBuffer.h"
#include "FrameSync.h"
#include "GraphicsHelpers.h"
#include "LogicalDevice.h"
#include "PhyscialDevice.h"
#include "PlatformTime.h"
#include "Profiling/GpuClock.h"
#include "Profiling/ProfilerBackend.h"

#include <algorithm>
#include <atomic>
#include <limits>

namespace Fling
{
    namespace
    {
        /** The time between two reads of the GPU clock. */
        constexpr int64 CalibrationIntervalNs = 100'000'000;

        VkDevice s_Device = VK_NULL_HANDLE;
        GpuClock s_Clock;
        /** True when the driver can say what the GPU clock is now. */
        bool s_Calibrated = false;
        bool s_On = false;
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
            // The GPU clock was read at some time in the call: take the middle of the shortest of a few calls, so
            // that one that the system interrupted does not count
            constexpr int Tries = 4;
            constexpr int64 GoodNs = 5'000;
            int64 BestNs = std::numeric_limits<int64>::max();
            uint64 BestTicks = 0;
            int64 MiddleNs = 0;
            for (int i = 0; i < Tries && BestNs > GoodNs; ++i)
            {
                uint64 Ticks = 0;
                uint64 Deviation = 0;
                const int64 BeforeNs = PlatformTime::SteadyNanoseconds();
                if (vkGetCalibratedTimestampsEXT(s_Device, 1, &Info, &Ticks, &Deviation) != VK_SUCCESS)
                {
                    return;
                }
                const int64 TookNs = PlatformTime::SteadyNanoseconds() - BeforeNs;
                if (TookNs < BestNs)
                {
                    BestNs = TookNs;
                    BestTicks = Ticks;
                    MiddleNs = BeforeNs + TookNs / 2;
                }
            }
            s_Clock.AddReference(BestTicks, MiddleNs);
        }

        /** VkPhysicalDeviceProperties::driverVersion as text. Vulkan leaves its layout to the vendor. */
        String DriverVersionText(const uint32 t_Vendor, const uint32 t_Version)
        {
            constexpr uint32 Nvidia = 0x10DE;
            if (t_Vendor == Nvidia)
            {
                // As NVIDIA writes it: 620.73.04
                const uint32 Patch = (t_Version >> 6) & 0xFF;
                return std::to_string(t_Version >> 22) + "." + std::to_string((t_Version >> 14) & 0xFF) +
                       (Patch < 10 ? ".0" : ".") + std::to_string(Patch);
            }
#if defined(_WIN32)
            constexpr uint32 Intel = 0x8086;
            if (t_Vendor == Intel)
            {
                return std::to_string(t_Version >> 14) + "." + std::to_string(t_Version & 0x3FFF);
            }
#endif
            return std::to_string(VK_VERSION_MAJOR(t_Version)) + "." + std::to_string(VK_VERSION_MINOR(t_Version)) +
                   "." + std::to_string(VK_VERSION_PATCH(t_Version));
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
        s_Device = t_Device.GetVkDevice();

        const VkPhysicalDevice Physical = t_Device.GetPhysicalDevice()->GetVkPhysicalDevice();
        uint32 Count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(Physical, &Count, nullptr);
        std::vector<VkQueueFamilyProperties> Families(Count);
        vkGetPhysicalDeviceQueueFamilyProperties(Physical, &Count, Families.data());
        const uint32 Bits = Families[t_Device.GetGraphicsFamily()].timestampValidBits;
        const VkPhysicalDeviceProperties& Props = t_Device.GetPhysicalDevice()->GetDeviceProps();
        s_Clock = Bits > 0 ? GpuClock(static_cast<double>(Props.limits.timestampPeriod), Bits) : GpuClock{};
        // The function is there only when the device was made with the extension
        s_Calibrated = vkGetCalibratedTimestampsEXT != nullptr && s_Clock.IsValid();
        if (s_Calibrated)
        {
            // Now, so that the first frame of a capture has the measured rate of the clock already
            Calibrate();
        }

        ProfilerBackend::SetMetadata("gpu", Props.deviceName);
        ProfilerBackend::SetMetadata("gpuDriver", DriverVersionText(Props.vendorID, Props.driverVersion));
        ProfilerBackend::SetMetadata("gpuClock",
                                     !s_Clock.IsValid() ? "none" : (s_Calibrated ? "calibrated" : "estimated"));
    }

    void GpuProfiler::Shutdown()
    {
        s_Device = VK_NULL_HANDLE;
        s_Clock = GpuClock{};
        s_Calibrated = false;
        s_On = false;
        s_Waiting.clear();
    }

    void GpuProfiler::BeginFrame()
    {
        const bool bOn = ProfilerBackend::IsCapturing() && s_Clock.IsValid();
        if (bOn && s_Calibrated &&
            (!s_On || PlatformTime::SteadyNanoseconds() - s_Clock.ReferenceNs() >= CalibrationIntervalNs))
        {
            Calibrate();
        }
        ReadFinished();
        s_On = bOn;
        if (bOn)
        {
            FLING_PROFILE_COUNTER("Vulkan.MemoryAllocations", s_Allocations.load(std::memory_order_relaxed));
            FLING_PROFILE_COUNTER("Vulkan.MemoryAllocatedBytes", s_AllocatedBytes.load(std::memory_order_relaxed));
        }
    }

    bool GpuProfiler::IsOn()
    {
        return s_On;
    }

    void GpuProfiler::OnSubmit(CommandBuffer& t_Buffer)
    {
        GpuPassTimer* const Timer = t_Buffer.GetPassTimer();
        if (!s_On || Timer == nullptr || Timer->m_Passes.empty())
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
            vkDestroyQueryPool(s_Device, m_Pool, nullptr);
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
            VK_CHECK_RESULT(vkCreateQueryPool(s_Device, &Info, nullptr, &m_Pool));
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
        // When the work before the pass is done, not when the GPU reads the command (the top of the pipe): some GPUs
        // read far ahead, and the passes would overlap
        vkCmdWriteTimestamp(t_Commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_Pool, Index * 2);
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
        vkGetQueryPoolResults(s_Device,
                              m_Pool,
                              0,
                              Count,
                              sizeof(Results),
                              Results,
                              sizeof(Result),
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        if (!s_Calibrated && Results[0].Available != 0)
        {
            // The GPU cannot start before the submit
            s_Clock.AddNotBefore(Results[0].Ticks, m_SubmitNs);
        }
        if (!s_Clock.HasReference())
        {
            return;
        }
        for (const uint32 i : m_Ended)
        {
            const Result& Start = Results[i * 2];
            const Result& End = Results[i * 2 + 1];
            if (Start.Available != 0 && End.Available != 0)
            {
                ProfilerBackend::RecordGpuScope(m_Passes[i].Name,
                                                s_Clock.ToCpuNs(Start.Ticks),
                                                s_Clock.DurationNs(Start.Ticks, End.Ticks),
                                                m_Passes[i].Depth,
                                                m_ProfileFrame);
            }
        }
    }
} // namespace Fling

#endif // WITH_PROFILER
