#pragma once

// RLMV v7 mesh stream over named shared memory: section meshes, native particle billboards, shared atlas resources, and per-triangle block ownership metadata.
// Minecraft publishes complete messages through an acknowledged single-slot mailbox; each message retains the original RLMV magic/version.
// ReShade uses the same cached vertices for rendering and forwards eligible cached triangle coordinates over the RLCX shared-memory bridge.
// Camera/pose remains on the independent RMG1 TCP channel. No contact/impulse gameplay events here.
#include <cstddef>
#include <cstdint>

namespace rlmc::visual
{
    inline constexpr std::uint32_t kMagic = 0x564D4C52u; // little-endian ASCII "RLMV"
    inline constexpr std::uint16_t kVersion = 7u;

    inline constexpr std::uint32_t kMaterialOpaque = 0u;
    inline constexpr std::uint32_t kMaterialCutout = 1u;
    inline constexpr std::uint32_t kMaterialTranslucent = 2u;
    inline constexpr std::uint32_t kMaterialStainedGlass = 3u;
    // Liquids use the same alpha-blend shader as translucent terrain but a distinct source mode,
    // allowing the renderer to retain section-level ordering without sorting every liquid triangle.
    inline constexpr std::uint32_t kMaterialFluid = 4u;
    inline constexpr std::uint32_t kMaterialMask = 7u;
    inline constexpr std::uint32_t kMaxMaterialMode = kMaterialFluid;

    // State messages. Atlas resource messages carry shared texture pixels; section messages
    // carry only geometry/UV/tint/light plus the resource ID they reference.
    inline constexpr std::uint16_t kSectionUpsert = 1u;
    inline constexpr std::uint16_t kSectionRemove = 2u;
    inline constexpr std::uint16_t kHeartbeat = 3u;
    inline constexpr std::uint16_t kAtlasRegister = 4u;
    inline constexpr std::uint16_t kAtlasUpdate = 5u;
    inline constexpr std::uint16_t kWorldReset = 6u;
    inline constexpr std::uint16_t kParticleFrame = 7u;

    inline constexpr wchar_t kSharedMemoryName[] = L"Local\\RLMC_PacketMailbox_RLMV_v1";
    inline constexpr std::uint32_t kHeaderBytes = 96u;
    inline constexpr std::uint32_t kMaxSectionVertices = 262144u;
    inline constexpr std::uint32_t kMaxParticleFrameVertices = 16384u;
    inline constexpr std::uint32_t kMaxTextureDimension = 2048u;
    inline constexpr std::uint32_t kMaxAtlasBytes = 16u * 1024u * 1024u;
    inline constexpr std::uint32_t kMaxResourceNameBytes = 256u;
    inline constexpr std::uint32_t kMaxPayloadBytes = 17u * 1024u * 1024u;
    inline constexpr std::uint32_t kCollisionMetadataVersion = 3u;
    inline constexpr std::uint32_t kCollisionTriangleMetadataBytes = 28u;
    inline constexpr std::uint32_t kCollisionBlockFlagSlime = 1u << 0;
    inline constexpr std::uint32_t kCollisionBlockFlagFire = 1u << 1; // fire/soul-fire hazard volume, not a solid collider.

#pragma pack(push, 1)
    struct Header
    {
        std::uint32_t magic;          // 0: RLMV
        std::uint16_t version;        // 4: protocol version
        std::uint16_t messageType;    // 6: section/resource/control message
        std::uint32_t headerBytes;    // 8: always 96
        std::uint32_t payloadBytes;   // 12: exact bytes after header
        std::uint64_t sequence;      // 16: monotonically increasing within sender session
        std::uint64_t worldGeneration;// 24: increments on world/session change
        std::int32_t sectionX;        // 32: chunk X coordinate (section is 16 blocks wide)
        std::int32_t sectionY;        // 36: Minecraft section Y coordinate, not block Y
        std::int32_t sectionZ;        // 40: chunk Z coordinate
        std::int32_t groundY;         // 44: world Y mapped to RL Z=0
        float rlUnitsPerBlock;        // 48
        std::uint32_t vertexCount;    // 52: triangle list for SECTION_UPSERT / PARTICLE_FRAME
        std::uint32_t resourceNameBytes;//56: UTF-8 resource ID after vertices; optional metadata follows
        std::uint32_t textureWidth;   // 60: full resource dimensions for atlas messages
        std::uint32_t textureHeight;  // 64
        std::uint32_t regionX;        // 68: atlas update rectangle
        std::uint32_t regionY;        // 72
        std::uint32_t regionWidth;    // 76
        std::uint32_t regionHeight;   // 80
        std::uint32_t flags;          // 84: material mode for section meshes and particle frames
        std::uint32_t reserved0;      // 88: RLMV v7 section upsert: appended collision metadata byte count; otherwise zero
        std::uint32_t reserved1;      // 92: collision metadata version (3 when reserved0 > 0; otherwise zero)
    };

    struct Vertex
    {
        float x, y, z;                // SECTION_UPSERT: section-local MC coordinates; PARTICLE_FRAME: absolute world coordinates, both axis-mapped and RL-scaled
        float u, v;                   // normalized coordinates into the registered shared atlas
        std::uint32_t color;          // RGBA8; R is low byte
        std::uint32_t light;          // sky light bits 20..23; block light bits 4..7
        std::uint32_t flags;          // face shade/lightmap RGB; bit 0 marks native particle RGB multipliers
    };
#pragma pack(pop)


