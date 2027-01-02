# NetCore plan: sockets, packets, streams, serializer

Status: C1 (sockets and transports), C2 (bits and the serializer), C3 (the protocol and streams) and C4 (HTTP) are done. Overview, module graph and order of work: [`networking.md`](networking.md). The gameplay side:
[`net-game.md`](net-game.md).

`NetCore` moves bytes between machines. It depends on Core only. It does not know what an entity, a
component or a sim frame is. A tool, a test or a chat client can use it with no world.

## 1. Layers

```
 NetGame streams (commands, relay, replication)      game code
 ------------------------------------------------------------------
 NetStream       each stream decides what to do when a packet is lost
 NetConnection   status, heartbeat, ping, sequence numbers, acks, send budget
 NetDriver       handshake, the table of connections, the net thread
 NetTransport    UDP | loopback | simulated            moves datagrams
 UdpSocket       Windows | POSIX                       the only OS code
```

Files, as in the other modules:

```
FlingEngine/NetCore/
  CMakeLists.txt        fling_add_module(NetCore PUBLIC_DEPS Core)
  inc/                  IpAddress.h, NetEndpoint.h, UdpSocket.h, TcpSocket.h, TcpListener.h,
                        NetTransport.h, NetDriver.h, NetConnection.h, NetSettings.h, NetPacket.h, NetAcks.h,
                        NetSendBudget.h, NetStream.h, MessageStream.h, BulkStream.h, BitWriter.h, BitReader.h, Quantize.h, NetNameTable.h, NetSerializer.h,
                        HttpClient.h, ...
  src/                  NetHost (the part of NetDriver on the net thread), HttpMessage (the rules of HttpClient)
  src/Platform/         OsRandomWindows.cpp, OsRandomPosix.cpp, SocketWindows.cpp, SocketPosix.cpp, HttpWinHttp.cpp, HttpCurl.cpp
```

## 2. Platform layer

The rule is the one of `Threading/`: **no public header includes an OS header**, and each OS has one `.cpp`. The OS is
picked at compile time, so there is no virtual call and no base class for sockets.

```cpp
/** An IPv4 or IPv6 address. 16 bytes in network order; IPv4 is stored as ::ffff:a.b.c.d. */
struct IpAddress
{
    std::array<uint8, 16> Bytes{};

    static std::optional<IpAddress> Parse(StringView t_Text);
    static IpAddress Loopback();        // 127.0.0.1
    static IpAddress Any();             // ::, every address of both families
    bool IsV4() const;
    bool operator==(const IpAddress&) const = default;
};

/** Where to send: an address and a port, in host order. "1.2.3.4:7777" or "[::1]:7777". */
struct NetEndpoint
{
    IpAddress Address;
    uint16 Port = 0;
    bool operator==(const NetEndpoint&) const = default;
};

enum class SocketResult : uint8 { Ok, WouldBlock, TooBig, Unreachable, Closed, Failed };

/** One datagram, in memory that the caller owns. */
struct Datagram
{
    NetEndpoint Remote;
    std::span<uint8> Bytes;
    IpAddress Local = IpAddress::Any();     // The address of this machine that it came to, or that it goes out from
};

/** A UDP socket that never blocks. Move only. The destructor closes it. */
class NETCORE_API UdpSocket
{
public:
    static std::optional<UdpSocket> Open(const UdpSocketDesc& t_Desc, String& t_OutError);

    /** Sends up to all datagrams, in order. Returns how many the OS took. The result says why it stopped at the next one. */
    uint32 Send(std::span<const Datagram> t_Datagrams, SocketResult& t_OutResult);

    /** Fills up to all datagrams with what has arrived. Returns how many. One that does not fit in its buffer comes back empty. */
    uint32 Receive(std::span<Datagram> t_Datagrams, SocketResult& t_OutResult);

    /** Sleeps until a datagram arrives, Wake is called, or the time is over. */
    bool Wait(std::chrono::nanoseconds t_Timeout);
    void Wake();

    NetEndpoint LocalEndpoint() const;
};
```

- **Calls take arrays.** On Linux they become `recvmmsg` and `sendmmsg`, one system call for many players. On Windows
  they are a loop at first.
- One dual-stack IPv6 socket serves both families. If the OS has no IPv6, it is an IPv4 socket.
- Differences that the `.cpp` files hide: `WSAStartup`, error codes, and on Windows `SIO_UDP_CONNRESET`. Without
  that last one, a client that closes makes the server's next receive fail.
- "Don't fragment" is set. A datagram that is too big for the network of this machine fails with `TooBig`, so we see it. On Linux this
  is `IP_PMTUDISC_PROBE`, which does not believe the messages about a smaller limit on the way: anyone can send a false one.
- A machine can have several addresses, and a server listens on all of them. An answer from another one than the client asked is
  dropped by the client or its router. So each datagram says its local address (`IP_PKTINFO`), and a server answers from that one.
