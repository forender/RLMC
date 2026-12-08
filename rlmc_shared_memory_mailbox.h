#pragma once

// Cross-process, single-producer/single-consumer mailbox for Windows named shared memory.
// Every application payload still carries its original protocol header (and its own magic/version).
// The mapping header adds an independent transport magic/version, producer epoch, sequence/ack,
// heartbeat and consumer-session token. A writer never overwrites an unacknowledged message.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace rlmc::shared_memory
{
    inline constexpr std::uint32_t kTransportVersion = 1u;
    inline constexpr std::uint32_t kHeaderBytes = 64u;
    inline constexpr std::uint32_t kSlotHeaderBytes = 8u;
    inline constexpr std::uint32_t kPayloadOffset = kHeaderBytes + kSlotHeaderBytes;
    inline constexpr std::uint64_t kConsumerTimeoutMs = 2000u;

#pragma pack(push, 8)
    struct MappingHeader
    {
        std::uint64_t magicVersion;       // 0: (transport version << 32) | protocol magic
        std::uint32_t headerBytes;        // 8: always 64
        std::uint32_t capacityBytes;      // 12: complete protocol message, including its own header
        std::uint64_t producerEpoch;      // 16: changes each producer initialization/restart
        std::uint64_t producedSequence;   // 24: atomically published only after message copy completes
        std::uint64_t consumedSequence;   // 32: consumer acknowledgement after local copy completes
        std::uint64_t producerHeartbeatMs;// 40: Unix epoch milliseconds
        std::uint64_t consumerHeartbeatMs;// 48: Unix epoch milliseconds
        std::uint64_t consumerSession;    // 56: new token each consumer attach/restart
    };
#pragma pack(pop)
    static_assert(sizeof(MappingHeader) == kHeaderBytes, "shared-memory mailbox header layout changed");
    static_assert(offsetof(MappingHeader, producerEpoch) == 16);
    static_assert(offsetof(MappingHeader, producedSequence) == 24);
    static_assert(offsetof(MappingHeader, consumedSequence) == 32);
    static_assert(offsetof(MappingHeader, consumerSession) == 56);

    inline std::uint64_t UnixTimeMillis() noexcept
    {
        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        ULARGE_INTEGER t{};
        t.LowPart = ft.dwLowDateTime;
        t.HighPart = ft.dwHighDateTime;
        constexpr std::uint64_t kWindowsToUnixEpoch100ns = 116444736000000000ull;
        return t.QuadPart >= kWindowsToUnixEpoch100ns ? (t.QuadPart - kWindowsToUnixEpoch100ns) / 10000ull : 0ull;
    }

    inline std::uint64_t AtomicRead64(const void* address) noexcept
    {
        return static_cast<std::uint64_t>(InterlockedCompareExchange64(
            reinterpret_cast<volatile LONG64*>(const_cast<void*>(address)), 0, 0));
    }
    inline void AtomicWrite64(void* address, std::uint64_t value) noexcept
    {
        InterlockedExchange64(reinterpret_cast<volatile LONG64*>(address), static_cast<LONG64>(value));
    }

    inline std::uint64_t MakeSessionToken() noexcept
    {
        LARGE_INTEGER counter{};
        QueryPerformanceCounter(&counter);
        std::uint64_t token = (static_cast<std::uint64_t>(GetCurrentProcessId()) << 32) ^
            static_cast<std::uint64_t>(counter.QuadPart) ^ (GetTickCount64() << 13);
        return token == 0 ? 1u : token;
    }

    class PacketWriter
    {
    public:
        PacketWriter(const wchar_t* mappingName, std::uint32_t protocolMagic, std::uint32_t capacityBytes)
            : mappingName_(mappingName ? mappingName : L""), protocolMagic_(protocolMagic), capacityBytes_(capacityBytes),
              magicVersion_((std::uint64_t(kTransportVersion) << 32) | protocolMagic),
              mappingBytes_(std::size_t(kPayloadOffset) + capacityBytes) {}
        PacketWriter(const PacketWriter&) = delete;
        PacketWriter& operator=(const PacketWriter&) = delete;
        ~PacketWriter() { Close(); }

        bool OpenOrCreate()
        {
            if (view_) return true;
            if (mappingName_.empty() || capacityBytes_ == 0 || mappingBytes_ > MAXDWORD) return false;
            HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                0, static_cast<DWORD>(mappingBytes_), mappingName_.c_str());
            if (!mapping) return false;
            auto* view = static_cast<std::uint8_t*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, mappingBytes_));
            if (!view)
            {
                CloseHandle(mapping);
                return false;
            }
            mapping_ = mapping;
            view_ = view;
            Initialize(); // invalidate, set a new producer epoch, then publish the mapping magic last
            return true;
        }

        void Close() noexcept
        {
            if (view_) { UnmapViewOfFile(view_); view_ = nullptr; }
            if (mapping_) { CloseHandle(mapping_); mapping_ = nullptr; }
            producerEpoch_ = 0;
            observedConsumerSession_ = 0;
        }

        bool Ready() const noexcept { return view_ != nullptr; }

        // Refresh producer liveness without publishing a packet. RLCX carries collision
        // geometry, so render-only RLMV traffic (atlas/particle updates) may legitimately
        // leave the collision mailbox idle while the ReShade producer is still healthy.
        // Keep the check and write on the producer worker; Publish() still owns packet/ACK state.
        bool TouchProducerHeartbeat() noexcept
        {
            if (!view_ || AtomicRead64(view_) != magicVersion_) return false;
            const auto epoch = AtomicRead64(view_ + 16);
            if (epoch == 0 || epoch != producerEpoch_) return false;
            AtomicWrite64(view_ + 40, UnixTimeMillis());
            return true;
        }

        std::uint64_t ConsumerSession() const noexcept
        {
            if (!view_ || AtomicRead64(view_) != magicVersion_) return 0;
            const auto session = AtomicRead64(view_ + 56);
            const auto heartbeat = AtomicRead64(view_ + 48);
            const auto now = UnixTimeMillis();
            return session != 0 && heartbeat != 0 && now >= heartbeat && now - heartbeat < kConsumerTimeoutMs ? session : 0;
        }
        bool ConsumerSessionChanged()
        {
            const auto session = ConsumerSession();
            if (session == 0 || session == observedConsumerSession_) return false;
            observedConsumerSession_ = session;
            return true;
        }

        bool Publish(const void* packet, std::size_t bytes, std::uint32_t timeoutMs = 3000u)
        {
            if (!view_ || !packet || bytes == 0 || bytes > capacityBytes_ ||
                AtomicRead64(view_) != magicVersion_) return false;
            const std::uint64_t epoch = AtomicRead64(view_ + 16);
            if (epoch == 0 || epoch != producerEpoch_) return false;
            const ULONGLONG start = GetTickCount64();
            std::uint64_t consumerSession = 0;
            while (!TimedOut(start, timeoutMs))
            {
                AtomicWrite64(view_ + 40, UnixTimeMillis());
                consumerSession = ConsumerSession();
                if (consumerSession != 0) break;
                Sleep(1);
            }
            if (consumerSession == 0) return false;

            std::uint64_t previousSequence = AtomicRead64(view_ + 24);
            while (!TimedOut(start, timeoutMs))
            {
                if (AtomicRead64(view_) != magicVersion_ || AtomicRead64(view_ + 16) != epoch ||
                    ConsumerSession() != consumerSession) return false;
                AtomicWrite64(view_ + 40, UnixTimeMillis());
                const std::uint64_t consumed = AtomicRead64(view_ + 32);
                previousSequence = AtomicRead64(view_ + 24);
                if (consumed >= previousSequence) break;
                Sleep(1);
            }
            if (TimedOut(start, timeoutMs)) return false;

            const std::uint64_t sequence = previousSequence + 1u;
            *reinterpret_cast<std::uint32_t*>(view_ + kHeaderBytes) = static_cast<std::uint32_t>(bytes);
            *reinterpret_cast<std::uint32_t*>(view_ + kHeaderBytes + 4) = 0u;
            std::memcpy(view_ + kPayloadOffset, packet, bytes);
            MemoryBarrier();
            if (AtomicRead64(view_) != magicVersion_ || AtomicRead64(view_ + 16) != epoch ||
                ConsumerSession() != consumerSession) return false;
            AtomicWrite64(view_ + 24, sequence);

            while (!TimedOut(start, timeoutMs))
            {
                AtomicWrite64(view_ + 40, UnixTimeMillis());
                if (AtomicRead64(view_) != magicVersion_ || AtomicRead64(view_ + 16) != epoch ||
                    ConsumerSession() != consumerSession) return false;
                if (AtomicRead64(view_ + 32) >= sequence) return true;
                Sleep(1);
            }
            return false;
        }

    private:
        static bool TimedOut(ULONGLONG start, std::uint32_t timeoutMs) noexcept
        { return GetTickCount64() - start >= timeoutMs; }

        void Initialize()
        {
            AtomicWrite64(view_, 0u);
            auto* header = reinterpret_cast<MappingHeader*>(view_);
            header->headerBytes = kHeaderBytes;
            header->capacityBytes = capacityBytes_;
            producerEpoch_ = MakeSessionToken();
            AtomicWrite64(view_ + 16, producerEpoch_);
            AtomicWrite64(view_ + 24, 0u);
            AtomicWrite64(view_ + 32, 0u);
            AtomicWrite64(view_ + 40, UnixTimeMillis());
            AtomicWrite64(view_ + 48, 0u);
            AtomicWrite64(view_ + 56, 0u);
            *reinterpret_cast<std::uint32_t*>(view_ + kHeaderBytes) = 0u;
            MemoryBarrier();
            AtomicWrite64(view_, magicVersion_);
            observedConsumerSession_ = 0;
        }

        std::wstring mappingName_;
        std::uint32_t protocolMagic_{};
        std::uint32_t capacityBytes_{};
        std::uint64_t magicVersion_{};
        std::size_t mappingBytes_{};
        HANDLE mapping_{};
        std::uint8_t* view_{};
        std::uint64_t producerEpoch_{};
        std::uint64_t observedConsumerSession_{};
    };

    class PacketReader
    {
    public:
        PacketReader(const wchar_t* mappingName, std::uint32_t protocolMagic, std::uint32_t capacityBytes)
            : mappingName_(mappingName ? mappingName : L""), capacityBytes_(capacityBytes),
              magicVersion_((std::uint64_t(kTransportVersion) << 32) | protocolMagic),
              mappingBytes_(std::size_t(kPayloadOffset) + capacityBytes) {}
        PacketReader(const PacketReader&) = delete;
        PacketReader& operator=(const PacketReader&) = delete;
        ~PacketReader() { Close(); }

        bool TryRead(std::vector<std::uint8_t>& packet)
        {
            packet.clear();
            if (!view_ && !Open()) return false;
            if (AtomicRead64(view_) != magicVersion_) return false;
            const auto* header = reinterpret_cast<const MappingHeader*>(view_);
            if (header->headerBytes != kHeaderBytes || header->capacityBytes != capacityBytes_) return false;
            const auto epoch = AtomicRead64(view_ + 16);
            if (epoch == 0) return false;
            const auto now = UnixTimeMillis();
            AtomicWrite64(view_ + 48, now);
            if (epoch != producerEpoch_ || consumerSession_ == 0 || AtomicRead64(view_ + 56) != consumerSession_)
            {
                // A newly started reader claims a new consumer session. It acknowledges any old
                // in-flight slot first; the producer observes the new token and replays a snapshot.
                const auto produced = AtomicRead64(view_ + 24);
                AtomicWrite64(view_ + 32, produced);
                consumerSession_ = MakeSessionToken();
                producerEpoch_ = epoch;
                MemoryBarrier();
                AtomicWrite64(view_ + 56, consumerSession_);
                AtomicWrite64(view_ + 48, now);
                return false;
            }

            const auto produced = AtomicRead64(view_ + 24);
            const auto consumed = AtomicRead64(view_ + 32);
            if (produced <= consumed) return false;
            const auto bytes = *reinterpret_cast<const std::uint32_t*>(view_ + kHeaderBytes);
            if (bytes == 0 || bytes > capacityBytes_)
            {
                AtomicWrite64(view_ + 32, produced); // reject but acknowledge malformed slot to avoid deadlock
                return true;
            }
            packet.resize(bytes);
            std::memcpy(packet.data(), view_ + kPayloadOffset, bytes);
            MemoryBarrier();
            if (AtomicRead64(view_) != magicVersion_ || AtomicRead64(view_ + 16) != epoch ||
                AtomicRead64(view_ + 24) != produced || AtomicRead64(view_ + 56) != consumerSession_)
            {
                packet.clear();
                return false;
            }
            AtomicWrite64(view_ + 32, produced); // acknowledge only after a stable local copy exists
            AtomicWrite64(view_ + 48, UnixTimeMillis());
            return true;
        }

        bool Ready() const noexcept { return view_ != nullptr; }

        // Force a fresh consumer-session handshake on the next TryRead(). This is required
        // after declaring a producer timeout: otherwise the producer can resume with only a
        // heartbeat while the consumer's collision/render cache remains cleared. The producer
        // already treats a changed session token as a request to replay a full snapshot.
        void ResetConsumerSession() noexcept
        {
            consumerSession_ = 0;
        }

        bool ProducerActive() const noexcept
        {
            if (!view_ || AtomicRead64(view_) != magicVersion_) return false;
            const auto heartbeat = AtomicRead64(view_ + 40);
            const auto now = UnixTimeMillis();
            return heartbeat != 0 && now >= heartbeat && now - heartbeat < kConsumerTimeoutMs;
        }
        void Close() noexcept
        {
            if (view_) { UnmapViewOfFile(view_); view_ = nullptr; }
            if (mapping_) { CloseHandle(mapping_); mapping_ = nullptr; }
            producerEpoch_ = 0;
            consumerSession_ = 0;
        }

    private:
        bool Open()
        {
            if (mappingName_.empty() || capacityBytes_ == 0 || mappingBytes_ > MAXDWORD) return false;
            HANDLE mapping = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mappingName_.c_str());
            if (!mapping) return false;
            auto* view = static_cast<std::uint8_t*>(MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, mappingBytes_));
            if (!view) { CloseHandle(mapping); return false; }
            mapping_ = mapping;
            view_ = view;
            return true;
        }

        std::wstring mappingName_;
        std::uint32_t capacityBytes_{};
        std::uint64_t magicVersion_{};
        std::size_t mappingBytes_{};
        HANDLE mapping_{};
        std::uint8_t* view_{};
        std::uint64_t producerEpoch_{};
        std::uint64_t consumerSession_{};
    };
}
