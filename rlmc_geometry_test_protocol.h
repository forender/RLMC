#pragma once

// Mock mesh stream for the RLMC world-geometry prototype, transported over loopback TCP.
// Layout follows the useful subset of SkyCraft RenSection/RenVertex semantics:
// triangle-list vertices, local position, atlas UV, RGBA8 tint/AO, packed block/sky light and flags.
// This is a test-only RL-unit fixture; it is not the final Minecraft->Rocket League protocol.
#include <cstddef>
#include <cstdint>

namespace rlmc::geometry_test
{
    inline constexpr std::uint32_t kMagic = 0x31474D52u; // bytes "RMG1"
    inline constexpr std::uint32_t kVersion = 9u;
    inline constexpr std::uint64_t kMagicVersion = (std::uint64_t(kVersion) << 32) | kMagic;
    inline constexpr char kTcpAddress[] = "127.0.0.1";
    inline constexpr unsigned short kTcpPort = 38761;
    inline constexpr std::uint32_t kVertexCount = 36u; // 12 triangles, non-indexed triangle list
    // The high bit of meshRevision signals independent/unsynchronized camera mode. The low 31 bits remain revision.
    inline constexpr std::uint32_t kCameraUnsyncedFlag = 0x80000000u;
    inline constexpr std::uint32_t kMeshRevisionMask = 0x7FFFFFFFu;

    // The original per-fragment Z-depth parabola remains. The only additional correction is a
    // global camera-height parabola, always evaluated for RLMC fragments, without changing RL's DSV.
    inline constexpr float kGroundPlaneWorldZ = 0.0f; // Rocket League world Z is vertical
    inline constexpr float kDepthCorrectionA = -5.00000007e-11f;
    inline constexpr float kDepthCorrectionScale = 1.0f;
    inline constexpr float kDepthCorrectionShift = 0.0f; // RL-units
    inline constexpr float kDepthCorrectionWidth = 10000.0f; // RL-units
    inline constexpr float kDepthCorrectionGlobalA = -4.5e-10f;
    inline constexpr float kDepthCorrectionGlobalScale = 1.0f;
    inline constexpr float kDepthCorrectionGlobalShift = 175.0f; // RL-units of camera height
    inline constexpr float kDepthCorrectionGlobalWidth = 2500.0f; // RL-units of camera height

    struct MockVertex
    {
        float x, y, z;       // local position in Rocket League world units for this fixture
        float u, v;           // normalized test-atlas UV
        std::uint32_t color;  // RGBA8; R is the low byte, matching SkyCraft RenVertex
        std::uint32_t light;  // low byte: block light 0..15; next byte: sky light 0..15
        std::uint32_t flags;  // reserved for cutout/translucency/normal flags like the target protocol
    };
    static_assert(sizeof(MockVertex) == 32, "Mock vertex must remain 32 bytes, like SkyCraft RenVertex");

    struct Packet
    {
        std::uint64_t sequence;       // monotonically increasing even packet sequence over TCP
        std::uint64_t magicVersion;   // offset 8
        std::uint64_t timestampMs;    // Unix milliseconds; updated with the camera pose
        std::uint32_t enabled;        // 0=inactive; 1=transport-only diagnostic; 2=allow native cube draw
        std::uint32_t vertexCount;    // multiple of 3; max kVertexCount in this fixture
        float cameraPosition[3];     // current Rocket League camera POV, world coordinates
        std::int32_t cameraRotation[3]; // Unreal Rotator units: pitch, yaw, roll (65536 = 360 deg)
        float cameraFov;              // live Rocket League horizontal FOV used by native projection; MC FOV sync uses TCP 31416
        std::uint32_t meshRevision;  // increments when the mock vertex fixture changes
        float meshOrigin[3];          // fixed arena/world-space origin of the mesh in RL units
        // Original Z-distance parabola parameters (kept as before).
        float depthCorrectionA = kDepthCorrectionA;
        float depthCorrectionScale = kDepthCorrectionScale;
        float depthCorrectionShift = kDepthCorrectionShift;
        float depthCorrectionWidth = kDepthCorrectionWidth;
        // Single global camera-height depth parabola, also driven by camera height above ground.
        float depthCorrectionGlobalA = kDepthCorrectionGlobalA;
        float depthCorrectionGlobalScale = kDepthCorrectionGlobalScale;
        float depthCorrectionGlobalShift = kDepthCorrectionGlobalShift;
        float depthCorrectionGlobalWidth = kDepthCorrectionGlobalWidth;
        MockVertex vertices[kVertexCount];
    };
    static_assert(offsetof(Packet, sequence) == 0);
    static_assert(offsetof(Packet, magicVersion) == 8);
    static_assert(offsetof(Packet, cameraPosition) == 32);
    static_assert(offsetof(Packet, cameraRotation) == 44);
    static_assert(offsetof(Packet, meshOrigin) == 64);
    static_assert(offsetof(Packet, depthCorrectionA) == 76);
    static_assert(offsetof(Packet, depthCorrectionScale) == 80);
    static_assert(offsetof(Packet, depthCorrectionShift) == 84);
    static_assert(offsetof(Packet, depthCorrectionWidth) == 88);
    static_assert(offsetof(Packet, depthCorrectionGlobalA) == 92);
    static_assert(offsetof(Packet, depthCorrectionGlobalScale) == 96);
    static_assert(offsetof(Packet, depthCorrectionGlobalShift) == 100);
    static_assert(offsetof(Packet, depthCorrectionGlobalWidth) == 104);
    static_assert(offsetof(Packet, vertices) == 108);
    static_assert(sizeof(Packet) == 1264, "Update both producers/consumers together if the packet changes");
}