- `HostResolver` turns a name into endpoints. The OS call blocks, so it runs on its own short thread, and the
  result comes back through a queue. The OS cannot stop a lookup, so the destructor of `HostResolver` waits for the ones
  that still run: up to some seconds when the name server does not answer.
- An `IpAddress` has no zone, so a link-local IPv6 address (`fe80::1%eth0`) cannot be used.
- `ws2_32` is linked PRIVATE.
- `HttpClient` uses the OS client, not our TCP socket.

### TCP

`TcpSocket` and `TcpListener` are for tools, databases and other systems that are not the simulation. **Game traffic never uses
them**: one lost TCP segment holds back everything after it.

- It is a plain stream of bytes, with no Fling header and no message boundaries, so it can talk to programs that are not ours. The
  system that uses it does its own framing, and checks every length that it reads.
- It is not a `NetTransport`, which moves separate datagrams.
- Nothing blocks except `Wait`. `Connect` only starts, and `FinishConnect` tells how it went. The caller has its own time limit.
- `Receive` tells a clean end (`Closed`) from a broken connection (`Failed`), after which bytes can be missing.
- `TcpListener` accepts connections from this machine only, unless it gets another address.
- `TcpListener::WaitForAny` lets one thread serve many connections: it sleeps until one of them, a new connection or a `Wake`
  needs it. The server of `Remote` (the `fling` tool) works this way.
- There is no encryption. A connection over the internet needs TLS, which is a decision of its own.

### Transports

`NetTransport` is an interface because there really are several at run time:

| Transport | Use |
| --- | --- |
| `UdpTransport` | The real one |
| `LoopbackTransport` | Two drivers in one process, through memory. Tests |
| `SimulatedTransport` | Wraps another one. Latency, jitter, loss, duplicates, reordering, a bandwidth limit. From a seed (`SimRandom`), on the platform clock, so a test on the virtual clock is exact |

`SimulatedTransport` also works in a real run, not in shipping builds: `--net-sim lag=100,jitter=10,loss=5`. The other keys are
`dup`, `reorder`, `rate` (bytes per second) and `seed`. NetCore reads the flag (`NetSimSettings::FromCommandLine`); the code that
makes the transport, later `NetSession`, calls it.

- `lag` and `jitter` are for the **round trip**, and each way gets half. So one end is enough, and `lag=100` gives a ping of 100 ms.
  The other values are for each way.
- `jitter` keeps the order, as a queue in a router does. Only `reorder` changes it, and `dup`, whose second copy comes later.
- Each datagram uses the same number of random draws, whatever the settings, so a change of one does not change what the others do.

## 3. Threads

One **net thread** (`Fling::Thread`, "Net Server" or "Net Client") owns the socket and the connections. It receives, checks,
handles acks, and sends. It never touches the ECS, as [`Skills/threading.md`](../Skills/threading.md)
asks.

```
 net thread                                   tick thread (between two sim frames)
 receive -> check -> acks -> NetEvent queue    ----> NetSession applies them
 send <- packet  <- write requests             <---- NetSession fills the streams
```

- The two directions are `ThreadQueue`s. Packet memory comes from a pool per connection, of at most 256 packets each way, so a flood cannot use
  more than its share. The buffers go back and forth, so a steady run does not allocate packet memory.
- **A packet is acked only after it is in the queue to the tick thread.** If the pool is full, because the tick thread
  hangs, the net thread drops the packet **before** it records the sequence. The sender then sees a loss, which is true. An ack for data that
  nobody read would lose it for good.
- **Two numbers for a packet.** The tick thread names each packet that it fills with a `PacketId`, its own count. The net thread
  gives the sequence number and the acks when it sends, so that they are fresh, and keeps the map from sequence to `PacketId`. Streams only
  see `PacketId`. Heartbeats have a sequence and no `PacketId`. A packet that was filled and then never sent is reported as `OnLost`, or its
  streams would wait for it forever.
- The net thread owns the send budget. It tells the tick thread how many bytes it may fill, and the tick thread
  fills no more than that. This number, the stats and two flags are not events: both threads see them in one small struct per connection, because only the newest value counts.
- `NetConnection` on the tick thread is a copy that is updated when the events are taken. No lock, and it does not change in the
  middle of a sim frame.
- Stream `Write`, `Read` and delivery calls run on the **tick thread**, so gameplay streams need no lock. The net thread hands
  over packets that are already checked, and lists of delivered and lost packets.
- **Tests and `--exec direct` have no net thread.** They call `NetDriver::Pump()`, which does the same work on the
  caller's thread. All time comes from `PlatformTime`, never from the OS directly. `Pump` takes no time of its own, because
  `SimulatedTransport` reads the same clock, and two times could disagree.
- The tick thread calls `NetDriver::Receive` before a sim frame, and `NetDriver::Send` after it.

## 4. The packet protocol

One UDP datagram is one **packet**. A packet is at most **1200 bytes** of UDP payload. That fits the IPv6 minimum MTU of
1280 bytes, and is the usual safe size for games. There is no path MTU discovery in v1.

