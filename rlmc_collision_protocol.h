#pragma once

// RLCX v5: acknowledged named shared-memory mailbox from ReShade to BakkesMod. Solid/liquid blocks are derived from the existing RLMV cache; live entity AABB proxies are derived from RLME and feed the Rocket League car-vs-mob solver. Each packet keeps its original RLCX magic/version. No separate BlockEntity collision transport. Vertices are already in Rocket League world coordinates.
#include <cstddef>
#include <cstdint>

namespace rlmc::collision
{
    inline constexpr std::uint32_t kMagic = 0x58434C52u; // little-endian bytes "RLCX"
    inline constexpr std::uint16_t kVersion = 5u;
    inline constexpr wchar_t kSharedMemoryName[] = L"Local\\RLMC_PacketMailbox_RLCX_v1";
    inline constexpr std::uint32_t kHeaderBytes = 68u;
    inline constexpr std::uint32_t kMaxPayloadBytes = 4u * 1024u * 1024u;
    inline constexpr std::uint32_t kMaxBlocksPerSection = 4096u;
    // Custom baked terrain blocks may have far more triangles than a cube.
    // The total packet byte cap remains the primary aggregate safety bound.
    inline constexpr std::uint32_t kMaxTrianglesPerBlock = 4096u;
    inline constexpr std::uint32_t kFluidMaterialMode = 4u; // RLMV translucent fluid mesh layer.
    inline constexpr std::uint32_t kWaterFluidCollisionStateId = 0xFFFFFFFDu;
    inline constexpr std::uint32_t kLavaFluidCollisionStateId = 0xFFFFFFFCu;
    inline constexpr std::uint32_t kLivingEntityMaterialMode = 5u;
    inline constexpr std::uint32_t kLivingEntityCollisionStateId = 0xFFFFFFFBu;
    inline constexpr std::uint32_t kBlockFlagSlime = 1u << 0;
    inline constexpr std::uint32_t kBlockFlagFire = 1u << 1; // a full Minecraft-cell burn hazard; never a solid collider.

    enum class MessageType : std::uint16_t
    {
        SectionUpsert = 1,
        SectionRemove = 2,
        WorldReset = 3,
        Heartbeat = 4,
        // Living-entity AABB proxies only; sectionX carries the Minecraft entity ID and Y/Z are zero.
        LivingEntityUpsert = 5,
        LivingEntityRemove = 6
    };

#pragma pack(push, 1)
    struct Header
    {
        std::uint32_t magic;
        std::uint16_t version;
        std::uint16_t type;
        std::uint32_t headerBytes;
        std::uint32_t payloadBytes;
        std::uint64_t worldGeneration;
        std::uint64_t sequence;
        std::int32_t sectionX;      // section coordinate for section messages; entity ID for living messages
        std::int32_t sectionY;      // section coordinate for section messages; zero for living messages
        std::int32_t sectionZ;      // section coordinate for section messages; zero for living messages
        std::int32_t groundY;
        std::uint32_t blockCount;
        std::uint64_t timestampMs;
        std::uint32_t materialMode; // RLMV material 0..4 or kLivingEntityMaterialMode for living-entity AABB proxies
        std::uint32_t reserved; // must be zero
    };

    struct BlockHeader
    {
        std::int32_t blockX;
        std::int32_t blockY;
        std::int32_t blockZ;
        std::uint32_t blockStateId;
        std::uint32_t triangleCount;
        float destroySpeed; // Minecraft BlockState hardness/progress value; negative means unbreakable.
        std::uint32_t materialFlags; // kBlockFlagSlime etc.
    };

    struct Triangle
    {
        float xyz[9]; // a.xyz, b.xyz, c.xyz, in Rocket League world coordinates; render lift already applied
        std::uint32_t flags; // bit 0: solid contact triangle; bit 1: water/lava volume surface (non-solid).
    };
#pragma pack(pop)

    static_assert((kMagic == (static_cast<std::uint32_t>('R') | (static_cast<std::uint32_t>('L') << 8) | (static_cast<std::uint32_t>('C') << 16) | (static_cast<std::uint32_t>('X') << 24))), "RLCX magic must serialize as ASCII bytes RLCX in little-endian order");
    static_assert(sizeof(Header) == kHeaderBytes, "RLCX v5 header layout mismatch");
    static_assert(sizeof(BlockHeader) == 28, "RLCX v5 block header layout mismatch");
    static_assert(sizeof(Triangle) == 40, "RLCX triangle layout mismatch");
}
