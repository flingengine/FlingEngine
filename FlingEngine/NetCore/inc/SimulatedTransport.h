#pragma once

#include "FlingIntegers.h"
#include "NetCoreAPI.h"
#include "NetTransport.h"
#include "SimRandom.h"
#include "Strings/String.h"

#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace Fling
{
    class CommandLine;

    /**
     * How bad the network of a SimulatedTransport is. The times are for the round trip, and each way gets half, so it
     * is enough to wrap one end of a connection. The other values are for each way.
     */
    struct NETCORE_API NetSimSettings
    {
        /** Added to the round trip. */
        uint32 LagMs = 0;

        /** Up to this much more, random for each datagram. It does not change the order. */
        uint32 JitterMs = 0;

        /** Of the datagrams, how many are lost, arrive twice, or are held back so that later ones overtake them. */
        float LossPercent = 0.0f;
        float DuplicatePercent = 0.0f;
        float ReorderPercent = 0.0f;

        /** The size of the pipe, with 28 bytes of IP and UDP header for each datagram. 0: no limit. */
        uint32 BytesPerSecond = 0;

        /** The same seed and the same traffic at the same times give the same deliveries. */
        uint64 Seed = 1;

        /**
         * Reads "lag=100,jitter=10,loss=5,dup=1,reorder=2,rate=65536,seed=7". Every key can be left out.
         *
         * @return False, a text in t_OutError and t_Out unchanged for a key that is not known or a value out of its
         *         range (10 s, 100 %)
         */
        static bool Parse(StringView t_Text, NetSimSettings& t_Out, String& t_OutError);

        /**
         * Reads --net-sim. False, and a text in t_OutError, when its value is not valid, or when it is given in a
         * shipping build. t_OutEnabled says if the flag was there.
         */
        static bool FromCommandLine(const CommandLine& t_CommandLine,
                                    NetSimSettings& t_Out,
                                    bool& t_OutEnabled,
                                    String& t_OutError);
    };

    /**
     * Another transport with a bad network in between. What it does comes only from the seed, the traffic and
     * PlatformTime, so a test on a virtual clock is exact.
     *
     * It holds datagrams, and passes on those that are due in Send, Receive and Wait. The owner calls one of
     * these often, as a driver does. When it is destroyed, it gives the inner transport all that was sent and not lost,
     * at once. So the goodbye of a driver arrives.
     */
    class NETCORE_API SimulatedTransport final : public NetTransport
    {
    public:
        SimulatedTransport(std::unique_ptr<NetTransport> t_Inner, const NetSimSettings& t_Settings);
        ~SimulatedTransport() override;

        /** Takes every datagram up to MaxDatagramBytes. What the inner transport then refuses is lost. */
        uint32 Send(std::span<const Datagram> t_Datagrams, SocketResult& t_OutResult) override;
        uint32 Receive(std::span<Datagram> t_Datagrams, SocketResult& t_OutResult) override;
        bool Wait(std::chrono::nanoseconds t_Timeout) override;
        void Wake() override;
        NetEndpoint LocalEndpoint() const override;

        /** From now on. What is held keeps its time, so new datagrams can overtake it. The seed is only read at the
         * start.
         */
        void SetSettings(const NetSimSettings& t_Settings);

    private:
        struct HeldDatagram
        {
            NetEndpoint Remote;
            std::vector<uint8> Bytes;
            IpAddress Local;
        };

        /** One way through the network. */
        struct Direction
        {
            Direction(uint64 t_Seed, uint64 t_Stream) : Random(t_Seed, t_Stream) {}

            void Add(const NetSimSettings& t_Settings, int64 t_NowNs, const Datagram& t_Datagram);

            /** The time that the first one is due, or the largest int64. */
            int64 NextDueNs() const;

            /** In the order that they leave: by time, then by arrival. */
            std::map<std::pair<int64, uint64>, HeldDatagram> Held;
            SimRandom Random;
            uint64 NextOrder = 0;
            int64 LastDueNs = 0;

            /** When the pipe has sent all that is in it (BytesPerSecond). */
            int64 PipeFreeNs = 0;
        };

        /** Gives the inner transport what is due. */
        void FlushSend(int64 t_NowNs);

        /** Takes all that the inner transport has. */
        void PullReceive(int64 t_NowNs);

        std::unique_ptr<NetTransport> m_Inner;
        NetSimSettings m_Settings;
        Direction m_Outgoing;
        Direction m_Incoming;

        /** One datagram from the inner transport. */
        std::vector<uint8> m_ReceiveBuffer;
    };
} // namespace Fling