```
 +------+--------------+-------+-----+----------+-----------+-------------------+
 | type | connectionId | seq   | ack | ackBits  | ackDelay  | stream sections   |
 | u8   | u64          | u32   | u32 | u64      | u16       | up to 1157 bytes  |
 +------+--------------+-------+-----+----------+-----------+-------------------+
```

16 bytes at the end stay unused for now, for the tag of a later encryption (section 8). So no stream has to change
its sizes then.

- **Sequence.** Each packet gets a new number, also when it carries old data again. **Packets are never sent
  again; streams put data again into new packets.** The wire has the low 32 bits. Both sides keep the full
  64-bit number. 16 bits were not enough: with `--net-timeout 0`, a server sends more than 32768 packets to a client that stands in a debugger for
  some minutes. After that, neither side could tell new packets from old ones.
- **Ack.** `ack` is the newest sequence received, and bit n of `ackBits` says that `ack - 1 - n` arrived. So each
  ack is sent up to 64 times, and a lost ack rarely matters. A packet with no ack counts as **lost** as soon as three
  newer packets are acked. To wait until it leaves the window would take about 2 s at 30 packets per second. It may have arrived all the same, only late, so "lost" is
  a guess: every stream must accept the same data twice, and an ack that comes after `OnLost` is ignored.
- **An ack goes out after at most 16 received packets**, also when there is nothing else to send. Else a burst (a join at full speed) could
  push packets out of the window before one ack was sent, and good packets would count as lost.
- **`ackDelay`** is how long the receiver held the packet `ack`, in steps of 10 µs, so the round trip time does not include
  the wait for the next send. The largest value, about 655 ms, means "at least this", and gives no ping sample.
- **`connectionId`** finds the connection. It is random, and 64 bits, so that someone who cannot see the packets cannot guess
  it. A player whose address changes (Wi-Fi to mobile) stays connected: the server sends a challenge to the new
  address, and moves the connection when the answer comes back.
- An old or repeated sequence is dropped by a replay window of 128 packets. It cannot be larger: each packet can bring 256 new messages of a
  channel, and the 16 bits of a message id tell only 32768 apart. With 256 packets, a very late one could bring back an id that by then means a new message.

### Packet types

`ConnectRequest`, `Challenge`, `ChallengeResponse`, `Accepted`, `Denied` (with a reason), `Payload`, `Heartbeat`,
`Disconnect` (with a reason).

### Handshake

```
 client                                              server
 ConnectRequest: version, schema hash          --->  checks the size and version. Keeps nothing
                                               <---  Challenge: cookie
 ChallengeResponse: the cookie                 --->  checks the cookie. Now it makes a connection
                                               <---  Accepted: connectionId, session facts
```

- **The nonce.** The client puts a random number of 64 bits in its request, and each answer has it. So nobody who does not see the packets can
  answer for the server, and the server knows a repeated answer from a new try.
- **The cookie** is a keyed hash (SipHash) of the client's address, its nonce and the time, with a key that the server makes at
  start. So the server can check it without keeping it. It is good for 10 s. The nonce of a connection that ended is kept for as long, so a late copy
  does not open a new one.
- **The server keeps no memory** for a client until the cookie comes back. So a flood of requests with false
  addresses cannot fill the table.
- **No amplification.** `ConnectRequest` and `ChallengeResponse` must be padded to the full 1200 bytes, and every answer is smaller.
- **New connections** are rate limited per network (a /24 or a /56: 20 per second, in a table of fixed size). That check comes after the cookie. A limit on the
  requests would let anyone use up the rate of a network with false addresses, and lock its players out. A challenge is cheap and small, so the requests need none.
- One address can have only so many connections (a setting). For IPv6 it is one /56, because one site has all of its addresses.
- **A client that gives up** during the handshake answers a late `Accepted`, or a heartbeat of the connection that it does not know, with a `Disconnect`. So the server does not keep a player who is not there. If the program of the client ended, only the timeout helps.
- **A client that starts again** on the same address and port makes its old connection end on the server. So one driver has at most one connection to one server.
- **A late answer changes nothing.** The server keeps the time of the newest cookie of a connection. An answer with an older one, from a try that the client
  gave up or from the address that it had before, does not end the connection and does not move it. When one driver tries again to reach the same server, its older try
  ends at once. An older connection that is open ends when the newer one is accepted.
- A host name can have several addresses. The requests go to them in turn, and the first one that answers is taken.
- **`Accepted` can be lost.** The client then sends `ChallengeResponse` again, and the server answers with the same `Accepted`. It does not
  make a second connection.
- The **schema hash** covers the protocol version, the registered streams, and whatever the user of NetCore adds
  (NetGame adds its types). A different build is refused with a clear reason, not a crash later.

### Connection status

`NetConnection` is one connection, seen from one end. A client has one, to the server. A server has one per client.

```
 Disconnected -> Resolving -> Connecting -> Connected <-> Unstable
      ^              |            |             |            |
      +--------------+------------+-------------+------------+     always with a NetDisconnectReason
```