    // RLMV v7 per-triangle ownership/policy metadata. Records are appended after the
    // section's resource-name bytes, indexed against the packet's triangle list. Geometry is
    // still serialized exactly once in Vertex[] (one baked render-vertex array; No second mesh is
    // serialized). ReShade forwards these same cached render vertices to physics with the shared +10 RL lift.
    struct CollisionTriangleMeta
    {
        std::uint32_t triangleIndex;
        std::int32_t blockX;
        std::int32_t blockY;
        std::int32_t blockZ;
        std::uint32_t blockStateId;
        float destroySpeed;          // BlockState.getDestroySpeed; negative means unbreakable (e.g. bedrock).
        std::uint32_t materialFlags;  // bit 0: slime block, used for the ball restitution override.
    };

    static_assert((kMagic == (static_cast<std::uint32_t>('R') | (static_cast<std::uint32_t>('L') << 8) | (static_cast<std::uint32_t>('M') << 16) | (static_cast<std::uint32_t>('V') << 24))), "RLMV magic must serialize as ASCII bytes RLMV in little-endian order");
    static_assert(sizeof(Header) == kHeaderBytes, "RLMC Visual v7 header layout changed");
    static_assert(offsetof(Header, sequence) == 16);
    static_assert(offsetof(Header, sectionX) == 32);
    static_assert(offsetof(Header, vertexCount) == 52);
    static_assert(offsetof(Header, flags) == 84);
    static_assert(sizeof(Vertex) == 32, "RLMC Visual vertex layout changed");
    static_assert(sizeof(CollisionTriangleMeta) == kCollisionTriangleMetadataBytes, "RLMV collision metadata layout changed");
}

// Independent RLMC entity-geometry protocol transported through its own named shared-memory mailbox.
// Entity meshes remain isolated from RLMV v7 section/particle traffic; each packet keeps its original RLME magic/version.
namespace rlmc::entity_visual
{
    inline constexpr std::uint32_t kMagic = 0x454D4C52u; // value 0x454D4C52; little-endian wire bytes: 52 4C 4D 45 ("RLME")
    static_assert(kMagic == (static_cast<std::uint32_t>('R') |
        (static_cast<std::uint32_t>('L') << 8) |
        (static_cast<std::uint32_t>('M') << 16) |
        (static_cast<std::uint32_t>('E') << 24)),
        "RLME magic must serialize as ASCII bytes RLME in little-endian order");
    inline constexpr std::uint16_t kVersion = 1u;
    inline constexpr std::uint16_t kMeshUpsert = 1u;
    inline constexpr std::uint16_t kMeshRemove = 2u;
    inline constexpr std::uint16_t kWorldReset = 3u;
    inline constexpr std::uint16_t kHeartbeat = 4u;
    inline constexpr wchar_t kSharedMemoryName[] = L"Local\\RLMC_PacketMailbox_RLME_v1";
    inline constexpr std::uint32_t kHeaderBytes = 64u;
    inline constexpr std::uint32_t kMaxMeshVertices = 6144u;
    inline constexpr std::uint32_t kMaxPayloadBytes = kMaxMeshVertices * 32u;
    inline constexpr std::uint32_t kEntityKindEntity = 0u;
    inline constexpr std::uint32_t kEntityKindBlockEntity = 1u;
    // Live LivingEntity AABB proxy: physics diagnostics only, never rendered. Kind 2 is intentionally unused.
    inline constexpr std::uint32_t kEntityKindLivingCollisionProxy = 3u;

#pragma pack(push, 1)
    struct Header
    {
        std::uint32_t magic;          // 0: RLME
        std::uint16_t version;        // 4: entity stream version
        std::uint16_t messageType;    // 6: mesh upsert/remove, world reset, heartbeat
        std::uint32_t headerBytes;    // 8: always 64
        std::uint32_t payloadBytes;   // 12: triangle vertices only
        std::uint64_t sequence;      // 16: monotonically increasing within sender session
        std::uint64_t worldGeneration;// 24: increments when the client world changes
        std::int32_t instanceX;      // 32: entity numeric ID, or block-entity X
        std::int32_t instanceY;      // 36: 0 for entity, or block-entity Y
        std::int32_t instanceZ;      // 40: 0 for entity, or block-entity Z
        std::int32_t layerKey;       // 44: stable per-model/render-layer key
        std::uint32_t vertexCount;   // 48: triangle list, already in absolute RL world units
        std::uint32_t materialMode;  // 52: RLMV material mode (0 opaque, 1 cutout, 2 translucent)
        std::uint32_t entityKind;    // 56: entity or block entity
        std::uint32_t reserved;      // 60: must be zero
    };
#pragma pack(pop)

    static_assert(sizeof(Header) == kHeaderBytes, "RLMC entity shared-memory packet header layout changed");
    static_assert(offsetof(Header, sequence) == 16);
    static_assert(offsetof(Header, instanceX) == 32);
    static_assert(offsetof(Header, vertexCount) == 48);
}