```cpp
enum class NetConnectionStatus : uint8
{
    Disconnected,
    Resolving,      // looking up a host name
    Connecting,     // the handshake
    Connected,
    Unstable,       // connected, but nothing has arrived for a while. Show a "connection problem" icon
};

enum class NetDisconnectReason : uint8
{
    None,
    LocalRequest,       // this side called Disconnect
    RemoteRequest,      // the other side left or shut down
    HostNotFound,
    NoAnswer,           // the handshake got no answer
    TimedOut,           // was connected, then silence
    ServerFull,
    VersionMismatch,    // another build or schema
    Kicked,             // with a text from the game
    BadData,            // a packet that no correct build sends
};

/** One connection. Read it on the tick thread. */
class NETCORE_API NetConnection
{
public:
    NetConnectionStatus Status() const;
    NetDisconnectReason DisconnectReason() const;
    const NetEndpoint& Remote() const;

    /** The smoothed round trip time, and more. Zero until the first ack. */
    const NetStats& Stats() const;

    void Disconnect(NetDisconnectReason t_Reason, StringView t_Text = {});
};
```

- A change of status is also a `NetEvent`, so nothing is missed between two looks.
- `Disconnect` changes nothing until the next `NetDriver::Receive`, like every other change.
- What the game gave to `Send` before `Disconnect` goes out first, once. Nobody sends it again when it is lost.
- **A player who is kicked at once** can lose the `Accepted`, and then does not know the id of the goodbye. So the server answers the repeated
  `ChallengeResponse` with the same `Accepted`, and the goodbye twice: that is never more bytes than it got. Only a server can give the reason `Kicked`.
- `Disconnect` is sent three times, 50 ms apart, because nobody answers it. When the program ends, all three go at once. If all are lost, the other side times out.

### Heartbeat and timeouts

**Each side sends a packet at a constant rate, at least one every 100 ms, for as long as the connection lives.** A
`Payload` counts, so in play the normal traffic is the heartbeat. When there is nothing to send, the net thread sends a
`Heartbeat`: a header with the acks, and one more byte.

- It comes from the **net thread**. So a client that loads a level, or a server in a long hitch, stays connected.
- The extra byte says if the **game** is alive too: whether the tick thread has used the connection in the last
  2 s. So the server can tell "his network is gone" from "his game hangs", and the game can decide to remove a player
  that hangs.

| Setting (`[Net]` in `EngineConf.ini`) | Default | What happens |
| --- | --- | --- |
| `HeartbeatMs` | 100 | The longest time between two packets. Both sides need the same value |
| `UnstableMs` | 1000 | Nothing arrived for this long: `Unstable`. The next packet makes it `Connected` again |
| `TimeoutMs` | 10000 | Nothing arrived for this long: `Disconnected`, `TimedOut` |
| `ConnectRetryMs` | 250 | The handshake packet is sent again |
| `ConnectTimeoutMs` | 5000 | `Disconnected`, `NoAnswer` |
| `StartBytesPerSecond`, `MinBytesPerSecond`, `MaxBytesPerSecond` | 32768, 8192, 262144 | The send budget (section 6) |

NetCore cannot see the config file, which is in Resources. So these are the struct `NetSettings`, and the code that makes the driver (NetGame) reads the file.

`--net-timeout 0` turns both timeouts off, so a breakpoint does not end the connection. Another number sets `TimeoutMs`.

### Ping

Ping is the round trip time. It needs no packet of its own: each ack gives a sample.

```
 sample = time the ack arrived - time the packet was sent - ackDelay
 ping   = ping + (sample - ping) / 8
 jitter = jitter + (|sample - sample before| - jitter) / 4
```

- The jitter is the step from one sample to the next, not the distance to the average. A queue that fills slowly is far from the average, but it is
  not jitter, and the send budget (section 6) must see it. The price: a path whose delay changes by 100 ms and more, and only a few times in a
  second, looks the same as a queue, and gets less through.
- A sample is taken only when the packet named by `ack` itself is acked for the first time, because `ackDelay` is about that
  packet. One that is only in `ackBits` gives no sample. Times are from `PlatformTime`, taken on the net thread. So the rate of the sim
  frames and the rendered frames is not in the number.
- `NetStats` has `PingMs`, `JitterMs`, the lowest ping of the last 10 to 15 s, the loss in percent, and the bytes and packets
  per second each way.
- The server measures its own ping to each client. `ackDelay` is the one number in it that the client says. A client that says too much
  gets a ping that is too low. A client that holds its acks back and says too little gets one that is too **high**. So a rule of the game that trusts the ping
  needs its own limit, such as the 200 ms for shots ([`net-game.md`](net-game.md) section 11). The result is never under zero.

## 5. Streams

This is the part taken from Unreal's Iris. An Iris data stream writes its own part of each packet, keeps a record of
what it wrote, and later hears whether that packet arrived. That gives each kind of data its own meaning
of "reliable", with no single global queue.

```cpp
enum class StreamWriteResult : uint8
{
    NoData,     // Nothing written. The other side does not hear of this stream
    Done,       // Wrote all it wants to in this packet
    HasMore,    // Has more, if the budget allows another packet. Also when nothing fitted into this one
    Failed,     // The other side takes nothing. The connection ends with TimedOut
};

/** One kind of data on a connection. All calls are on the tick thread. */
class NetStream
{
public:
    virtual ~NetStream() = default;

    /** Write into the space that is left. Remember under t_Info.Packet what was written. t_Info also has the time and the ping. */
    virtual StreamWriteResult Write(BitWriter& t_Out, const NetWriteInfo& t_Info) = 0;

    /** Read what the other side's Write made. False: the data is bad, and the connection closes. A newer packet has a higher sequence. */
    virtual bool Read(BitReader& t_In, uint64 t_Sequence) = 0;

    /** Exactly one of these comes for each packet that Write put data in, as soon as it is known. Not in packet order. */
    virtual void OnDelivered(PacketId t_Packet) = 0;
    virtual void OnLost(PacketId t_Packet) = 0;
};
```

Each section in a packet is `streamId` (u8), `bitCount` (14 bits), then the bits. The reader gives a stream only its own bits. A
stream that reads past them, or leaves some, fails and cannot damage another stream. A stream writes into a buffer of its own, which is
then copied into the packet. So it cannot touch or rewind the part of another one, and the count is known before the bits.

A stream gets the plain `BitWriter`. One that sends names makes its own `NetWriter` with its own name table, because only the stream
knows whether the other side reads everything in a packet (section 7).

Streams write in the order that they are registered, so the first one never starves. The list is fixed before the
handshake and is part of the schema hash. Each has a budget class:

- `Always`: one packet in each `Send`, also with no budget. Commands. What it spends too much is a debt, of at most one burst (a quarter of a second), so the others do not wait long when the network is good again.
- `Normal`: while there is budget.
- `Spare`: only while more than half of the saved budget is left, so that a large payload takes nothing from the next sim frame.
- **Nobody starves.** `Always` streams alone can need more than the smallest budget: 120 bytes at 60 sim frames per second do. So a stream that could write nothing
  for a quarter of a second gets a packet of its own, also with no budget. Only one stream gets one in that time: the one that waited longest. Without that, a
  reliable message or a payload would wait for good, on a connection that looks healthy. There are no such turns while the circuit breaker of section 6 is on.

| Stream | Module | When a packet is lost |
| --- | --- | --- |
| `MessageStream` | NetCore | Sends the messages again, in a new packet |
| `BulkStream` | NetCore | Sends the missing blocks again. For a large payload (state for a late join). Uses only spare budget |
| `CommandStream` | NetGame | Nothing: each packet has all commands that are not acked yet |
| `RelayStream` | NetGame | Nothing: the same |
| `ReplicationStream` | NetGame | Nothing: its baseline did not move, so the next delta has the change, with the **newest** value |

**What differs from Iris.** Iris has filters, priorities and copies of the object state in the same library. Here those are in
NetGame. Iris keeps one quantized copy of the state and shares the work between connections: NetGame does the
same. We do not copy its RPCs: a request is a queue component, or a message.

### Reliable messages

`MessageStream` has channels. The game registers them:

| Mode | Use |
| --- | --- |
| `ReliableOrdered` | Chat, score events, session control. A lost message holds back later ones **on its channel only** |
| `ReliableUnordered` | Independent events |
| `Unreliable` | Cosmetic events. Newest wins, old ones are dropped: when the channel is full, and after a quarter of a second of waiting (for the budget, behind a busy channel, or in a break of the network), and one step of the game more, so that a hitch does not drop what had no chance yet. Not one that is partly sent, or a large one would never arrive |

- Each message has a 16-bit id. The sender keeps a message until a packet that had it is acked. It goes again at once when its packet is reported as lost, or after 1.25 round trips and the time of one heartbeat. That time is for the ack, which waits for the next packet of the other side: without them, every message would go twice on a fast network.
- At most 256 unacked messages per channel, and 256 KiB. The receiver holds the same, so the sender can never send one
  that the receiver has no place for. When a channel is full, `MessageStream::Send` returns false. One that stays full for `TimeoutMs`, with nothing of it arriving, closes the connection (`TimedOut`). Time in which the stream had no budget does not count.
- A message of more than 256 bytes is split into pieces of 256 bytes. So it also goes on when the streams before it leave only a small space. The limit is 16 KiB. Larger data uses `BulkStream`.
- A piece of an unreliable message goes once. A long silence can lose more than 32768 of them, so the receiver uses the packet sequence to know that an id is newer.
- Channels write in the order of the list, as the streams do.
- **What nobody takes has a limit**, because the other side can send what it wants: 16 MiB for messages, and the size of the largest payload and 512 KiB for `BulkStream`. Both are more than one `Receive` can bring after a long hitch. More ends the connection.
- Names in a message are sent as their hash, because a message can wait behind a lost one (section 7).

`BulkStream` sends one payload after the other, in blocks of 512 bytes, with at most 1024 blocks on their way. The receiver allocates for the blocks that arrive, not for the
size that the packet says. The largest payload is 16 MiB, or what the game sets. It has a direction (to the client, to the server, or both), so a server that only sends does not take payloads from clients.

So we have ordering in three places, and only where it is needed: packets by sequence, messages by channel, and game
data by sim frame number.

## 6. Send rate and congestion

- Each connection has a budget in bytes per second (a token bucket). Streams stop when it is empty.
- It starts at 32 KiB/s, grows slowly while packets arrive, and drops by a third when too much is lost, or when the round
  trip time is twice its minimum and longer than it by 50 ms and twice the jitter, which means a queue. It changes at most once per round trip, grows by one packet, and only while it is used. Limits are set per driver.
- **The loss is judged over 100 packets** (over 10%), or 20 when it is very high (over 30%). With 10 packets, as it was at first, a network
  that always loses 5% got a tenth of what it can carry, because 2 of 10 are often lost by chance. From 20 packets on, more than 10%
  stops the growth, and after a drop it stays there until 20 packets were better.
- What this costs: in a pipe that is too small, the queue gets a little longer before the rate drops. With a pipe of 16 to 128 KiB/s and a
  ping of 30 ms, a payload that fills it makes the mean ping 58 to 87 ms (it was 46 to 79).
- **Connections that share one pipe**, as the upload of a player who is also the server: with a buffer of one second, 4 in 64 KiB/s and 16 in
  256 KiB/s have a mean ping of about 100 ms. Each budget is on its own. So with a short buffer (100 ms) the connections that fill a pipe with
  payloads share it badly, and many of them lose up to a quarter of their packets. A server that knows its upload must
  set `MaxBytesPerSecond` to its part. A budget for the whole driver can come later.
- Commands and acks are always sent. If a connection gets nothing through for a second, three round trips or three heartbeats, it sends only those (a circuit
  breaker, as RFC 8085 asks of UDP applications).
- **Known limit**: a client can make the server read up to 256 full packets in each `Receive`. Full of empty messages, that is 4 to 8 ms of
  CPU time. A limit per connection comes with the session layer, which knows what a player may send.
- `NetConnection::StreamStats` has the bits of each stream. The sums of all connections go to `FLING_PROFILE_COUNTER` (its names are fixed in the code, so there is none per stream), and later to an editor window.
- A profile capture with `--profile-net` has each packet, and what each stream wrote in it. `FlingProf net` shows the bandwidth by stream, the
  latency and the CPU time ([`Skills/profiling.md`](../Skills/profiling.md#the-network)).

### What a server costs

`NetCoreTests "[NetCost]"` measures it. On one core of a Linux server, for each client and sim frame at 60 Hz, with 300 bytes of state out and 40 bytes in:
the net thread 4.9 us, `NetDriver::Receive` 0.26 us and `NetDriver::Send` 0.34 us.

- Nearly all time of the net thread is in the kernel, which sends one datagram in about 3.5 us.
- **No batches over several connections.** One `sendmmsg` with 32 datagrams saves only 9% for each, and each connection would need a way to take a packet back that the
  OS did not take. Windows has no such call for other addresses.
- **A request with a false address costs nearly the same on a full server.** It finds its nonce in a tree, not in a list of all clients: 0.36 us with 400 clients, where the list took 2.6 us.
  A client with a real address and a good cookie still makes the server go through all its clients, when it makes a new connection.

## 7. Bits and the serializer

`BitWriter` and `BitReader` pack bits into a fixed buffer, in little-endian order on every platform.

**The reader does not trust its data.** This is the most important rule of the module:

- A read past the end sets a sticky error, and returns zero from then on. The caller checks once, at the end.
- Every count and length has a maximum in the call. There is no overload without it. Nothing is allocated from
  a size in the packet before the size is checked against the bits that are left.
- An enum out of its range, a NaN or an infinity in a float, and a bad UTF-8 text are errors.

**One function for both directions**, so that write and read cannot disagree. The archive is a template
parameter, so there is no virtual call per field:

```cpp
struct ChatMessage
{
    uint32 Sender = 0;
    String Text;
};

template <>
struct NetSerializer<ChatMessage>
{
    template <typename Archive>
    static void Serialize(Archive& t_Ar, ChatMessage& t_Value)
    {
        t_Ar.Bits(t_Value.Sender, 8);
        t_Ar.Text(t_Value.Text, 256);      // the maximum length is required
    }
};
```

`NetWriter` and `NetReader` are the two archives. Built-in calls:

| Call | Bits |
| --- | --- |
| `Bool` | 1 |
| `Bits(value, n)`, `Ranged(value, min, max)` | n, or as few as the range needs |
| `Enum(value, last)` | As few as 0 to `last` needs |
| `VarUint`, `VarInt` | Groups of 8. Small numbers are short |
| `Float` | 32, exact |
| `Quantized(value, range)` | As few as the range needs. A `QuantizedRange` is made once, from min, max and step |
| `Vec3Quantized`, `QuatSmallest3` | For example 3 x 16, and 2 + 3 x 10 |
| `Name` | Its 64-bit hash the first time, then a short id once the other side has acked it (like Iris's net tokens) |
| `Text(value, max)`, `Array(value, max)`, `Bytes(value, max)` | A length, then the data |

- **There is one way to write a value**, and the reader accepts no other. So a value that was read and is written again gives the same bits.
  Three are free: the size of a `DeltaInt`, the full form of a name, and `Changed`, which a writer can also set for a value that did not change.
- **The writer checks too.** A value that its call does not allow sets an error on the writer, so our own bug does not
  close the connection of the other side. A quantized value outside of its range is not an error: it is moved into the range.
- An element of an `Array` has at least one bit. So the bits that are left limit the count, whatever the packet says.
- The ids of names (`NetNameTable.h`) are for one direction of one connection, at most 4096. When a packet is acked, the other side must have
  read every name in it, before it reads a later packet. So data that can be skipped (an update for an entity that the client does not know), data that
  waits (a message behind a lost one, section 5), and bits that are copied to several connections must not use them: they send the hash.
- An `Object` or `Delta` can be at most 32 deep in others, so a type that contains itself cannot use all of the stack.

**Delta calls** take the value and a baseline that both sides have: `Changed(value, baseline)` writes one bit, and
`DeltaInt(value, baseline, sizes)` writes a small difference in few bits. `DeltaRanged` is the same with a minimum and a maximum that the reader checks: use it for quantized numbers. A type can add
`SerializeDelta(ar, value, baseline)` next to `Serialize`. Which baseline to use is NetGame's work
([`net-game.md`](net-game.md) section 8, "Delta serialization").

Quantizers use only `+ - * /`, `floor`, and `sqrt` for rotations. All are exact to the last bit, so each platform gets the same bits, and
`Quantize(Dequantize(q)) == q` always. For a rotation with two parts that are nearly equal, the encoder looks for a code that
has this rule, and the reader refuses the others. NetGame depends on that rule. A `float` cannot hold it when the values are large next to the
step, so a range is an error at registration if its largest absolute value, or its size, is more than 2^22 steps. With steps of 0.001 m, that is about 4 km from the origin. A signed range has a **symmetric** mode, whose middle step is exactly 0.

NetGame does not ask for such a function per component: it makes the serializer from the reflected fields. Only
messages and special types write one.

## 8. Encryption (later)

**Not in v1.** Packets are plain text, for local development, LAN and tests. There is no phase, class or setting for encryption
until we need it. What we do now, so that it fits later: 16 free bytes in each packet, a 64-bit sequence on both
sides, and a protocol version in the handshake.

Without it, the server cannot prove who a player is (see "Profiles" in [`net-game.md`](net-game.md) section 10), and someone on the
same network can read and change packets. So **it must be done before the first public online release**. A shipping build
logs a warning when it listens on a public address without it.

The design for that day:

| Mode | When | What |
| --- | --- | --- |
| **Token** (later) | Online games | The player logs in to your backend over HTTPS. It returns a **connect token**: a public part with the two keys and the server's address for the client, and a private part, sealed with a key that only the backend and the servers have. The server opens the private part and knows the player's id and the keys. This is the design of the open netcode standard |
| **Open** (now) | LAN, development, tests | No proof of identity and no encryption |

- One cipher: ChaCha20-Poly1305 (RFC 8439), with the header as authenticated data. Each direction has its own key. The
  nonce is the packet's 64-bit sequence, so it never repeats. The connection keys are derived from the token's
  keys and a fresh value from each side, so a token that is used again does not repeat a key and nonce.
- A token is valid for a short time (about 45 s), for one server list, and for one use.
- Random keys come from the OS (`BCryptGenRandom`, `getrandom`), never from `Random` or `SimRandom`.
- We do not design a key exchange. The keys come through HTTPS, from the OS's TLS.
- Our own code or a vetted library: decide then ([`networking.md`](networking.md), section 4).

Encryption stops other people from reading or changing packets. It does **not** stop the player: they own the client
and its keys. That is the server's job ([`net-game.md`](net-game.md) section 11).

## 9. HTTP

For a backend: log in, player profiles, a server list, telemetry. Never for gameplay.

```cpp
struct HttpRequest
{
    HttpMethod Method = HttpMethod::Get;
    String Url;                                  // https only, unless the host is localhost
    std::vector<HttpHeader> Headers;
    std::vector<uint8> Body;
    std::chrono::milliseconds Timeout{10'000};
    uint32 MaxResponseBytes = 1024 * 1024;
};

struct HttpResponse
{
    HttpError Error = HttpError::None;           // no answer: DNS, TLS, timeout, too big
    String ErrorText;                            // for a log
    int32 Status = 0;
    std::vector<HttpHeader> Headers;
    std::vector<uint8> Body;
};

/** Runs requests on one worker thread. Poll gives the finished ones to the caller's thread. */
class NETCORE_API HttpClient
{
public:
    HttpHandle Send(HttpRequest t_Request);
    void Cancel(HttpHandle t_Handle);
    bool Poll(HttpHandle& t_OutHandle, HttpResponse& t_OutResponse);
};
```

- **The library behind it can be changed without a change to any caller.** Game and engine code sees only the types above. They have no WinHTTP or
  libcurl type, option or error code in them. Each library is one file in `src/Platform/` that implements `HttpBackend` (start, cancel, run, take a
  finished one). So a new library, or the SDK of a console, is one new file.
- The rules are in shared code: the checks of the URL and the headers, the queue (16 requests run at a time), the timeout, the size limits. One set of
  tests runs against each library. So they all behave the same.
- Now: WinHTTP on Windows. On Linux, libcurl loaded at run time with `DynamicLibrary`; with no libcurl, or one older than 7.66, a request
  fails with `HttpError::NotAvailable`. The build needs no header of libcurl: `HttpCurl.cpp` declares the few functions that it uses.
- Certificates are always checked, and TLS is 1.2 or newer. There is no option to turn it off. CTest checks that an unknown signer is refused. That a good certificate is accepted, and that one for another host is refused, needs a signer that the system trusts, so those two are checked by hand: after a change of the library or its options, run the hidden test `[.HttpCertificate]` with `FLING_TEST_HTTPS_URL` set to such a server.
- `http` is only for `localhost` and loopback addresses, and those never go through a proxy. For other hosts the proxy settings of the system are used.
- A redirect is not followed: the caller gets the 3xx answer. A redirect could send a token to another host. There are no cookies and no automatic log in.
- The URL is checked by our own strict parser, and the library gets a URL made from the parts. So no library can read it in another way than we did. A path with a `.` or `..` part is refused, because WinHTTP would ask for another path and libcurl would not.
- A body is given as the server sent it. Compression is not asked for and not undone.
- A request can have been done by the server also when the answer is an error, or after `Cancel`. The client never sends one again by itself. Libraries do that when a connection that was used before turns out to be closed, so each request has a connection of its own. That costs a TLS handshake for each, which is fine for the few requests of a game.
- The timeout is for the whole request, by `PlatformTime`, and it also runs while the request waits for its turn.
- A fixed system must not call it. `FLING_SIMULATION_FORBID` guards `Send` and `Poll`, as for `Timing`.
- No HTTP server, no WebSocket.

## 10. Phases and tests

| Phase | Done when |
| --- | --- |
| **C1** Sockets and transports | Localhost round trip on Linux and Windows. Address parsing table. `SimulatedTransport` gives the same delivery list for the same seed |
| **C2** Serializer | Round trip of every call at its limits. Each step of a quantized range gives itself back, also at the largest range, a range far from zero (100000 to 100100) is refused, and a symmetric one gives exactly 0. Same bytes from MSVC, GCC and Clang (a pinned hash). A fuzzer runs clean under ASan and UBSan |
| **C3** Protocol and streams | At 30% loss, with reordering and duplicates: every reliable message arrives once and in order; every packet gets exactly one of `OnDelivered` and `OnLost`; sequence wrap. With a tick thread that stops until the pool is full, nothing that was acked is missing. A burst of 200 packets with no loss counts none as lost. A flood of false requests makes no connection, and a lost `Accepted` makes only one. On the virtual clock: each status and each reason in the tables above, the heartbeat of an idle connection, and the ping within 1 ms of the simulated one |
| **C4** HTTP | Against a small local test server: success, timeout, too big, cancel, bad certificate. The same tests for each library. No file outside `src/Platform/` includes a header of WinHTTP or libcurl |

## 11. Sources

- Iris: [introduction](https://dev.epicgames.com/documentation/en-us/unreal-engine/introduction-to-iris-in-unreal-engine),
  [components](https://dev.epicgames.com/documentation/en-us/unreal-engine/components-of-iris-in-unreal-engine),
  [glossary](https://dev.epicgames.com/documentation/en-us/unreal-engine/glossary-of-iris-terms-in-unreal-engine),
  [`UDataStream`](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/IrisCore/UDataStream),
  [`EWriteResult`](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/IrisCore/UDataStream/EWriteResult).
  The public pages do not describe the packet layout or delta compression, so those parts here are our own.
- [Reliable ordered messages](https://www.gafferongames.com/post/reliable_ordered_messages/) and
  [packet fragmentation](https://www.gafferongames.com/post/packet_fragmentation_and_reassembly/), Gaffer On Games
- [The netcode standard](https://github.com/mas-bandwidth/netcode/blob/main/STANDARD.md): connect tokens, challenge, replay window
- [RFC 8085](https://www.rfc-editor.org/rfc/rfc8085): message size and congestion rules for UDP
