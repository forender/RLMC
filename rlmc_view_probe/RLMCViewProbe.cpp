#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#pragma comment(lib, "Ws2_32.lib")

#include "RLMCViewProbe.h"
#include "rlmc_block_damage_model.h"
#include "MinecraftExplosionPhysics.h"
#include "../rlmc_shared_memory_mailbox.h"

#include <cmath>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <algorithm>
#include <thread>
#include <utility>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <condition_variable>

BAKKESMOD_PLUGIN(RLMCViewProbe, "RLMC Camera Probe", "0.6.76", PLUGINTYPE_FREEPLAY)

namespace
{
    constexpr float kTickSeconds = 0.016f;
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kFovSyncAspectFallback = 1920.0f / 1080.0f;
    constexpr float kTestXRadius = 100.0f;
    constexpr float kTestYRadius = 0.0f;
    constexpr float kTestZRadius = 0.0f;
    constexpr float kCameraDistance = 300.0f;
    constexpr float kMockCubeExtentRLUnits = 250.0f;
    constexpr float kMockCubeForwardDistanceRLUnits = 2000.0f;
    constexpr float kMinecraftCollisionScale = 120.0f; // Must match RLMV section-mesh render scale.
    constexpr float kMinecraftBallRadiusRLUnits = 91.25f;
    constexpr float kMinecraftBallRestitution = 0.25f; // Standard blocks.
    constexpr float kMinecraftSlimeBallRestitution = 0.95f; // Slime sends most incoming normal speed back to the ball.
    constexpr float kMinecraftCarSoftDamping = 0.97f;
    constexpr float kMinecraftCarImpactRestitution = 0.28f;
    constexpr float kMinecraftCarBreakSpeedDamping = 0.72f; // A destroyed block slows the car but does not bounce it.
    struct RLMCBalanceSettings
    {
        float vehicleDamageScale = 0.65f;
        float vehicleDamageMaxPerHit = 20.0f;
        float waterDamping = 0.975f;
        float lavaDamping = 0.925f;
        float carWaterMinSpeed = 300.0f;
        float carLavaMinSpeed = 200.0f;
        float ballWaterMinSpeed = 450.0f;
        float ballLavaMinSpeed = 300.0f;
        float carWaterMaxSpeed = 1800.0f;
        float carLavaMaxSpeed = 1100.0f;
        float ballWaterMaxSpeed = 1800.0f;
        float ballLavaMaxSpeed = 1100.0f;
        float mobImpactDamagePerSpeed = 0.009f;
        float mobImpactDamageMax = 20.0f;
        float meleeCarKnockbackBase = 450.0f;
        float meleeCarKnockbackPerLevel = 650.0f;
        float meleeCarKnockbackMax = 3500.0f;
        float meleeBallKnockbackBase = 750.0f;
        float meleeBallKnockbackPerDamage = 360.0f;
        float meleeBallKnockbackPerLevel = 1250.0f;
        float meleeBallKnockbackMax = 5000.0f;
        float arrowBallKnockbackBase = 1200.0f;
        float arrowBallKnockbackPerDamage = 350.0f;
        float arrowBallKnockbackMax = 3500.0f;
        float arrowCarKnockbackBase = 350.0f;
        float arrowCarKnockbackPerDamage = 30.0f;
        float arrowCarKnockbackMax = 2000.0f;
        int kickoffLockTicks = 60;
    };

    std::mutex gBalanceMutex;
    RLMCBalanceSettings gBalance;
    std::filesystem::path gBalanceConfigPath;

    RLMCBalanceSettings BalanceSnapshot()
    {
        std::lock_guard<std::mutex> lock(gBalanceMutex);
        return gBalance;
    }

    const char* kDefaultBalanceIni =
        "# RLMC gameplay balancing. Values apply after restarting RL or running rlmc_balance_reload.\n"
        "# Horizontal speed is in Rocket League units per second; damping is applied per physics tick.\n"
        "vehicle_damage_scale=0.65\nvehicle_damage_max_per_hit=20\n"
        "water_damping=0.975\nlava_damping=0.925\n"
        "car_water_min_speed=300\ncar_lava_min_speed=200\nball_water_min_speed=450\nball_lava_min_speed=300\n"
        "car_water_max_speed=1800\ncar_lava_max_speed=1100\nball_water_max_speed=1800\nball_lava_max_speed=1100\n"
        "mob_impact_damage_per_speed=0.009\nmob_impact_damage_max=20\n"
        "melee_car_knockback_base=450\nmelee_car_knockback_per_level=650\nmelee_car_knockback_max=3500\n"
        "melee_ball_knockback_base=750\nmelee_ball_knockback_per_damage=360\nmelee_ball_knockback_per_level=1250\nmelee_ball_knockback_max=5000\n"
        "arrow_ball_knockback_base=1200\narrow_ball_knockback_per_damage=350\narrow_ball_knockback_max=3500\n"
        "arrow_car_knockback_base=350\narrow_car_knockback_per_damage=30\narrow_car_knockback_max=2000\n"
        "kickoff_lock_ticks=60\n";

    float ConfigFloat(const std::unordered_map<std::string, float>& values, const char* key,
                      float fallback, float minimum, float maximum)
    {
        const auto it = values.find(key);
        if (it == values.end() || !std::isfinite(it->second)) return fallback;
        return std::clamp(it->second, minimum, maximum);
    }

    bool LoadBalanceSettings(const std::filesystem::path& path, std::string& error)
    {
        try
        {
            std::filesystem::create_directories(path.parent_path());
            if (!std::filesystem::exists(path))
            {
                std::ofstream defaults(path, std::ios::binary);
                if (!defaults) { error = "cannot create config"; return false; }
                defaults << kDefaultBalanceIni;
            }
            std::ifstream input(path);
            if (!input) { error = "cannot open config"; return false; }
            std::unordered_map<std::string, float> values;
            std::string line;
            while (std::getline(input, line))
            {
                const auto comment = line.find_first_of("#;");
                if (comment != std::string::npos) line.erase(comment);
                const auto eq = line.find('=');
                if (eq == std::string::npos) continue;
                std::string key = line.substr(0, eq);
                std::string value = line.substr(eq + 1);
                auto trim = [](std::string& text) {
                    const auto first = text.find_first_not_of(" \t\r\n");
                    if (first == std::string::npos) { text.clear(); return; }
                    const auto last = text.find_last_not_of(" \t\r\n");
                    text = text.substr(first, last - first + 1);
                };
                trim(key); trim(value);
                if (key.empty() || value.empty()) continue;
                try {
                    std::size_t used = 0;
                    const float number = std::stof(value, &used);
                    if (used == value.size() && std::isfinite(number)) values[key] = number;
                } catch (...) { /* Keep the documented default for malformed values. */ }
            }
            RLMCBalanceSettings loaded;
            loaded.vehicleDamageScale = ConfigFloat(values, "vehicle_damage_scale", 0.65f, 0.05f, 3.0f);
            loaded.vehicleDamageMaxPerHit = ConfigFloat(values, "vehicle_damage_max_per_hit", 20.0f, 1.0f, 20.0f);
            loaded.waterDamping = ConfigFloat(values, "water_damping", 0.975f, 0.80f, 1.0f);
            loaded.lavaDamping = ConfigFloat(values, "lava_damping", 0.925f, 0.70f, 1.0f);
            loaded.carWaterMinSpeed = ConfigFloat(values, "car_water_min_speed", 300.0f, 0.0f, 5000.0f);
            loaded.carLavaMinSpeed = ConfigFloat(values, "car_lava_min_speed", 200.0f, 0.0f, 5000.0f);
            loaded.ballWaterMinSpeed = ConfigFloat(values, "ball_water_min_speed", 450.0f, 0.0f, 5000.0f);
            loaded.ballLavaMinSpeed = ConfigFloat(values, "ball_lava_min_speed", 300.0f, 0.0f, 5000.0f);
            loaded.carWaterMaxSpeed = ConfigFloat(values, "car_water_max_speed", 1800.0f, 100.0f, 6000.0f);
            loaded.carLavaMaxSpeed = ConfigFloat(values, "car_lava_max_speed", 1100.0f, 100.0f, 6000.0f);
            loaded.ballWaterMaxSpeed = ConfigFloat(values, "ball_water_max_speed", 1800.0f, 100.0f, 6000.0f);
            loaded.ballLavaMaxSpeed = ConfigFloat(values, "ball_lava_max_speed", 1100.0f, 100.0f, 6000.0f);
            loaded.mobImpactDamagePerSpeed = ConfigFloat(values, "mob_impact_damage_per_speed", 0.009f, 0.0f, 0.25f);
            loaded.mobImpactDamageMax = ConfigFloat(values, "mob_impact_damage_max", 20.0f, 0.0f, 100.0f);
            loaded.meleeCarKnockbackBase = ConfigFloat(values, "melee_car_knockback_base", 450.0f, 0.0f, 8000.0f);
            loaded.meleeCarKnockbackPerLevel = ConfigFloat(values, "melee_car_knockback_per_level", 650.0f, 0.0f, 8000.0f);
            loaded.meleeCarKnockbackMax = ConfigFloat(values, "melee_car_knockback_max", 3500.0f, 0.0f, 10000.0f);
            loaded.meleeBallKnockbackBase = ConfigFloat(values, "melee_ball_knockback_base", 750.0f, 0.0f, 8000.0f);
            loaded.meleeBallKnockbackPerDamage = ConfigFloat(values, "melee_ball_knockback_per_damage", 360.0f, 0.0f, 8000.0f);
            loaded.meleeBallKnockbackPerLevel = ConfigFloat(values, "melee_ball_knockback_per_level", 1250.0f, 0.0f, 8000.0f);
            loaded.meleeBallKnockbackMax = ConfigFloat(values, "melee_ball_knockback_max", 5000.0f, 0.0f, 10000.0f);
            loaded.arrowBallKnockbackBase = ConfigFloat(values, "arrow_ball_knockback_base", 1200.0f, 0.0f, 8000.0f);
            loaded.arrowBallKnockbackPerDamage = ConfigFloat(values, "arrow_ball_knockback_per_damage", 350.0f, 0.0f, 8000.0f);
            loaded.arrowBallKnockbackMax = ConfigFloat(values, "arrow_ball_knockback_max", 3500.0f, 0.0f, 10000.0f);
            loaded.arrowCarKnockbackBase = ConfigFloat(values, "arrow_car_knockback_base", 350.0f, 0.0f, 8000.0f);
            loaded.arrowCarKnockbackPerDamage = ConfigFloat(values, "arrow_car_knockback_per_damage", 30.0f, 0.0f, 8000.0f);
            loaded.arrowCarKnockbackMax = ConfigFloat(values, "arrow_car_knockback_max", 2000.0f, 0.0f, 10000.0f);
            loaded.kickoffLockTicks = static_cast<int>(std::lround(ConfigFloat(values, "kickoff_lock_ticks", 60.0f, 1.0f, 120.0f)));
            {
                std::lock_guard<std::mutex> lock(gBalanceMutex);
                gBalance = loaded;
                gBalanceConfigPath = path;
            }
            error.clear();
            return true;
        }
        catch (const std::exception& exception)
        {
            error = exception.what();
            return false;
        }
    }

    rlmc::triangle_mesh_collision::Point3 ClampHorizontalSpeed(
        rlmc::triangle_mesh_collision::Point3 velocity, float maximumSpeed)
    {
        if (!std::isfinite(maximumSpeed) || maximumSpeed <= 0.0f) return velocity;
        const float horizontal = std::sqrt(velocity.x * velocity.x + velocity.y * velocity.y);
        if (!std::isfinite(horizontal) || horizontal <= maximumSpeed || horizontal <= 1.0e-5f) return velocity;
        const float scale = maximumSpeed / horizontal;
        velocity.x *= scale;
        velocity.y *= scale;
        return velocity;
    }

    // First-pass Octane-like proxy in RL units; exact native vehicle hitbox is not exposed by current wrapper.
    constexpr rlmc::triangle_mesh_collision::Point3 kMinecraftCarHalfExtents{59.0f, 42.0f, 18.0f};
    constexpr float kMinecraftRenderLiftRLUnits = 10.0f;
    constexpr float kMinecraftCollisionSeparationEpsilon = 0.1f;
    constexpr float kMinimumCollisionApproachSpeed = 20.0f;

    struct MockPoint3 { float x, y, z; };

    std::uint32_t PackMockRgba(std::uint8_t r, std::uint8_t g, std::uint8_t b, std::uint8_t a = 255)
    {
        return std::uint32_t(r) | (std::uint32_t(g) << 8) | (std::uint32_t(b) << 16) | (std::uint32_t(a) << 24);
    }

    void AddMockVertex(rlmc::geometry_test::Packet& packet, std::uint32_t& cursor,
                       MockPoint3 p, float u, float v, std::uint32_t color,
                       std::uint8_t blockLight, std::uint8_t skyLight)
    {
        if (cursor >= rlmc::geometry_test::kVertexCount) return;
        auto& out = packet.vertices[cursor++];
        out.x = p.x; out.y = p.y; out.z = p.z;
        out.u = u; out.v = v;
        out.color = color;
        out.light = std::uint32_t(blockLight) | (std::uint32_t(skyLight) << 8);
        out.flags = 0;
    }

    void AddMockTriangle(rlmc::geometry_test::Packet& packet, std::uint32_t& cursor,
                         MockPoint3 a, float au, float av, MockPoint3 b, float bu, float bv,
                         MockPoint3 c, float cu, float cv, std::uint32_t color,
                         std::uint8_t blockLight, std::uint8_t skyLight)
    {
        AddMockVertex(packet, cursor, a, au, av, color, blockLight, skyLight);
        AddMockVertex(packet, cursor, b, bu, bv, color, blockLight, skyLight);
        AddMockVertex(packet, cursor, c, cu, cv, color, blockLight, skyLight);
    }

    void AddMockQuad(rlmc::geometry_test::Packet& packet, std::uint32_t& cursor,
                    MockPoint3 p00, MockPoint3 p10, MockPoint3 p11, MockPoint3 p01,
                    std::uint32_t color, std::uint8_t blockLight, std::uint8_t skyLight)
    {
        AddMockTriangle(packet, cursor, p00, 0.0f, 0.0f, p10, 1.0f, 0.0f,
                        p11, 1.0f, 1.0f, color, blockLight, skyLight);
        AddMockTriangle(packet, cursor, p00, 0.0f, 0.0f, p11, 1.0f, 1.0f,
                        p01, 0.0f, 1.0f, color, blockLight, skyLight);
    }

    void BuildMockCubeMesh(rlmc::geometry_test::Packet& packet, const POV& startPov)
    {
        using namespace rlmc::geometry_test;
        // Place the diagnostic cube on the field 2000 RL units horizontally ahead of the
        // camera at test start. Its world position then stays fixed while the published POV moves.
        constexpr float e = kMockCubeExtentRLUnits;
        constexpr float half = e * 0.5f;
        constexpr float kPlacementRotatorUnitsToRadians = 6.2831853071795864769f / 65536.0f;
        const float yaw = static_cast<float>(startPov.rotation.Yaw) * kPlacementRotatorUnitsToRadians;
        const float centerX = startPov.location.X + std::cos(yaw) * kMockCubeForwardDistanceRLUnits;
        const float centerY = startPov.location.Y + std::sin(yaw) * kMockCubeForwardDistanceRLUnits;
        packet.meshOrigin[0] = centerX - half;
        packet.meshOrigin[1] = centerY - half;
        packet.meshOrigin[2] = 0.0f;
        packet.vertexCount = kVertexCount;
        std::uint32_t n = 0;
        const MockPoint3 p000{0,0,0}, p100{e,0,0}, p110{e,e,0}, p010{0,e,0};
        const MockPoint3 p001{0,0,e}, p101{e,0,e}, p111{e,e,e}, p011{0,e,e};

        // RGBA8 tint represents the vertex color/AO path; packed light values vary per face.
        AddMockQuad(packet, n, p001, p101, p111, p011, PackMockRgba(255,64,64), 0, 15); // +Z — RED
        AddMockQuad(packet, n, p000, p010, p110, p100, PackMockRgba(255,210,32), 0, 6);  // -Z — YELLOW
        AddMockQuad(packet, n, p100, p110, p111, p101, PackMockRgba(48,255,72), 0, 13); // +X — GREEN
        AddMockQuad(packet, n, p000, p001, p011, p010, PackMockRgba(255,48,220), 0, 9);  // -X — MAGENTA
        AddMockQuad(packet, n, p010, p011, p111, p110, PackMockRgba(32,230,255), 0, 12); // +Y — CYAN
        AddMockQuad(packet, n, p000, p100, p101, p001, PackMockRgba(64,96,255), 0, 7);   // -Y — BLUE
        packet.vertexCount = n;
        packet.meshRevision = ((packet.meshRevision & rlmc::geometry_test::kMeshRevisionMask) + 1u) &
            rlmc::geometry_test::kMeshRevisionMask;
    }

    void BuildMockArenaPlaneMesh(rlmc::geometry_test::Packet& packet)
    {
        using namespace rlmc::geometry_test;
        // Rocket League's standard arena floor is centered at world (0,0). Cover the
        // field bounds with a single two-triangle surface, raised 8 RL units (~8 cm)
        // above Z=0 so it replaces the floor visually without z-fighting against it.
        constexpr float kArenaMinX = -5120.0f;
        constexpr float kArenaMinY = -4096.0f;
        constexpr float kArenaWidthX = 10240.0f;
        constexpr float kArenaWidthY = 8192.0f;
        constexpr float kArenaPlaneHeight = 16.0f;
        packet.meshOrigin[0] = kArenaMinX;
        packet.meshOrigin[1] = kArenaMinY;
        packet.meshOrigin[2] = kArenaPlaneHeight;
        const MockPoint3 p00{ 0.0f, 0.0f, 0.0f };
        const MockPoint3 p10{ kArenaWidthX, 0.0f, 0.0f };
        const MockPoint3 p11{ kArenaWidthX, kArenaWidthY, 0.0f };
        const MockPoint3 p01{ 0.0f, kArenaWidthY, 0.0f };
        std::uint32_t n = 0;
        // Neutral gray makes this a clear floor replacement while the cube keeps its six face colors.
        AddMockQuad(packet, n, p00, p10, p11, p01, PackMockRgba(128, 128, 128), 0, 15);
        packet.vertexCount = n; // 6 vertices / 2 triangles
        packet.meshRevision = ((packet.meshRevision & rlmc::geometry_test::kMeshRevisionMask) + 1u) &
            rlmc::geometry_test::kMeshRevisionMask;
    }

    std::uint64_t UnixTimeMillisNow()
    {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
    }

    // Separate on-disk diagnostic file: BakkesMod's cvarManager->log only appears in its own log.
    // Flush each line so the last successful stage survives an access violation or GPU/driver crash.
    void WriteRLMCViewProbeDiagnostic(const std::string& message)
    {
        char tempPath[MAX_PATH]{};
        const DWORD length = GetTempPathA(MAX_PATH, tempPath);
        if (length == 0 || length >= MAX_PATH) return;
        std::string path(tempPath);
        path += "RLMCViewProbe.log";
        static std::mutex fileMutex;
        std::lock_guard<std::mutex> lock(fileMutex);
        std::ofstream out(path, std::ios::app);
        if (out) out << message << std::endl;
    }

    // A block is only broken by Minecraft after the RL-side HP model reaches zero. The request
    // is sent on a detached worker so a loopback connection cannot stall Rocket League's physics tick.
    void RequestMinecraftBlockBreakAsync(std::int32_t x, std::int32_t y, std::int32_t z, std::uint32_t stateId)
    {
        std::thread([x, y, z, stateId]() {
            WSADATA startup{};
            if (WSAStartup(MAKEWORD(2, 2), &startup) != 0) {
                WriteRLMCViewProbeDiagnostic("[RLCX-block-break] request failed: WSAStartup failed.");
                return;
            }
            SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (sock == INVALID_SOCKET) {
                const int error = WSAGetLastError(); WSACleanup();
                WriteRLMCViewProbeDiagnostic("[RLCX-block-break] request failed: socket error=" + std::to_string(error) + ".");
                return;
            }
            DWORD timeoutMs = 300;
            setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
            setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_port = htons(38765);
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (connect(sock, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR) {
                const int error = WSAGetLastError(); closesocket(sock); WSACleanup();
                WriteRLMCViewProbeDiagnostic("[RLCX-block-break] request failed: Minecraft listener 127.0.0.1:38765 unavailable, error=" + std::to_string(error) + ".");
                return;
            }
            const std::string line = "BREAK " + std::to_string(x) + " " + std::to_string(y) + " " + std::to_string(z) + " " + std::to_string(stateId) + "\n";
            int sentTotal = 0;
            while (sentTotal < static_cast<int>(line.size())) {
                const int sent = send(sock, line.data() + sentTotal, static_cast<int>(line.size()) - sentTotal, 0);
                if (sent <= 0) break;
                sentTotal += sent;
            }
            shutdown(sock, SD_SEND);
            closesocket(sock);
            WSACleanup();
            if (sentTotal == static_cast<int>(line.size()))
                WriteRLMCViewProbeDiagnostic("[RLCX-block-break] request sent for block=(" + std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(z) + "), stateId=" + std::to_string(stateId) + ".");
            else
                WriteRLMCViewProbeDiagnostic("[RLCX-block-break] request failed: short TCP send on the legacy event-command bridge.");
        }).detach();
    }
    // A mob contact is reported only on contact-start. The Minecraft mod forwards this bounded
    // speed sample to the authoritative server, which derives damage instead of trusting a client damage value.
    void RequestMinecraftMobImpactDamageAsync(std::int32_t entityId, float impactSpeedRLUnitsPerSecond)
    {
        if (entityId < 0 || entityId > 10000000 || !std::isfinite(impactSpeedRLUnitsPerSecond) ||
            impactSpeedRLUnitsPerSecond <= 0.0f || impactSpeedRLUnitsPerSecond > 5000.0f) return;
        std::thread([entityId, impactSpeedRLUnitsPerSecond]() {
            WSADATA startup{};
            if (WSAStartup(MAKEWORD(2, 2), &startup) != 0) {
                WriteRLMCViewProbeDiagnostic("[RLCX-mob-impact] request failed: WSAStartup failed.");
                return;
            }
            SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (sock == INVALID_SOCKET) {
                const int error = WSAGetLastError(); WSACleanup();
                WriteRLMCViewProbeDiagnostic("[RLCX-mob-impact] request failed: socket error=" + std::to_string(error) + ".");
                return;
            }
            DWORD timeoutMs = 300;
            setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
            setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
            sockaddr_in address{};
            address.sin_family = AF_INET;
            address.sin_port = htons(38765);
            address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            if (connect(sock, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR) {
                const int error = WSAGetLastError(); closesocket(sock); WSACleanup();
                WriteRLMCViewProbeDiagnostic("[RLCX-mob-impact] request failed: Minecraft listener 127.0.0.1:38765 unavailable, error=" + std::to_string(error) + ".");
                return;
            }
            const std::string line = "MOB_HIT " + std::to_string(entityId) + " " + std::to_string(impactSpeedRLUnitsPerSecond) + "\n";
            int sentTotal = 0;
            while (sentTotal < static_cast<int>(line.size())) {
                const int sent = send(sock, line.data() + sentTotal, static_cast<int>(line.size()) - sentTotal, 0);
                if (sent <= 0) break;
                sentTotal += sent;
            }
            shutdown(sock, SD_SEND);
            closesocket(sock);
            WSACleanup();
            if (sentTotal == static_cast<int>(line.size()))
                WriteRLMCViewProbeDiagnostic("[RLCX-mob-impact] request sent entityId=" + std::to_string(entityId) +
                    ", speed=" + std::to_string(impactSpeedRLUnitsPerSecond) + " RL units/s.");
            else
                WriteRLMCViewProbeDiagnostic("[RLCX-mob-impact] request failed: short TCP send on the legacy event-command bridge.");
        }).detach();
    }

    constexpr float kRotatorUnitsToRadians = 6.2831853071795864769f / 65536.0f;
    constexpr float kRotatorUnitsPerDegree = 65536.0f / 360.0f;
    constexpr double kDefaultMinecraftBlockToRLUnits = 120.0;
    constexpr double kMinecraftEyeHeightBlocks = 1.62;
    constexpr double kSteveHeightBlocks = 1.8;
    constexpr double kBallDiameterRLUnits = 182.5;
    constexpr unsigned short kBridgePort = 31416;

    std::string VecString(const Vector& v)
    {
        return std::to_string(v.X) + "," + std::to_string(v.Y) + "," + std::to_string(v.Z);
    }

    std::string RotString(const Rotator& r)
    {
        return std::to_string(r.Pitch) + "," + std::to_string(r.Yaw) + "," + std::to_string(r.Roll);
    }

    int DegreesToRotatorUnits(float degrees)
    {
        return static_cast<int>(std::lround(degrees * kRotatorUnitsPerDegree));
    }

    int RocketLeagueHorizontalFovToMinecraftVerticalFov(float horizontalFovDegrees)
    {
        if (!std::isfinite(horizontalFovDegrees) || horizontalFovDegrees < 30.0f || horizontalFovDegrees > 150.0f)
            return -1;
        const float halfHorizontalRadians = horizontalFovDegrees * (kPi / 360.0f);
        const float halfVerticalRadians = std::atan(std::tan(halfHorizontalRadians) / kFovSyncAspectFallback);
        if (!std::isfinite(halfVerticalRadians)) return -1;
        const int verticalDegrees = static_cast<int>(std::lround(2.0f * halfVerticalRadians * (180.0f / kPi)));
        return (std::max)(30, (std::min)(110, verticalDegrees));
    }

    Vector CameraForwardFromRotation(const Rotator& rotation)
    {
        const float pitch = static_cast<float>(rotation.Pitch) * kRotatorUnitsToRadians;
        const float yaw = static_cast<float>(rotation.Yaw) * kRotatorUnitsToRadians;

        Vector forward{};
        forward.X = std::cos(pitch) * std::cos(yaw);
        forward.Y = std::cos(pitch) * std::sin(yaw);
        forward.Z = std::sin(pitch);
        return forward;
    }

    // IsInGame()/IsInFreeplay() can be false while BakkesMod is attached to a valid LAN field.
    // A real local car plus a camera is a better gameplay-world signal. In the main menu there
    // is no local CarWrapper, so render packets are disabled there even if start/render were run.
    bool HasPlayableWorld(GameWrapper* gw)
    {
        if (!gw) return false;
        try
        {
            CarWrapper localCar = gw->GetLocalCar();
            if (localCar.IsNull()) return false;
            CameraWrapper camera = gw->GetCamera();
            return !camera.IsNull();
        }
        catch (...)
        {
            return false;
        }
    }

}

void RLMCViewProbe::onLoad()
{
    alive_ = std::make_shared<std::atomic_bool>(true);
    ReloadBalanceConfig();
    WriteRLMCViewProbeDiagnostic("[onLoad] RLMCViewProbe 0.6.76 loaded; C0.8.1.21 real Minecraft effective-FOV feedback + live-frame GUI mouse cursor routing; includes C0.8.1.14 live RMG1 camera stream and C0.8.1.13 gameplay balancing. Block-entity collision transport remains disabled.");
    gameWrapper->RegisterDrawable([this](CanvasWrapper canvas) { RenderCarHealth(canvas); });
    minecraftBlockToRLUnits_ = kDefaultMinecraftBlockToRLUnits;

    cvarManager->registerNotifier(
        "rlmc_camtest_start",
        [this](std::vector<std::string>) { StartCameraTest(); },
        "Drive the camera through a small scripted X-axis trajectory.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_camtest_stop",
        [this](std::vector<std::string>) { StopCameraTest(); },
        "Stop the scripted camera test and restore CameraControl settings.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_cam_on",
        [this](std::vector<std::string>) { EnableIndependentCamera(); },
        "Enable independent camera and hide the local car.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_cam_off",
        [this](std::vector<std::string>) { DisableIndependentCamera(); },
        "Disable independent camera and restore camera/car visibility.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_cam_set",
        [this](std::vector<std::string> args) { SetIndependentCamera(args); },
        "Set camera pose: x y z pitch_degrees yaw_degrees roll_degrees.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_car_hide",
        [this](std::vector<std::string>) { HideLocalCar(); },
        "Hide the local car actor; this alone does not disable collision/physics.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_car_show",
        [this](std::vector<std::string>) { ShowLocalCar(); },
        "Restore the local car visibility saved by the plugin.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_car_physics_off",
        [this](std::vector<std::string>) { DisableLocalCarPhysics(); },
        "Experimental: disable local car collision flags and freeze its rigid body.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_car_physics_on",
        [this](std::vector<std::string>) { RestoreLocalCarPhysics(); },
        "Restore local car collision/physics flags saved by the plugin.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_camtest_status",
        [this](std::vector<std::string>) { LogStatus(); },
        "Print camera, hook, car visibility, and physics override status.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_sync_center",
        [this](std::vector<std::string>) { SyncCenter(); },
        "Teleport the Minecraft player to world origin and apply its latest raw camera pose.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_sync_start",
        [this](std::vector<std::string>) { SyncStart(); },
        "Apply raw Minecraft camera position/rotation from the single pose TCP stream, without prediction or smoothing.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_sync_stop",
        [this](std::vector<std::string>) { SyncStop(); },
        "Stop live sync and restore car, physics and camera settings.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_sync_status",
        [this](std::vector<std::string>) { LogSyncStatus(); },
        "Print local Minecraft bridge and live sync status.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_sync_scale",
        [this](std::vector<std::string> args) { SetSyncScale(args); },
        "Set runtime Minecraft-to-Rocket-League scale: rlmc_sync_scale <RL-units-per-block>.", PERMISSION_ALL);

    // The mock-mesh packet is sent over a dedicated loopback TCP stream. The ReShade draw hook
    // never opens shared memory or performs socket I/O; it consumes a background-received copy.
    cvarManager->registerNotifier(
        "rlmc_mesh_test_start",
        [this](std::vector<std::string>)
        {
            WriteRLMCViewProbeDiagnostic("[command] rlmc_mesh_test_start received; preparing TCP world-geometry publisher.");
            if (geometryTestPublisherActive_ && geometryTcpServerRunning_.load(std::memory_order_acquire))
            {
                cvarManager->log("[RLMC] TCP world-geometry publisher is already running.");
                return;
            }

            InitializeGeometryTestPublisher();
            if (!StartGeometryTestTcpServer())
            {
                WriteRLMCViewProbeDiagnostic("[command] TCP world-cube server failed to start; camera telemetry/timer not started.");
                cvarManager->log("[RLMC] Could not start world-geometry TCP server on 127.0.0.1:38761. Check RLMCViewProbe.log.");
                return;
            }

            geometryTestTickCount_ = 0;
            geometryTestOneShotDiagnostic_ = false;
            geometryTestDrawEnabled_ = false;
            geometryTestForce_.store(false, std::memory_order_release);
            geometryTestPublisherActive_ = true;
            EnsureTickLoop();
            WriteRLMCViewProbeDiagnostic("[command] TCP world-cube server started; initial packet committed; camera telemetry tick loop scheduled.");
            cvarManager->log("[RLMC] TCP packet-only test active on 127.0.0.1:38761. Native geometry is disabled; drawing stays suppressed in menus and resumes automatically when the field car/camera appears. Use rlmc_mesh_test_render to enable the selected shape.");
        },
        "Start the TCP world-cube test publisher; does not control the camera.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_mesh_test_render",
        [this](std::vector<std::string>)
        {
            if (!geometryTestPublisherActive_ || !geometryTcpServerRunning_.load(std::memory_order_acquire))
            {
                cvarManager->log("[RLMC] Start the packet stream first with rlmc_mesh_test_start.");
                return;
            }
            geometryTestDrawEnabled_ = true;
            WriteRLMCViewProbeDiagnostic("[command] native world-geometry draw enabled; TCP packet stream was already running.");
            cvarManager->log("[RLMC] Native world-geometry drawing enabled. Use rlmc_mesh_test_packets_only to return to the stable triangle while keeping TCP connected.");
        },
        "Enable native world-cube rendering after the TCP packet-only test passes.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_mesh_test_packets_only",
        [this](std::vector<std::string>)
        {
            geometryTestDrawEnabled_ = false;
            geometryTestForce_.store(false, std::memory_order_release);
            WriteRLMCViewProbeDiagnostic("[command] returned to TCP packet-only mode; native cube draw disabled.");
            cvarManager->log("[RLMC] TCP packet-only mode active; diagnostic fallback triangle is visible only in an active field; menu rendering remains suppressed.");
        },
        "Keep the TCP stream running but disable native cube drawing.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_mesh_test_stop",
        [this](std::vector<std::string>)
        {
            WriteRLMCViewProbeDiagnostic("[command] rlmc_mesh_test_stop received.");
            geometryTestPublisherActive_ = false;
            geometryTestDrawEnabled_ = false;
            geometryTestForce_.store(false, std::memory_order_release);
            geometryTestOneShotDiagnostic_ = false;
            CloseGeometryTestPublisher();
            WriteRLMCViewProbeDiagnostic("[command] TCP world-cube publisher stopped and client disconnected.");
            cvarManager->log("[RLMC] TCP world-cube publisher stopped.");
        },
        "Stop the optional TCP world-cube publisher.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_mesh_test_shape",
        [this](std::vector<std::string> args) { SetGeometryTestShape(args); },
        "Switch native test geometry in-game: rlmc_mesh_test_shape cube|plane. Run without an argument to show the current mode.", PERMISSION_ALL);


    cvarManager->registerNotifier(
        "rlmc_collision_minecraft_on",
        [this](std::vector<std::string>) { EnableMinecraftCollision(); },
        "Enable mesh collision; the host resolves all cars, client checks are prediction-only, and ball response requires RL server authority.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_collision_minecraft_off",
        [this](std::vector<std::string>) { DisableMinecraftCollision("manual command"); },
        "Disable Minecraft mesh collision for the ball and all cars, including client prediction.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_collision_minecraft_status",
        [this](std::vector<std::string>) { LogMinecraftCollisionStatus(); },
        "Show the Minecraft baked-mesh collision state, stream health and contact counters.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_balance_reload",
        [this](std::vector<std::string>) { ReloadBalanceConfig(); },
        "Reload gameplay tuning from bakkesmod/data/rlmc-balance.ini.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_balance_status",
        [this](std::vector<std::string>) { LogBalanceConfigStatus(); },
        "Print the active RLMC gameplay balance settings.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_mesh_depth_global_a",
        [this](std::vector<std::string> args) { SetDepthCorrectionGlobalParameter(args, "a"); },
        "Set/query the global camera-height depth parabola coefficient a.", PERMISSION_ALL);
    cvarManager->registerNotifier(
        "rlmc_mesh_depth_global_scale",
        [this](std::vector<std::string> args) { SetDepthCorrectionGlobalParameter(args, "scale"); },
        "Set/query the global camera-height depth parabola scale.", PERMISSION_ALL);
    cvarManager->registerNotifier(
        "rlmc_mesh_depth_global_shift",
        [this](std::vector<std::string> args) { SetDepthCorrectionGlobalParameter(args, "shift"); },
        "Set/query the global camera-height depth parabola shift in RL units.", PERMISSION_ALL);
    cvarManager->registerNotifier(
        "rlmc_mesh_depth_global_width",
        [this](std::vector<std::string> args) { SetDepthCorrectionGlobalParameter(args, "width"); },
        "Set/query the global camera-height depth parabola width in RL units.", PERMISSION_ALL);
    cvarManager->registerNotifier(
        "rlmc_mesh_depth_global_params",
        [this](std::vector<std::string> args) { SetDepthCorrectionGlobalParameters(args); },
        "Set/query all global depth parabola parameters: a scale shift width.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_mesh_test_force",
        [this](std::vector<std::string>)
        {
            geometryTestForce_.store(true, std::memory_order_release);
            geometryTestDrawEnabled_.store(true, std::memory_order_release);
            if (!geometryTestPublisherActive_.load(std::memory_order_acquire) ||
                !geometryTcpServerRunning_.load(std::memory_order_acquire))
            {
                InitializeGeometryTestPublisher();
                if (!StartGeometryTestTcpServer())
                {
                    geometryTestForce_.store(false, std::memory_order_release);
                    cvarManager->log("[RLMC] Could not start the test-mesh stream. Check RLMCViewProbe.log.");
                    return;
                }
                geometryTestTickCount_ = 0;
                geometryTestOneShotDiagnostic_ = false;
                geometryTestPublisherActive_.store(true, std::memory_order_release);
            }
            EnsureTickLoop();
            WriteRLMCViewProbeDiagnostic("[command] rlmc_mesh_test_force: native diagnostic shape enabled with priority over live Minecraft section meshes.");
            cvarManager->log("[RLMC] Forced test geometry ON. It overrides live Minecraft meshes until rlmc_mesh_test_force_off.");
        },
        "Force the selected test cube/plane to render even while the Minecraft visual stream is active.", PERMISSION_ALL);

    cvarManager->registerNotifier(
        "rlmc_mesh_test_force_off",
        [this](std::vector<std::string>)
        {
            geometryTestForce_.store(false, std::memory_order_release);
            WriteRLMCViewProbeDiagnostic("[command] rlmc_mesh_test_force_off: returned renderer priority to live Minecraft section meshes.");
            cvarManager->log("[RLMC] Test-mesh force override OFF; the live Minecraft renderer has priority again.");
        },
        "Stop overriding the live Minecraft renderer with the diagnostic test geometry.", PERMISSION_ALL);

    // Crucial: do not load CameraControl or hook ClampPOV on plugin startup.
    // Loading it while Rocket League initializes a match can overwrite the stock camera
    // before the user runs any RLMC command. It is loaded lazily by explicit camera commands.

    // One opt-in command enables mesh collision for both ball and car. The hook only observes
    // the local car's physics-synchronized post-input callback; Minecraft geometry arrives on RLCX.
    gameWrapper->HookEventWithCallerPost<CarWrapper>(
        "Function TAGame.Car_TA.SetVehicleInput",
        [this](CarWrapper caller, void*, std::string)
        {
            if (!minecraftCollisionEnabled_.load(std::memory_order_acquire) || caller.IsNull() || !gameWrapper)
                return;
            // On the LAN host this callback fires for every car, including remotely controlled
            // clients. The server must resolve all car/block contacts; clients may only predict.
            TickMinecraftCollision(gameWrapper.get(), caller);
        });

    gameWrapper->HookEventWithCaller<CarWrapper>(
        "Function TAGame.Car_TA.SetVehicleInput",
        [this](CarWrapper caller, void* params, std::string)
        {
            if (!independentCameraActive_ && !liveSyncActive_ && !carPhysicsDisabled_)
                return;
            if (params == nullptr || caller.IsNull() || !gameWrapper)
                return;
            CarWrapper localCar = gameWrapper->GetLocalCar();
            if (localCar.IsNull() || caller.memory_address != localCar.memory_address)
                return;
            auto* input = static_cast<ControllerInput*>(params);
            input->ActivateBoost = 0UL;
            input->HoldingBoost = 0UL;
        });

    // Keep the RMG1 geometry publisher opt-in. FOV synchronization is independent of POV/camera control and runs over the existing bidirectional 31416 bridge.
    StartBridgeServer();
    StartLauncherControlPipe();
    StartMinecraftCollisionSharedMemoryReader();
    fovSyncEnabled_ = true;
    EnsureTickLoop();

    cvarManager->log(
        "[RLMC] RLMCViewProbe 0.6.76 C0.8.1.21 uses Minecraft vanilla effective render FOV (including real sprint/FOV effects) to drive Rocket League camera projection; Rocket League sends only the base FOV to Minecraft and no longer adds a synthetic +7 degree sprint offset. Live RMG1 camera/projection feed remains active for RLMV sections. Includes C0.8.1.14 camera stream and C0.8.1.13 gameplay configuration, reduced damage, liquid speed caps, kickoff lock and host-authoritative network HP and Steve-role synchronization; C0.8.1.10 RLCX keepalive; validated RLMV/RLME/RLCX shared-memory mailboxes; block/entity collision, combat and balance features unchanged. Commands: rlmc_collision_minecraft_on/off/status; render diagnostics: rlmc_mesh_test_start/render/packets_only/shape/force/force_off/stop; depth_global_a/depth_global_scale/depth_global_shift/depth_global_width/depth_global_params, "
        "rlmc_cam_on/off, rlmc_cam_set, rlmc_camtest_start/stop/status, "
        "rlmc_car_hide/show, rlmc_car_physics_off/on, "
        "rlmc_sync_center/start/stop/status/scale. Base: RLMCViewProbe arena/barrier source. Scale starts at 120 RL units per MC block. "
        "Minecraft position/yaw/pitch are sampled raw from the 31416 TCP stream; Rocket League FOV is independently synchronized to Minecraft over that same socket. "
        "No Rocket League middle-mouse interception is installed; the input router forwards the button to Minecraft while Steve input is active. "
        "Minecraft pose TCP port: 31416 (loopback), background input uses port 31417 via RLMCInputRouter; launcher control uses the private \\\\.\\pipe\\RLMCViewProbeControl named pipe.");
}

void RLMCViewProbe::onUnload()
{
    ++cameraControlRequestGeneration_;
    cameraControlLoadPending_ = false;
    // Stop scheduled callbacks before releasing any shared-memory views they may touch.
    if (alive_)
        alive_->store(false);
    geometryTestForce_.store(false, std::memory_order_release);
    DisableMinecraftCollision("plugin unload", false);
    StopMinecraftCollisionSharedMemoryReader();
    CloseGeometryTestPublisher();

    StopLauncherControlPipe();
    StopBridgeServer();

    if (gameWrapper)
    {
        if (cameraClampHookInstalled_)
        {
            gameWrapper->UnhookEvent("Function ProjectX.Camera_X.ClampPOV");
            cameraClampHookInstalled_ = false;
        }
        gameWrapper->UnhookEvent("Function TAGame.Car_TA.SetVehicleInput");
        gameWrapper->UnhookEventPost("Function TAGame.Car_TA.SetVehicleInput");
    }

    // Restore camera settings first, then any car overrides, while wrappers are still available.
    if (independentCameraActive_)
        DisableIndependentCamera();

    if (cameraTestActive_)
        StopCameraTest();

    if (haveSavedCameraControlCvars_)
        RestoreCameraControlCvars();

    if (haveSavedCarPhysics_)
        RestoreLocalCarPhysics();

    if (carHideActive_)
        ShowLocalCar();

    if (haveOriginalPov_)
        RestoreOriginalCameraPov();
}

void RLMCViewProbe::StartLauncherControlPipe()
{
    if (launcherPipeThread_.joinable()) return;
    launcherPipeStop_.store(false, std::memory_order_release);
    launcherPipeThread_ = std::thread([this]() { LauncherControlPipeLoop(); });
    WriteRLMCViewProbeDiagnostic("[launcher-control] named-pipe control server starting: \\\\.\\pipe\\RLMCViewProbeControl");
}

void RLMCViewProbe::StopLauncherControlPipe()
{
    launcherPipeStop_.store(true, std::memory_order_release);
    // Wake a blocking ConnectNamedPipe so the worker can observe the stop flag.
    for (int attempt = 0; attempt < 50 && launcherPipeThread_.joinable(); ++attempt)
    {
        HANDLE wake = CreateFileW(L"\\\\.\\pipe\\RLMCViewProbeControl", GENERIC_READ | GENERIC_WRITE,
            0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (wake != INVALID_HANDLE_VALUE) { CloseHandle(wake); break; }
        Sleep(10);
    }
    if (launcherPipeThread_.joinable()) launcherPipeThread_.join();
}

void RLMCViewProbe::LauncherControlPipeLoop()
{
    constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\RLMCViewProbeControl";
    while (!launcherPipeStop_.load(std::memory_order_acquire))
    {
        HANDLE pipe = CreateNamedPipeW(kPipeName, PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 250, nullptr);
        if (pipe == INVALID_HANDLE_VALUE)
        {
            WriteRLMCViewProbeDiagnostic("[launcher-control] CreateNamedPipe failed: " + std::to_string(GetLastError()));
            Sleep(500);
            continue;
        }
        const BOOL connected = ConnectNamedPipe(pipe, nullptr) ? TRUE : (GetLastError() == ERROR_PIPE_CONNECTED);
        if (connected && !launcherPipeStop_.load(std::memory_order_acquire))
        {
            char buffer[256]{};
            DWORD bytesRead = 0;
            if (ReadFile(pipe, buffer, sizeof(buffer) - 1, &bytesRead, nullptr) && bytesRead > 0)
            {
                std::string request(buffer, buffer + bytesRead);
                while (!request.empty() && (request.back() == '\r' || request.back() == '\n' || request.back() == '\0')) request.pop_back();
                const std::string response = ExecuteLauncherControlRequest(request) + "\n";
                DWORD bytesWritten = 0;
                WriteFile(pipe, response.data(), static_cast<DWORD>(response.size()), &bytesWritten, nullptr);
                FlushFileBuffers(pipe);
            }
        }
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
    WriteRLMCViewProbeDiagnostic("[launcher-control] named-pipe control server stopped.");
}

std::string RLMCViewProbe::ExecuteLauncherControlRequest(const std::string& request)
{
    if (request != "START_SETUP" && request != "SYNC_CENTER" && request != "GET_STATUS" && request != "BALANCE_RELOAD" && request != "CAMERA_HIDE_SYNC" && request != "CAMERA_RESTORE")
        return "ERR|UNKNOWN_COMMAND";

    struct Completion
    {
        std::mutex mutex;
        std::condition_variable cv;
        bool done = false;
        std::string response;
    };
    auto completion = std::make_shared<Completion>();
    auto lifetime = alive_;
    GameWrapper* wrapper = gameWrapper.get();
    if (!wrapper || !lifetime || !lifetime->load(std::memory_order_acquire)) return "ERR|PLUGIN_NOT_READY";

    wrapper->Execute([this, completion, lifetime, request](GameWrapper* gw)
    {
        std::string result = "ERR|EXECUTION_FAILED";
        if (lifetime && lifetime->load(std::memory_order_acquire) && gw)
        {
            try
            {
                if (request == "GET_STATUS")
                {
                    result = std::string("OK|version=0.6.76|publisher=") +
                        (geometryTestPublisherActive_.load(std::memory_order_acquire) ? "on" : "off") +
                        "|render=" + (geometryTestDrawEnabled_.load(std::memory_order_acquire) ? "on" : "off") +
                        "|collision=" + (minecraftCollisionEnabled_.load(std::memory_order_acquire) ? "on" : "off") +
                        "|collision_requested=" + (minecraftCollisionRequested_.load(std::memory_order_acquire) ? "yes" : "no") +
                        "|camera_sync=" + (liveSyncActive_ ? "on" : "off") +
                        "|car_hidden=" + (independentCameraActive_ ? "yes" : "no");
                }
                else if (request == "START_SETUP")
                {
                    if (!geometryTestPublisherActive_.load(std::memory_order_acquire) || !geometryTcpServerRunning_.load(std::memory_order_acquire))
                    {
                        InitializeGeometryTestPublisher();
                        if (!StartGeometryTestTcpServer()) throw std::runtime_error("GEOMETRY_PUBLISHER_START_FAILED");
                        geometryTestTickCount_ = 0;
                        geometryTestOneShotDiagnostic_ = false;
                        geometryTestDrawEnabled_.store(false, std::memory_order_release);
                        geometryTestForce_.store(false, std::memory_order_release);
                        geometryTestPublisherActive_.store(true, std::memory_order_release);
                    }
                    if (!geometryTestDrawEnabled_.load(std::memory_order_acquire))
                        geometryTestDrawEnabled_.store(true, std::memory_order_release);
                    EnableMinecraftCollision();
                    EnsureTickLoop();
                    result = "OK|setup=accepted|publisher=on|render=on|collision=" +
                        std::string(minecraftCollisionEnabled_.load(std::memory_order_acquire) ? "on" : "requested");
                    WriteRLMCViewProbeDiagnostic("[launcher-control] START_SETUP executed: publisher, render and Minecraft collision requested.");
                }
                else if (request == "SYNC_CENTER")
                {
                    SyncCenter();
                    result = "OK|sync_center=scheduled";
                    WriteRLMCViewProbeDiagnostic("[launcher-control] SYNC_CENTER executed.");
                }
                else if (request == "CAMERA_HIDE_SYNC")
                {
                    HideLocalCar();
                    SyncStart();
                    result = "OK|camera_sync=on|car_hidden=yes";
                    WriteRLMCViewProbeDiagnostic("[launcher-control] CAMERA_HIDE_SYNC executed.");
                }
                else if (request == "CAMERA_RESTORE")
                {
                    SyncStop();
                    ShowLocalCar();
                    result = "OK|camera_sync=off|car_hidden=no";
                    WriteRLMCViewProbeDiagnostic("[launcher-control] CAMERA_RESTORE executed.");
                }
                else if (request == "BALANCE_RELOAD")
                {
                    if (ReloadBalanceConfig())
                    {
                        result = "OK|balance=reloaded";
                        WriteRLMCViewProbeDiagnostic("[launcher-control] BALANCE_RELOAD executed.");
                    }
                    else result = "ERR|BALANCE_RELOAD_FAILED";
                }
            }
            catch (const std::exception& ex) { result = std::string("ERR|") + ex.what(); }
            catch (...) { result = "ERR|UNHANDLED_EXCEPTION"; }
        }
        {
            std::lock_guard<std::mutex> lock(completion->mutex);
            completion->response = std::move(result);
            completion->done = true;
        }
        completion->cv.notify_one();
    });

    std::unique_lock<std::mutex> lock(completion->mutex);
    if (!completion->cv.wait_for(lock, std::chrono::seconds(5), [&]() { return completion->done; }))
        return "ERR|GAME_THREAD_TIMEOUT";
    return completion->response;
}

void RLMCViewProbe::InitializeGeometryTestPublisher()
{
    using namespace rlmc::geometry_test;
    const bool initialWorldActive = HasPlayableWorld(gameWrapper.get());
    std::lock_guard<std::mutex> lock(geometryTestPacketMutex_);
    geometryTestPacket_ = Packet{};
    geometryTestPacket_.magicVersion = kMagicVersion;
    geometryTestPacket_.timestampMs = UnixTimeMillisNow();
    geometryTestPacket_.enabled = initialWorldActive ? 1u : 0u; // suppress all fallback/test geometry while in the main menu
    geometryTestPacket_.cameraFov = 90.0f;
    geometryTestPacket_.depthCorrectionGlobalA = depthCorrectionGlobalA_.load(std::memory_order_acquire);
    geometryTestPacket_.depthCorrectionGlobalScale = depthCorrectionGlobalScale_.load(std::memory_order_acquire);
    geometryTestPacket_.depthCorrectionGlobalShift = depthCorrectionGlobalShift_.load(std::memory_order_acquire);
    geometryTestPacket_.depthCorrectionGlobalWidth = depthCorrectionGlobalWidth_.load(std::memory_order_acquire);

    POV startPov{};
    if (gameWrapper)
    {
        CameraWrapper startCamera = gameWrapper->GetCamera();
        if (!startCamera.IsNull()) startPov = startCamera.GetPOV();
    }
    // Do not seed the fixed mesh origin or packet with uninitialized/non-finite camera values.
    // If GetPOV briefly returns an invalid component during a menu/loading transition, retain a
    // finite origin; later Tick publications will replace the camera position when valid data returns.
    bool initialPositionSanitized = false;
    if (!std::isfinite(startPov.location.X)) { startPov.location.X = 0.0f; initialPositionSanitized = true; }
    if (!std::isfinite(startPov.location.Y)) { startPov.location.Y = 0.0f; initialPositionSanitized = true; }
    if (!std::isfinite(startPov.location.Z)) { startPov.location.Z = 0.0f; initialPositionSanitized = true; }
    if (!std::isfinite(startPov.FOV) || startPov.FOV < 30.0f || startPov.FOV > 150.0f)
        startPov.FOV = 90.0f;
    if (initialPositionSanitized)
        WriteRLMCViewProbeDiagnostic("[tcp-publisher-init] non-finite initial camera component sanitized to 0 before building the fixed cube origin.");
    geometryTestPacket_.cameraPosition[0] = startPov.location.X;
    geometryTestPacket_.cameraPosition[1] = startPov.location.Y;
    geometryTestPacket_.cameraPosition[2] = startPov.location.Z;
    geometryTestPacket_.cameraRotation[0] = startPov.rotation.Pitch;
    geometryTestPacket_.cameraRotation[1] = startPov.rotation.Yaw;
    geometryTestPacket_.cameraRotation[2] = startPov.rotation.Roll;
    if (std::isfinite(startPov.FOV) && startPov.FOV >= 30.0f && startPov.FOV <= 150.0f)
        geometryTestPacket_.cameraFov = startPov.FOV;

    geometryTestStartPov_ = startPov;
    geometryTestStartPovValid_ = true;
    geometryTestWorldWasActive_.store(initialWorldActive, std::memory_order_release);
    if (geometryTestShape_.load(std::memory_order_acquire) == 1)
    {
        BuildMockArenaPlaneMesh(geometryTestPacket_);
    }
    else
    {
        BuildMockCubeMesh(geometryTestPacket_, startPov);
    }
    geometryTestSequence_ = 2;
    geometryTestPacket_.sequence = geometryTestSequence_;
    WriteRLMCViewProbeDiagnostic(geometryTestShape_.load(std::memory_order_relaxed) == 1
        ? "[tcp-publisher-init] initial arena-plane packet created; field bounds X=[-5120,5120], Y=[-4096,4096], Z=16 RL units."
        : "[tcp-publisher-init] initial fixed world-cube packet created in process memory; no mapping/event APIs used.");
}

bool RLMCViewProbe::StartGeometryTestTcpServer()
{
    if (geometryTcpThread_.joinable())
    {
        if (geometryTcpServerRunning_.load(std::memory_order_acquire)) return true;
        StopGeometryTestTcpServer();
    }

    WSADATA wsaData{};
    const int startup = WSAStartup(MAKEWORD(2, 2), &wsaData);
    if (startup != 0)
    {
        WriteRLMCViewProbeDiagnostic("[tcp-server] WSAStartup failed: " + std::to_string(startup));
        return false;
    }
    geometryTcpWinsockStarted_ = true;

    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET)
    {
        const int error = WSAGetLastError();
        WriteRLMCViewProbeDiagnostic("[tcp-server] socket() failed: " + std::to_string(error));
        WSACleanup(); geometryTcpWinsockStarted_ = false;
        return false;
    }

    BOOL exclusive = TRUE;
    setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(rlmc::geometry_test::kTcpPort);
    inet_pton(AF_INET, rlmc::geometry_test::kTcpAddress, &address.sin_addr);
    if (bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR ||
        listen(listener, 1) == SOCKET_ERROR)
    {
        const int error = WSAGetLastError();
        closesocket(listener);
        WriteRLMCViewProbeDiagnostic("[tcp-server] bind/listen failed on 127.0.0.1:38761: " + std::to_string(error));
        WSACleanup(); geometryTcpWinsockStarted_ = false;
        return false;
    }

    u_long nonBlocking = 1;
    if (ioctlsocket(listener, FIONBIO, &nonBlocking) == SOCKET_ERROR)
    {
        const int error = WSAGetLastError();
        closesocket(listener);
        WriteRLMCViewProbeDiagnostic("[tcp-server] ioctlsocket(FIONBIO) failed: " + std::to_string(error));
        WSACleanup(); geometryTcpWinsockStarted_ = false;
        return false;
    }

    geometryTcpStop_.store(false, std::memory_order_release);
    if (geometryPacketUpdatedEvent_ != nullptr)
    {
        CloseHandle(geometryPacketUpdatedEvent_);
        geometryPacketUpdatedEvent_ = nullptr;
    }
    geometryPacketUpdatedEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr); // auto-reset, coalesces latest-pose updates
    if (geometryPacketUpdatedEvent_ == nullptr)
        WriteRLMCViewProbeDiagnostic("[tcp-server] could not create camera-packet wake event; using 1-ms polling fallback.");
    geometryTcpServerRunning_.store(true, std::memory_order_release);
    try
    {
        geometryTcpThread_ = std::thread(&RLMCViewProbe::GeometryTestTcpServerLoop, this,
                                         static_cast<std::uintptr_t>(listener));
    }
    catch (...)
    {
        geometryTcpServerRunning_.store(false, std::memory_order_release);
        closesocket(listener);
        if (geometryPacketUpdatedEvent_ != nullptr) { CloseHandle(geometryPacketUpdatedEvent_); geometryPacketUpdatedEvent_ = nullptr; }
        WSACleanup(); geometryTcpWinsockStarted_ = false;
        WriteRLMCViewProbeDiagnostic("[tcp-server] failed to create server thread.");
        return false;
    }

    WriteRLMCViewProbeDiagnostic("[tcp-server] listening on 127.0.0.1:38761; fixed-size RMG1 packets sent only when sequence changes.");
    return true;
}

void RLMCViewProbe::StopGeometryTestTcpServer()
{
    geometryTcpStop_.store(true, std::memory_order_release);
    if (geometryPacketUpdatedEvent_ != nullptr) SetEvent(geometryPacketUpdatedEvent_);
    if (geometryTcpThread_.joinable())
        geometryTcpThread_.join();
    geometryTcpServerRunning_.store(false, std::memory_order_release);
    if (geometryPacketUpdatedEvent_ != nullptr)
    {
        CloseHandle(geometryPacketUpdatedEvent_);
        geometryPacketUpdatedEvent_ = nullptr;
    }
    if (geometryTcpWinsockStarted_)
    {
        WSACleanup();
        geometryTcpWinsockStarted_ = false;
    }
}

void RLMCViewProbe::GeometryTestTcpServerLoop(std::uintptr_t listenerSocket)
{
    SOCKET listener = static_cast<SOCKET>(listenerSocket);
    SOCKET client = INVALID_SOCKET;
    std::uint64_t lastSentSequence = 0;
    std::uint64_t packetsSent = 0;
    bool previousMinecraftPoseActive = false;

    while (!geometryTcpStop_.load(std::memory_order_acquire))
    {
        if (client == INVALID_SOCKET)
        {
            fd_set readSet;
            FD_ZERO(&readSet);
            FD_SET(listener, &readSet);
            timeval timeout{};
            timeout.tv_sec = 0;
            timeout.tv_usec = 50000;
            const int selected = select(0, &readSet, nullptr, nullptr, &timeout);
            if (selected > 0 && FD_ISSET(listener, &readSet))
            {
                sockaddr_in peer{};
                int peerLength = sizeof(peer);
                SOCKET accepted = accept(listener, reinterpret_cast<sockaddr*>(&peer), &peerLength);
                if (accepted != INVALID_SOCKET)
                {
                    DWORD sendTimeoutMs = 250;
                    setsockopt(accepted, SOL_SOCKET, SO_SNDTIMEO,
                               reinterpret_cast<const char*>(&sendTimeoutMs), sizeof(sendTimeoutMs));
                    BOOL noDelay = TRUE;
                    setsockopt(accepted, IPPROTO_TCP, TCP_NODELAY,
                               reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
                    client = accepted;
                    lastSentSequence = 0;
                    WriteRLMCViewProbeDiagnostic("[tcp-server] ReShade client connected; beginning fixed-size RMG1 world-geometry packet stream.");
                }
            }
            else if (selected == SOCKET_ERROR && WSAGetLastError() != WSAEINTR)
            {
                WriteRLMCViewProbeDiagnostic("[tcp-server] select() failed; server thread will stop: " + std::to_string(WSAGetLastError()));
                break;
            }
            continue;
        }

        rlmc::geometry_test::Packet snapshot{};
        {
            std::lock_guard<std::mutex> lock(geometryTestPacketMutex_);
            snapshot = geometryTestPacket_;
        }

        // RMG1 is also the live camera/projection channel consumed by the ReShade RLMV mesh
        // renderer. The old active-Minecraft gate stopped every RMG1 packet while 31416 poses
        // were fresh; moving kept that gate open continuously, so ReShade's 2-second camera
        // watchdog expired and Minecraft geometry disappeared. Keep the current CameraWrapper
        // snapshot flowing in both modes. With live RLMV sections present, the add-on renders
        // those sections and does not draw the diagnostic RMG1 mesh unless explicit force mode
        // (enabled=3) is selected.
        MinecraftPose minecraftPose{};
        const bool minecraftActive = TryGetMinecraftPose(minecraftPose);
        if (minecraftActive && !previousMinecraftPoseActive)
            WriteRLMCViewProbeDiagnostic("[RMG1] Minecraft pose is fresh; continuing live camera/projection packets required by the RLMV section renderer.");
        else if (!minecraftActive && previousMinecraftPoseActive)
            WriteRLMCViewProbeDiagnostic("[RMG1] Minecraft pose is stale; continuing camera/projection packets from the current Rocket League camera.");
        previousMinecraftPoseActive = minecraftActive;
        if (snapshot.sequence != 0 && snapshot.sequence != lastSentSequence)
        {
            const char* bytes = reinterpret_cast<const char*>(&snapshot);
            int totalSent = 0;
            bool success = true;
            const int packetBytes = static_cast<int>(sizeof(snapshot));
            while (totalSent < packetBytes && !geometryTcpStop_.load(std::memory_order_acquire))
            {
                const int sent = send(client, bytes + totalSent, packetBytes - totalSent, 0);
                if (sent <= 0)
                {
                    success = false;
                    break;
                }
                totalSent += sent;
            }
            if (!success || totalSent != packetBytes)
            {
                const int error = WSAGetLastError();
                closesocket(client);
                client = INVALID_SOCKET;
                WriteRLMCViewProbeDiagnostic("[tcp-server] packet send failed; client disconnected: " + std::to_string(error));
                continue;
            }
            lastSentSequence = snapshot.sequence;
            ++packetsSent;
            if (packetsSent == 1)
            {
                std::ostringstream detail;
                detail << "[tcp-server] first RMG1 TCP packet sent; bytes=" << sizeof(snapshot)
                       << " sequence=" << snapshot.sequence
                       << " magicVersion=0x" << std::hex << snapshot.magicVersion << std::dec
                       << " vertexCount=" << snapshot.vertexCount
                       << " enabled=" << snapshot.enabled
                       << " fov=" << snapshot.cameraFov
                       << " camera=(" << snapshot.cameraPosition[0] << "," << snapshot.cameraPosition[1] << "," << snapshot.cameraPosition[2] << ")"
                       << " origin=(" << snapshot.meshOrigin[0] << "," << snapshot.meshOrigin[1] << "," << snapshot.meshOrigin[2] << ")"
                       << " firstVertex=(" << snapshot.vertices[0].x << "," << snapshot.vertices[0].y << "," << snapshot.vertices[0].z << ")";
                WriteRLMCViewProbeDiagnostic(detail.str());
            }
            else if (packetsSent % 300 == 0)
                WriteRLMCViewProbeDiagnostic("[tcp-server] packets sent=" + std::to_string(packetsSent) + ", latest sequence=" + std::to_string(snapshot.sequence));
        }
        if (geometryPacketUpdatedEvent_ != nullptr)
            WaitForSingleObject(geometryPacketUpdatedEvent_, 50);
        else
            Sleep(1);
    }

    if (client != INVALID_SOCKET) closesocket(client);
    if (listener != INVALID_SOCKET) closesocket(listener);
    geometryTcpServerRunning_.store(false, std::memory_order_release);
    WriteRLMCViewProbeDiagnostic("[tcp-server] server thread exited and sockets were closed.");
}

void RLMCViewProbe::PublishGeometryTestPacket(const POV& pov, bool worldActive)
{
    using namespace rlmc::geometry_test;
    std::lock_guard<std::mutex> lock(geometryTestPacketMutex_);

    const uint32_t previousEnabled = geometryTestPacket_.enabled;
    const bool previousCameraUnsynced = (geometryTestPacket_.meshRevision & kCameraUnsyncedFlag) != 0u;
    const bool cameraUnsynced = !liveSyncActive_;
    geometryTestPacket_.meshRevision = (geometryTestPacket_.meshRevision & kMeshRevisionMask) |
        (cameraUnsynced ? kCameraUnsyncedFlag : 0u);
    const float previousPosition[3] = {
        geometryTestPacket_.cameraPosition[0], geometryTestPacket_.cameraPosition[1], geometryTestPacket_.cameraPosition[2]
    };
    const int previousRotation[3] = {
        geometryTestPacket_.cameraRotation[0], geometryTestPacket_.cameraRotation[1], geometryTestPacket_.cameraRotation[2]
    };
    const float previousFov = geometryTestPacket_.cameraFov;
    const float previousDepthCorrectionGlobalA = geometryTestPacket_.depthCorrectionGlobalA;
    const float previousDepthCorrectionGlobalScale = geometryTestPacket_.depthCorrectionGlobalScale;
    const float previousDepthCorrectionGlobalShift = geometryTestPacket_.depthCorrectionGlobalShift;
    const float previousDepthCorrectionGlobalWidth = geometryTestPacket_.depthCorrectionGlobalWidth;
    geometryTestPacket_.depthCorrectionGlobalA = depthCorrectionGlobalA_.load(std::memory_order_acquire);
    geometryTestPacket_.depthCorrectionGlobalScale = depthCorrectionGlobalScale_.load(std::memory_order_acquire);
    geometryTestPacket_.depthCorrectionGlobalShift = depthCorrectionGlobalShift_.load(std::memory_order_acquire);
    geometryTestPacket_.depthCorrectionGlobalWidth = depthCorrectionGlobalWidth_.load(std::memory_order_acquire);
    const uint32_t desiredEnabled = worldActive
        ? (geometryTestForce_.load(std::memory_order_acquire) ? 3u :
            (geometryTestDrawEnabled_.load(std::memory_order_acquire) ? 2u : 1u)) : 0u;

    geometryTestPacket_.magicVersion = kMagicVersion;
    geometryTestPacket_.enabled = desiredEnabled;
    if (worldActive)
    {
        const bool cameraPositionFinite = std::isfinite(pov.location.X) &&
            std::isfinite(pov.location.Y) && std::isfinite(pov.location.Z);
        if (cameraPositionFinite)
        {
            geometryTestPacket_.cameraPosition[0] = pov.location.X;
            geometryTestPacket_.cameraPosition[1] = pov.location.Y;
            geometryTestPacket_.cameraPosition[2] = pov.location.Z;
        }
        else
        {
            static std::atomic<bool> invalidCameraPositionLogged{ false };
            if (!invalidCameraPositionLogged.exchange(true, std::memory_order_relaxed))
                WriteRLMCViewProbeDiagnostic("[tcp-publisher] non-finite live camera position observed; retaining last finite camera position for this packet.");
        }
        geometryTestPacket_.cameraRotation[0] = pov.rotation.Pitch;
        geometryTestPacket_.cameraRotation[1] = pov.rotation.Yaw;
        geometryTestPacket_.cameraRotation[2] = pov.rotation.Roll;
        if (std::isfinite(pov.FOV) && pov.FOV >= 30.0f && pov.FOV <= 150.0f)
            geometryTestPacket_.cameraFov = pov.FOV;
    }

    const bool cameraChanged =
        geometryTestPacket_.cameraPosition[0] != previousPosition[0] ||
        geometryTestPacket_.cameraPosition[1] != previousPosition[1] ||
        geometryTestPacket_.cameraPosition[2] != previousPosition[2] ||
        geometryTestPacket_.cameraRotation[0] != previousRotation[0] ||
        geometryTestPacket_.cameraRotation[1] != previousRotation[1] ||
        geometryTestPacket_.cameraRotation[2] != previousRotation[2] ||
        geometryTestPacket_.cameraFov != previousFov;
    const bool stateChanged = desiredEnabled != previousEnabled || previousCameraUnsynced != cameraUnsynced ||
        geometryTestPacket_.depthCorrectionGlobalA != previousDepthCorrectionGlobalA ||
        geometryTestPacket_.depthCorrectionGlobalScale != previousDepthCorrectionGlobalScale ||
        geometryTestPacket_.depthCorrectionGlobalShift != previousDepthCorrectionGlobalShift ||
        geometryTestPacket_.depthCorrectionGlobalWidth != previousDepthCorrectionGlobalWidth;
    const uint64_t now = UnixTimeMillisNow();
    // Keep the receiver's stale-packet watchdog satisfied while stationary, but don't send a
    // duplicate camera sample every frame. Moving frames are published immediately; idle heartbeat=100ms.
    const bool heartbeatDue = geometryTestPacket_.timestampMs == 0 || now < geometryTestPacket_.timestampMs ||
        now - geometryTestPacket_.timestampMs >= 100u;
    if (!cameraChanged && !stateChanged && !heartbeatDue) return;

    geometryTestPacket_.timestampMs = now;
    const std::uint64_t nextEvenSequence = (geometryTestSequence_ & 1u) ? geometryTestSequence_ + 1u : geometryTestSequence_ + 2u;
    geometryTestSequence_ = nextEvenSequence;
    geometryTestPacket_.sequence = nextEvenSequence;
    if (geometryPacketUpdatedEvent_ != nullptr) SetEvent(geometryPacketUpdatedEvent_);
}

void RLMCViewProbe::SyncDepthCorrectionGlobalParametersToPacket()
{
    {
        std::lock_guard<std::mutex> lock(geometryTestPacketMutex_);
        geometryTestPacket_.depthCorrectionGlobalA = depthCorrectionGlobalA_.load(std::memory_order_acquire);
        geometryTestPacket_.depthCorrectionGlobalScale = depthCorrectionGlobalScale_.load(std::memory_order_acquire);
        geometryTestPacket_.depthCorrectionGlobalShift = depthCorrectionGlobalShift_.load(std::memory_order_acquire);
        geometryTestPacket_.depthCorrectionGlobalWidth = depthCorrectionGlobalWidth_.load(std::memory_order_acquire);
        geometryTestPacket_.timestampMs = UnixTimeMillisNow();
        const std::uint64_t nextEvenSequence = (geometryTestSequence_ & 1u)
            ? geometryTestSequence_ + 1u : geometryTestSequence_ + 2u;
        geometryTestSequence_ = nextEvenSequence;
        geometryTestPacket_.sequence = nextEvenSequence;
    }
    if (geometryPacketUpdatedEvent_ != nullptr)
        SetEvent(geometryPacketUpdatedEvent_);
}

void RLMCViewProbe::SetDepthCorrectionGlobalParameter(std::vector<std::string> args, const std::string& parameter)
{
    std::atomic<float>* target = nullptr;
    float current = 0.0f;
    if (parameter == "a") { target = &depthCorrectionGlobalA_; current = target->load(std::memory_order_acquire); }
    else if (parameter == "scale") { target = &depthCorrectionGlobalScale_; current = target->load(std::memory_order_acquire); }
    else if (parameter == "shift") { target = &depthCorrectionGlobalShift_; current = target->load(std::memory_order_acquire); }
    else if (parameter == "width") { target = &depthCorrectionGlobalWidth_; current = target->load(std::memory_order_acquire); }
    else return;

    const std::string command = "rlmc_mesh_depth_global_" + parameter;
    if (args.size() <= 1)
    {
        std::ostringstream out;
        out << "[RLMC] Current global-height parabola " << parameter << "=" << current
            << ". Usage: " << command << " <value>. Full settings: rlmc_mesh_depth_global_params.";
        cvarManager->log(out.str());
        return;
    }
    if (args.size() != 2)
    {
        cvarManager->log("[RLMC] Usage: " + command + " <value>.");
        return;
    }

    float value = 0.0f;
    try
    {
        std::size_t parsedCharacters = 0;
        value = std::stof(args[1], &parsedCharacters);
        if (parsedCharacters != args[1].size()) throw std::invalid_argument("trailing characters");
    }
    catch (...)
    {
        cvarManager->log("[RLMC] Invalid global-height parabola value. Enter one finite number.");
        return;
    }
    if (!std::isfinite(value))
    {
        cvarManager->log("[RLMC] Global-height parabola value must be finite.");
        return;
    }
    if (parameter == "a" && std::fabs(value) > 1.0e10f)
    {
        cvarManager->log("[RLMC] Global parabola a must be between -10000000000 and 10000000000.");
        return;
    }
    if (parameter == "scale" && std::fabs(value) > 1000000.0f)
    {
        cvarManager->log("[RLMC] Global parabola scale must be between -1000000 and 1000000.");
        return;
    }
    if (parameter == "shift" && std::fabs(value) > 1000000.0f)
    {
        cvarManager->log("[RLMC] Global parabola shift must be between -1000000 and 1000000 RL units.");
        return;
    }
    if (parameter == "width" && (value < 1.0f || value > 1000000.0f))
    {
        cvarManager->log("[RLMC] Global parabola width must be between 1 and 1000000 RL units.");
        return;
    }

    target->store(value, std::memory_order_release);
    SyncDepthCorrectionGlobalParametersToPacket();
    std::ostringstream out;
    out << "[RLMC] Global camera-height depth parabola " << parameter << " set to " << value << ".";
    cvarManager->log(out.str());
    WriteRLMCViewProbeDiagnostic("[depth-correction-global] " + parameter + " set to " + std::to_string(value) + ".");
}

void RLMCViewProbe::SetDepthCorrectionGlobalParameters(std::vector<std::string> args)
{
    if (args.size() <= 1)
    {
        std::ostringstream out;
        out << "[RLMC] Global camera-height depth parabola: a=" << depthCorrectionGlobalA_.load(std::memory_order_acquire)
            << ", scale=" << depthCorrectionGlobalScale_.load(std::memory_order_acquire)
            << ", shift=" << depthCorrectionGlobalShift_.load(std::memory_order_acquire)
            << ", width=" << depthCorrectionGlobalWidth_.load(std::memory_order_acquire)
            << ". Usage: rlmc_mesh_depth_global_params <a> <scale> <shift> <width>.";
        cvarManager->log(out.str());
        return;
    }
    if (args.size() != 5)
    {
        cvarManager->log("[RLMC] Usage: rlmc_mesh_depth_global_params <a> <scale> <shift> <width>.");
        return;
    }

    float values[4]{};
    const char* names[4] = { "a", "scale", "shift", "width" };
    for (int i = 0; i < 4; ++i)
    {
        try
        {
            std::size_t parsedCharacters = 0;
            values[i] = std::stof(args[static_cast<std::size_t>(i + 1)], &parsedCharacters);
            if (parsedCharacters != args[static_cast<std::size_t>(i + 1)].size()) throw std::invalid_argument("trailing characters");
        }
        catch (...)
        {
            cvarManager->log(std::string("[RLMC] Invalid global parabola ") + names[i] + ". Enter four finite numbers: a, scale, shift, width.");
            return;
        }
        if (!std::isfinite(values[i]))
        {
            cvarManager->log(std::string("[RLMC] Global parabola ") + names[i] + " must be finite.");
            return;
        }
    }
    if (std::fabs(values[0]) > 1.0e10f || std::fabs(values[1]) > 1000000.0f ||
        std::fabs(values[2]) > 1000000.0f || values[3] < 1.0f || values[3] > 1000000.0f)
    {
        cvarManager->log("[RLMC] Parameter range: |a|<=10000000000, |scale|<=1000000, |shift|<=1000000, width=1..1000000 RL units.");
        return;
    }

    depthCorrectionGlobalA_.store(values[0], std::memory_order_release);
    depthCorrectionGlobalScale_.store(values[1], std::memory_order_release);
    depthCorrectionGlobalShift_.store(values[2], std::memory_order_release);
    depthCorrectionGlobalWidth_.store(values[3], std::memory_order_release);
    SyncDepthCorrectionGlobalParametersToPacket();
    std::ostringstream out;
    out << "[RLMC] Global camera-height depth parabola set: a=" << values[0] << ", scale=" << values[1]
        << ", shift=" << values[2] << ", width=" << values[3] << ".";
    cvarManager->log(out.str());
    WriteRLMCViewProbeDiagnostic("[depth-correction-global] all parameters updated.");
}

void RLMCViewProbe::SetGeometryTestShape(std::vector<std::string> args)
{
    const int current = geometryTestShape_.load(std::memory_order_acquire);
    // BakkesMod notifier arguments include the command itself at args[0].
    // With no user-supplied value the vector has one element; with "cube" or
    // "plane" it has two: [command_name, user_argument].
    if (args.size() <= 1)
    {
        cvarManager->log(current == 1
            ? "[RLMC] Current mesh shape: plane. Use rlmc_mesh_test_shape cube to switch back."
            : "[RLMC] Current mesh shape: cube. Use rlmc_mesh_test_shape plane to replace the floor.");
        return;
    }

    if (args.size() != 2)
    {
        cvarManager->log("[RLMC] Usage: rlmc_mesh_test_shape cube|plane");
        return;
    }

    std::string requested = args[1];
    std::transform(requested.begin(), requested.end(), requested.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    int newShape = -1;
    if (requested == "cube") newShape = 0;
    else if (requested == "plane" || requested == "arena_plane") newShape = 1;
    else
    {
        cvarManager->log("[RLMC] Unknown mesh shape. Use rlmc_mesh_test_shape cube|plane.");
        return;
    }

    const int oldShape = geometryTestShape_.exchange(newShape, std::memory_order_acq_rel);
    if (oldShape == newShape)
    {
        cvarManager->log(newShape == 1 ? "[RLMC] Arena plane is already selected." : "[RLMC] Cube is already selected.");
        return;
    }

    bool rebuiltLivePacket = false;
    if (geometryTestPublisherActive_.load(std::memory_order_acquire) &&
        geometryTcpServerRunning_.load(std::memory_order_acquire))
    {
        std::lock_guard<std::mutex> lock(geometryTestPacketMutex_);
        if (geometryTestStartPovValid_)
        {
            if (newShape == 1)
            {
                BuildMockArenaPlaneMesh(geometryTestPacket_);
                    }
            else
            {
                BuildMockCubeMesh(geometryTestPacket_, geometryTestStartPov_);
                    }

            geometryTestPacket_.magicVersion = rlmc::geometry_test::kMagicVersion;
            geometryTestPacket_.timestampMs = UnixTimeMillisNow();
            // Preserve the publisher's current enabled/world-active state. PublishGeometryTestPacket
            // will refresh it from the next live game-thread tick without a transient off-menu draw.
            const std::uint64_t nextEvenSequence = (geometryTestSequence_ & 1u)
                ? geometryTestSequence_ + 1u : geometryTestSequence_ + 2u;
            geometryTestSequence_ = nextEvenSequence;
            geometryTestPacket_.sequence = nextEvenSequence;
            if (geometryPacketUpdatedEvent_ != nullptr) SetEvent(geometryPacketUpdatedEvent_);
            rebuiltLivePacket = true;
        }
    }

    const char* shapeName = newShape == 1 ? "plane" : "cube";
    WriteRLMCViewProbeDiagnostic(std::string("[command] rlmc_mesh_test_shape switched to ") + shapeName +
        (rebuiltLivePacket ? "; live RMG1 packet rebuilt." : "; selection saved for the next publisher start."));
    if (newShape == 1)
        cvarManager->log(rebuiltLivePacket
            ? "[RLMC] Arena plane selected live (10240 x 8192 RL units, Z=16). The floor-replacement plane should be visible now. Switch back with rlmc_mesh_test_shape cube."
            : "[RLMC] Arena plane selected for the next publisher start. Run rlmc_mesh_test_start/render to display it.");
    else
        cvarManager->log(rebuiltLivePacket
            ? "[RLMC] Cube selected live. The original cube placement and six diagnostic colors are restored."
            : "[RLMC] Cube selected for the next publisher start.");
}

void RLMCViewProbe::StartMinecraftCollisionSharedMemoryReader()
{
    if (minecraftCollisionSharedMemoryThread_.joinable()) return;
    minecraftCollisionServerStop_.store(false, std::memory_order_release);
    minecraftCollisionSharedMemoryThread_ = std::thread([this]() { MinecraftCollisionSharedMemoryLoop(); });
}

void RLMCViewProbe::StopMinecraftCollisionSharedMemoryReader()
{
    minecraftCollisionServerStop_.store(true, std::memory_order_release);
    if (minecraftCollisionSharedMemoryThread_.joinable()) minecraftCollisionSharedMemoryThread_.join();
    minecraftCollisionServerRunning_.store(false, std::memory_order_release);
    minecraftCollisionClientConnected_.store(false, std::memory_order_release);
    ClearMinecraftCollisionWorld("collision receiver stopped");
}

void RLMCViewProbe::MinecraftCollisionSharedMemoryLoop()
{
    rlmc::shared_memory::PacketReader reader(rlmc::collision::kSharedMemoryName, rlmc::collision::kMagic,
        static_cast<std::uint32_t>(sizeof(rlmc::collision::Header) + rlmc::collision::kMaxPayloadBytes));
    minecraftCollisionServerRunning_.store(true, std::memory_order_release);
    WriteRLMCViewProbeDiagnostic("[RLCX] shared-memory consumer waiting for Local\\RLMC_PacketMailbox_RLCX_v1; transport magic=RLCX+v1 and each packet checks RLCX magic/version.");
    bool wasProducerActive = false;
    while (!minecraftCollisionServerStop_.load(std::memory_order_acquire))
    {
        const bool producerActive = reader.ProducerActive();
        if (producerActive && !wasProducerActive)
        {
            minecraftCollisionClientConnected_.store(true, std::memory_order_release);
            WriteRLMCViewProbeDiagnostic("[RLCX] ReShade shared-memory producer became active.");
        }
        else if (!producerActive && wasProducerActive)
        {
            minecraftCollisionClientConnected_.store(false, std::memory_order_release);
            minecraftCollisionEnabled_.store(false, std::memory_order_release);
            ClearMinecraftCollisionWorld("ReShade shared-memory producer timed out; collision disabled to avoid stale geometry");
            // Do not keep the old consumer-session token after clearing the cache. If we do,
            // ReShade may resume by publishing only heartbeat messages and never replay the
            // RLMV-derived section/entity snapshot. The next TryRead() announces a new session;
            // ReShade detects it and reconstructs the full RLCX cache from its visual caches.
            reader.ResetConsumerSession();
            WriteRLMCViewProbeDiagnostic("[RLCX] shared-memory producer timed out; cache cleared, collision paused, and consumer session reset to force full snapshot replay.");
        }
        wasProducerActive = producerActive;

        std::vector<std::uint8_t> packet;
        if (!reader.TryRead(packet)) { Sleep(1); continue; }
        if (packet.empty())
        {
            minecraftCollisionRejectedPackets_.fetch_add(1, std::memory_order_relaxed);
            WriteRLMCViewProbeDiagnostic("[RLCX] malformed shared-memory slot rejected and acknowledged.");
            continue;
        }
        if (packet.size() < sizeof(rlmc::collision::Header))
        {
            minecraftCollisionRejectedPackets_.fetch_add(1, std::memory_order_relaxed);
            WriteRLMCViewProbeDiagnostic("[RLCX] shared-memory packet shorter than the protocol header.");
            continue;
        }
        rlmc::collision::Header header{};
        std::memcpy(&header, packet.data(), sizeof(header));
        if (header.magic != rlmc::collision::kMagic || header.version != rlmc::collision::kVersion ||
            header.headerBytes != sizeof(header) || header.payloadBytes > rlmc::collision::kMaxPayloadBytes ||
            packet.size() != sizeof(header) + static_cast<std::size_t>(header.payloadBytes))
        {
            minecraftCollisionRejectedPackets_.fetch_add(1, std::memory_order_relaxed);
            WriteRLMCViewProbeDiagnostic("[RLCX] invalid magic/version/size in shared-memory packet; packet rejected.");
            continue;
        }
        std::vector<std::uint8_t> payload(packet.begin() + sizeof(header), packet.end());
        if (!ProcessMinecraftCollisionMessage(header, payload))
        {
            minecraftCollisionRejectedPackets_.fetch_add(1, std::memory_order_relaxed);
            WriteRLMCViewProbeDiagnostic("[RLCX] invalid mesh packet rejected; waiting for the next validated shared-memory message.");
            continue;
        }
        minecraftCollisionReceivedPackets_.fetch_add(1, std::memory_order_relaxed);
    }
    minecraftCollisionServerRunning_.store(false, std::memory_order_release);
    minecraftCollisionClientConnected_.store(false, std::memory_order_release);
}

bool RLMCViewProbe::ProcessMinecraftCollisionMessage(const rlmc::collision::Header& header,
                                                       const std::vector<std::uint8_t>& payload)
{
    using namespace rlmc::collision;
    if (header.payloadBytes != payload.size() || header.reserved != 0 || header.materialMode > rlmc::collision::kLivingEntityMaterialMode) return false;
    const auto type = static_cast<MessageType>(header.type);
    if (type == MessageType::Heartbeat)
    {
        if (!payload.empty() || header.blockCount != 0 || header.materialMode != 0) return false;
        std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
        if (header.worldGeneration < minecraftCollisionWorldGeneration_) return true;
        if (header.worldGeneration > minecraftCollisionWorldGeneration_)
        {
            minecraftCollisionSections_.clear();
            minecraftCollisionLivingEntities_.clear();
            minecraftBlockRemainingHitPoints_.clear();
            minecraftPendingBrokenBlocksUntilMs_.clear();
            minecraftCollisionWorldGeneration_ = header.worldGeneration;
        }
        return true;
    }
    if (type == MessageType::WorldReset)
    {
        if (!payload.empty() || header.blockCount != 0 || header.materialMode != 0) return false;
        {
            std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
            if (header.worldGeneration < minecraftCollisionWorldGeneration_) return true;
            minecraftCollisionWorldGeneration_ = header.worldGeneration;
            minecraftCollisionSections_.clear();
            minecraftCollisionLivingEntities_.clear();
            minecraftBlockRemainingHitPoints_.clear();
            minecraftPendingBrokenBlocksUntilMs_.clear();
        }
        minecraftCollisionResetEpoch_.fetch_add(1, std::memory_order_acq_rel);
        WriteRLMCViewProbeDiagnostic("[RLCX] accepted WORLD_RESET generation=" + std::to_string(header.worldGeneration) + "; shared render-mesh collision caches cleared.");
        return true;
    }

    if (type == MessageType::LivingEntityRemove) {
        if (header.materialMode != kLivingEntityMaterialMode || header.blockCount != 0 || !payload.empty() ||
            header.sectionX < 0 || header.sectionX > 10000000 || header.sectionY != 0 || header.sectionZ != 0 ||
            header.groundY != 0) return false;
        const auto key = std::make_tuple(header.sectionX, 0, 0);
        std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
        if (header.worldGeneration < minecraftCollisionWorldGeneration_) return true;
        if (header.worldGeneration > minecraftCollisionWorldGeneration_) {
            minecraftCollisionSections_.clear();
            minecraftCollisionLivingEntities_.clear();
            minecraftBlockRemainingHitPoints_.clear();
            minecraftPendingBrokenBlocksUntilMs_.clear();
            minecraftCollisionWorldGeneration_ = header.worldGeneration;
            minecraftCollisionResetEpoch_.fetch_add(1, std::memory_order_acq_rel);
        }
        auto found = minecraftCollisionLivingEntities_.find(key);
        if (found != minecraftCollisionLivingEntities_.end() && header.sequence >= found->second->sequence)
            minecraftCollisionLivingEntities_.erase(found);
        return true;
    }

    if (type == MessageType::LivingEntityUpsert) {
        if (header.materialMode != kLivingEntityMaterialMode || header.blockCount != 1 ||
            header.sectionX < 0 || header.sectionX > 10000000 || header.sectionY != 0 || header.sectionZ != 0 ||
            header.groundY != 0 || payload.size() < sizeof(BlockHeader)) return false;
        BlockHeader blockHeader{};
        std::memcpy(&blockHeader, payload.data(), sizeof(blockHeader));
        if (blockHeader.blockX != header.sectionX || blockHeader.blockY != 0 || blockHeader.blockZ != 0 ||
            blockHeader.blockStateId != kLivingEntityCollisionStateId || blockHeader.triangleCount < 1 ||
            blockHeader.triangleCount > kMaxTrianglesPerBlock ||
            payload.size() != sizeof(BlockHeader) + static_cast<std::size_t>(blockHeader.triangleCount) * sizeof(Triangle)) return false;
        auto block = std::make_shared<MinecraftCollisionBlock>();
        block->blockX = blockHeader.blockX; block->blockY = blockHeader.blockY; block->blockZ = blockHeader.blockZ;
        block->blockStateId = blockHeader.blockStateId;
        block->destroySpeed = blockHeader.destroySpeed;
        block->materialFlags = blockHeader.materialFlags;
        block->slimeBlock = (blockHeader.materialFlags & rlmc::collision::kBlockFlagSlime) != 0u;
        block->fireVolume = (blockHeader.materialFlags & rlmc::collision::kBlockFlagFire) != 0u;
        block->sequence = header.sequence;
        block->triangles.reserve(blockHeader.triangleCount);
        bool haveBounds = false;
        rlmc::triangle_mesh_collision::Aabb bounds{};
        auto updateEntityBounds = [&](rlmc::triangle_mesh_collision::Point3 p) {
            if (!rlmc::triangle_mesh_collision::IsFinite(p) || std::fabs(p.x) > 1.0e7f ||
                std::fabs(p.y) > 1.0e7f || std::fabs(p.z) > 1.0e7f) return false;
            if (!haveBounds) { bounds.minimum = p; bounds.maximum = p; haveBounds = true; }
            else {
                bounds.minimum.x = (std::min)(bounds.minimum.x, p.x); bounds.minimum.y = (std::min)(bounds.minimum.y, p.y); bounds.minimum.z = (std::min)(bounds.minimum.z, p.z);
                bounds.maximum.x = (std::max)(bounds.maximum.x, p.x); bounds.maximum.y = (std::max)(bounds.maximum.y, p.y); bounds.maximum.z = (std::max)(bounds.maximum.z, p.z);
            }
            return true;
        };
        std::size_t offset = sizeof(BlockHeader);
        for (std::uint32_t i = 0; i < blockHeader.triangleCount; ++i) {
            Triangle wire{}; std::memcpy(&wire, payload.data() + offset, sizeof(wire)); offset += sizeof(wire);
            for (float value : wire.xyz) if (!std::isfinite(value) || std::fabs(value) > 1.0e7f) return false;
            rlmc::triangle_mesh_collision::Triangle tri{};
            tri.a = {wire.xyz[0], wire.xyz[1], wire.xyz[2]}; tri.b = {wire.xyz[3], wire.xyz[4], wire.xyz[5]}; tri.c = {wire.xyz[6], wire.xyz[7], wire.xyz[8]};
            tri.contactEnabled = (wire.flags & 1u) != 0;
            if (!updateEntityBounds(tri.a) || !updateEntityBounds(tri.b) || !updateEntityBounds(tri.c)) return false;
            block->triangles.push_back(tri);
        }
        if (!haveBounds || !rlmc::triangle_mesh_collision::IsValidAabb(bounds)) return false;
        block->bounds = bounds;
        block->closedTriangleMesh = rlmc::triangle_mesh_collision::IsClosedTriangleMesh(
            block->triangles.data(), block->triangles.size());
        const auto key = std::make_tuple(header.sectionX, 0, 0);
        std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
        if (header.worldGeneration < minecraftCollisionWorldGeneration_) return true;
        if (header.worldGeneration > minecraftCollisionWorldGeneration_) {
            minecraftCollisionSections_.clear(); minecraftCollisionLivingEntities_.clear();
            minecraftBlockRemainingHitPoints_.clear(); minecraftPendingBrokenBlocksUntilMs_.clear();
            minecraftCollisionWorldGeneration_ = header.worldGeneration;
            minecraftCollisionResetEpoch_.fetch_add(1, std::memory_order_acq_rel);
        }
        auto old = minecraftCollisionLivingEntities_.find(key);
        if (old != minecraftCollisionLivingEntities_.end() && old->second->sequence >= header.sequence) return true;
        minecraftCollisionLivingEntities_[key] = std::move(block);
        return true;
    }

    if (type != MessageType::SectionUpsert && type != MessageType::SectionRemove) return false;
    if (header.materialMode > 4u) return false;
    if (header.sectionX < -128 || header.sectionX > 128 || header.sectionZ < -128 || header.sectionZ > 128 ||
        header.sectionY < -128 || header.sectionY > 128 || header.groundY < -2048 || header.groundY > 2048)
        return false;

    const auto key = std::make_tuple(header.sectionX, header.sectionY, header.sectionZ, header.materialMode);
    if (type == MessageType::SectionRemove)
    {
        if (!payload.empty() || header.blockCount != 0) return false;
        std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
        if (header.worldGeneration < minecraftCollisionWorldGeneration_) return true;
        if (header.worldGeneration > minecraftCollisionWorldGeneration_)
        {
            minecraftCollisionSections_.clear();
            minecraftCollisionLivingEntities_.clear();
            minecraftBlockRemainingHitPoints_.clear();
            minecraftPendingBrokenBlocksUntilMs_.clear();
            minecraftCollisionWorldGeneration_ = header.worldGeneration;
            minecraftCollisionResetEpoch_.fetch_add(1, std::memory_order_acq_rel);
        }
        auto found = minecraftCollisionSections_.find(key);
        if (found != minecraftCollisionSections_.end() && header.sequence >= found->second.sequence)
            minecraftCollisionSections_.erase(found);
        return true;
    }

    if (header.blockCount == 0 || header.blockCount > kMaxBlocksPerSection ||
        header.payloadBytes > kMaxPayloadBytes) return false;
    MinecraftCollisionSection section{};
    section.sectionX = header.sectionX;
    section.sectionY = header.sectionY;
    section.sectionZ = header.sectionZ;
    section.groundY = header.groundY;
    section.materialMode = header.materialMode;
    section.worldGeneration = header.worldGeneration;
    section.sequence = header.sequence;
    bool sectionHasBounds = false;
    section.bounds.minimum = {0.0f, 0.0f, 0.0f};
    section.bounds.maximum = {0.0f, 0.0f, 0.0f};

    std::size_t offset = 0;
    section.blocks.reserve(header.blockCount);
    for (std::uint32_t blockIndex = 0; blockIndex < header.blockCount; ++blockIndex)
    {
        if (offset + sizeof(BlockHeader) > payload.size()) return false;
        BlockHeader blockHeader{};
        std::memcpy(&blockHeader, payload.data() + offset, sizeof(blockHeader));
        offset += sizeof(blockHeader);
        if (blockHeader.blockX < header.sectionX * 16 || blockHeader.blockX >= (header.sectionX + 1) * 16 ||
            blockHeader.blockY < header.sectionY * 16 || blockHeader.blockY >= (header.sectionY + 1) * 16 ||
            blockHeader.blockZ < header.sectionZ * 16 || blockHeader.blockZ >= (header.sectionZ + 1) * 16 ||
            !std::isfinite(blockHeader.destroySpeed) || blockHeader.destroySpeed < -1.0f || blockHeader.destroySpeed > 1.0e6f ||
            (blockHeader.materialFlags & ~(kBlockFlagSlime | kBlockFlagFire)) != 0u ||
            blockHeader.triangleCount < 1 || blockHeader.triangleCount > kMaxTrianglesPerBlock ||
            offset + static_cast<std::size_t>(blockHeader.triangleCount) * sizeof(Triangle) > payload.size()) return false;

        auto block = std::make_shared<MinecraftCollisionBlock>();
        block->blockX = blockHeader.blockX;
        block->blockY = blockHeader.blockY;
        block->blockZ = blockHeader.blockZ;
        block->blockStateId = blockHeader.blockStateId;
        block->destroySpeed = blockHeader.destroySpeed;
        block->materialFlags = blockHeader.materialFlags;
        block->slimeBlock = (blockHeader.materialFlags & rlmc::collision::kBlockFlagSlime) != 0u;
        block->sequence = header.sequence;
        block->fluidVolume = header.materialMode == rlmc::collision::kFluidMaterialMode &&
            (blockHeader.blockStateId == rlmc::collision::kWaterFluidCollisionStateId ||
             blockHeader.blockStateId == rlmc::collision::kLavaFluidCollisionStateId);
        block->lavaVolume = block->fluidVolume &&
            blockHeader.blockStateId == rlmc::collision::kLavaFluidCollisionStateId;
        block->triangles.reserve(blockHeader.triangleCount);
        bool blockHasBounds = false;
        rlmc::triangle_mesh_collision::Aabb bounds{};
        auto updateBounds = [&](rlmc::triangle_mesh_collision::Point3 p)
        {
            // Section meshes are already transformed into RL world units by the ReShade bridge.
            // The shared +10 RL-unit render lift is already included; do not transform or lift twice.
            if (!rlmc::triangle_mesh_collision::IsFinite(p) || std::fabs(p.x) > 1.0e7f ||
                std::fabs(p.y) > 1.0e7f || std::fabs(p.z) > 1.0e7f) return false;
            if (!blockHasBounds)
            {
                bounds.minimum = p; bounds.maximum = p; blockHasBounds = true;
            }
            else
            {
                bounds.minimum.x = (std::min)(bounds.minimum.x, p.x);
                bounds.minimum.y = (std::min)(bounds.minimum.y, p.y);
                bounds.minimum.z = (std::min)(bounds.minimum.z, p.z);
                bounds.maximum.x = (std::max)(bounds.maximum.x, p.x);
                bounds.maximum.y = (std::max)(bounds.maximum.y, p.y);
                bounds.maximum.z = (std::max)(bounds.maximum.z, p.z);
            }
            return true;
        };
        for (std::uint32_t triIndex = 0; triIndex < blockHeader.triangleCount; ++triIndex)
        {
            Triangle wire{};
            std::memcpy(&wire, payload.data() + offset, sizeof(wire));
            offset += sizeof(wire);
            for (float v : wire.xyz) if (!std::isfinite(v) || std::fabs(v) > 1.0e7f) return false;
            rlmc::triangle_mesh_collision::Triangle tri{};
            tri.a = {wire.xyz[0], wire.xyz[1], wire.xyz[2]};
            tri.b = {wire.xyz[3], wire.xyz[4], wire.xyz[5]};
            tri.c = {wire.xyz[6], wire.xyz[7], wire.xyz[8]};
            tri.contactEnabled = (wire.flags & 1u) != 0;
            if (!updateBounds(tri.a) || !updateBounds(tri.b) || !updateBounds(tri.c)) return false;
            block->triangles.push_back(tri);
        }
        if (!blockHasBounds || !rlmc::triangle_mesh_collision::IsValidAabb(bounds)) return false;
        block->bounds = bounds;
        if (block->fireVolume)
        {
            // Fire's rendered cross quads are only a visual proxy. Expand their owner cell to a
            // complete Minecraft voxel volume and disable triangle contact so fire cannot become solid.
            const float scale = kMinecraftCollisionScale;
            const float floorZ = (static_cast<float>(block->blockY - header.groundY) * scale) +
                kMinecraftRenderLiftRLUnits;
            const float cellMinX = (static_cast<float>(block->blockX) - 0.5f) * scale;
            const float cellMinY = (static_cast<float>(block->blockZ) - 0.5f) * scale;
            block->bounds.minimum = {cellMinX, cellMinY, floorZ};
            block->bounds.maximum = {cellMinX + scale, cellMinY + scale, floorZ + scale};
            block->closedTriangleMesh = false;
            for (auto& triangle : block->triangles) triangle.contactEnabled = false;
        }
        else if (block->fluidVolume)
        {
            // Fluid triangles describe the visible top/sides. Build a liquid *volume* from the
            // owning Minecraft cell down to its block floor; the top comes from vanilla's
            // LiquidBlockRenderer tessellation, so flowing/partial-height fluids remain accurate.
            const float scale = kMinecraftCollisionScale;
            const float floorZ = (static_cast<float>(block->blockY - header.groundY) * scale) +
                kMinecraftRenderLiftRLUnits;
            const float cellMinX = (static_cast<float>(block->blockX) - 0.5f) * scale;
            const float cellMinY = (static_cast<float>(block->blockZ) - 0.5f) * scale;
            const float surfaceZ = (std::max)(floorZ + 1.0f,
                (std::min)(bounds.maximum.z, floorZ + scale));
            block->bounds.minimum = {cellMinX, cellMinY, floorZ};
            block->bounds.maximum = {cellMinX + scale, cellMinY + scale, surfaceZ};
            block->closedTriangleMesh = false;
            for (auto& triangle : block->triangles) triangle.contactEnabled = false;
        }
        else
        {
            block->closedTriangleMesh = rlmc::triangle_mesh_collision::IsClosedTriangleMesh(
                block->triangles.data(), block->triangles.size());
        }
        if (!sectionHasBounds)
        {
            section.bounds = block->bounds;
            sectionHasBounds = true;
        }
        else
        {
            section.bounds.minimum.x = (std::min)(section.bounds.minimum.x, block->bounds.minimum.x);
            section.bounds.minimum.y = (std::min)(section.bounds.minimum.y, block->bounds.minimum.y);
            section.bounds.minimum.z = (std::min)(section.bounds.minimum.z, block->bounds.minimum.z);
            section.bounds.maximum.x = (std::max)(section.bounds.maximum.x, block->bounds.maximum.x);
            section.bounds.maximum.y = (std::max)(section.bounds.maximum.y, block->bounds.maximum.y);
            section.bounds.maximum.z = (std::max)(section.bounds.maximum.z, block->bounds.maximum.z);
        }
        section.blocks.push_back(std::move(block));
    }
    if (offset != payload.size() || !sectionHasBounds ||
        !rlmc::triangle_mesh_collision::IsValidAabb(section.bounds)) return false;

    {
        std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
        if (header.worldGeneration < minecraftCollisionWorldGeneration_) return true;
        if (header.worldGeneration > minecraftCollisionWorldGeneration_)
        {
            minecraftCollisionSections_.clear();
            minecraftCollisionLivingEntities_.clear();
            minecraftBlockRemainingHitPoints_.clear();
            minecraftPendingBrokenBlocksUntilMs_.clear();
            minecraftCollisionWorldGeneration_ = header.worldGeneration;
            minecraftCollisionResetEpoch_.fetch_add(1, std::memory_order_acq_rel);
        }
        auto found = minecraftCollisionSections_.find(key);
        if (found != minecraftCollisionSections_.end() && header.sequence < found->second.sequence) return true;
        minecraftCollisionSections_[key] = std::move(section);
    }
    return true;
}

void RLMCViewProbe::ClearMinecraftCollisionWorld(const std::string& reason)
{
    std::size_t oldSectionCount = 0;
    {
        std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
        oldSectionCount = minecraftCollisionSections_.size();
        minecraftCollisionSections_.clear();
        minecraftCollisionLivingEntities_.clear();
        minecraftBlockRemainingHitPoints_.clear();
        minecraftPendingBrokenBlocksUntilMs_.clear();
    }
    minecraftCollisionResetEpoch_.fetch_add(1, std::memory_order_acq_rel);
    WriteRLMCViewProbeDiagnostic("[RLCX] collision mesh cache cleared: reason=" + reason + ", oldSections=" + std::to_string(oldSectionCount) + ".");
}

std::vector<std::shared_ptr<const RLMCViewProbe::MinecraftCollisionBlock>>
RLMCViewProbe::QueryMinecraftCollisionBlocks(rlmc::triangle_mesh_collision::Point3 from,
                                              rlmc::triangle_mesh_collision::Point3 to,
                                              rlmc::triangle_mesh_collision::Point3 margin)
{
    using namespace rlmc::triangle_mesh_collision;
    std::vector<std::shared_ptr<const MinecraftCollisionBlock>> result;
    result.reserve(64);
    if (!IsFinite(from) || !IsFinite(to) || !IsFinite(margin) ||
        margin.x < 0.0f || margin.y < 0.0f || margin.z < 0.0f) return result;
    std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
    const std::uint64_t nowMs = UnixTimeMillisNow();
    for (auto it = minecraftPendingBrokenBlocksUntilMs_.begin(); it != minecraftPendingBrokenBlocksUntilMs_.end(); ) {
        if (it->second <= nowMs) it = minecraftPendingBrokenBlocksUntilMs_.erase(it);
        else ++it;
    }
    for (const auto& item : minecraftCollisionSections_)
    {
        const MinecraftCollisionSection& section = item.second;
        if (section.worldGeneration != minecraftCollisionWorldGeneration_ ||
            !SegmentBoundsMayIntersect(from, to, section.bounds, margin)) continue;
        for (const auto& block : section.blocks) {
            if (!block || !SegmentBoundsMayIntersect(from, to, block->bounds, margin)) continue;
            const MinecraftBlockKey key = std::make_tuple(block->blockX, block->blockY, block->blockZ, block->blockStateId);
            auto pending = minecraftPendingBrokenBlocksUntilMs_.find(key);
            if (pending != minecraftPendingBrokenBlocksUntilMs_.end() && pending->second > nowMs) continue;
            result.push_back(block);
        }
    }
    return result;
}

std::vector<std::shared_ptr<const RLMCViewProbe::MinecraftCollisionBlock>>
RLMCViewProbe::QueryMinecraftLivingEntityProxies(rlmc::triangle_mesh_collision::Point3 from, rlmc::triangle_mesh_collision::Point3 to, rlmc::triangle_mesh_collision::Point3 margin)
{
    using namespace rlmc::triangle_mesh_collision;
    std::vector<std::shared_ptr<const MinecraftCollisionBlock>> result;
    if (!IsFinite(from) || !IsFinite(to) || !IsFinite(margin) ||
        margin.x < 0.0f || margin.y < 0.0f || margin.z < 0.0f) return result;
    std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
    for (const auto& item : minecraftCollisionLivingEntities_)
        if (item.second && SegmentBoundsMayIntersect(from, to, item.second->bounds, margin)) result.push_back(item.second);
    return result;
}

void RLMCViewProbe::EnableMinecraftCollision(bool setRequested)
{
    const auto balance = BalanceSnapshot();
    if (setRequested) minecraftCollisionRequested_.store(true, std::memory_order_release);
    if (minecraftCollisionRequested_.load(std::memory_order_acquire)) EnsureTickLoop();
    if (!minecraftCollisionServerRunning_.load(std::memory_order_acquire) ||
        !minecraftCollisionClientConnected_.load(std::memory_order_acquire))
    {
        cvarManager->log("[RLMC C0.8.0] ReShade-to-physics geometry bridge is not connected. Ensure ReShade add-on and RLMCViewProbe are loaded.");
        WriteRLMCViewProbeDiagnostic("[RLCX] enable rejected: sender is not connected.");
        return;
    }
    std::size_t sectionCount = 0;
    std::size_t blockCount = 0;
    std::size_t triangleCount = 0;
    std::size_t closedMeshCount = 0;
    std::size_t openMeshCount = 0;
    std::size_t livingEntityProxyCount = 0;
    {
        std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
        sectionCount = minecraftCollisionSections_.size();
        livingEntityProxyCount = minecraftCollisionLivingEntities_.size();
        for (const auto& entry : minecraftCollisionSections_)
        {
            blockCount += entry.second.blocks.size();
            for (const auto& block : entry.second.blocks)
            {
                triangleCount += block->triangles.size();
                if (block->closedTriangleMesh) ++closedMeshCount; else ++openMeshCount;
            }
        }
    }
    const bool hasBlockGeometry = blockCount > 0 && triangleCount > 0;
    if (!hasBlockGeometry && livingEntityProxyCount == 0)
    {
        cvarManager->log("[RLMC C0.8.1.3] No terrain collision triangles or living-entity AABB proxies have arrived from ReShade yet. Keep Minecraft in the arena and check rlmc_collision_minecraft_status after the capture streams connect.");
        return;
    }
    if (!hasBlockGeometry)
        WriteRLMCViewProbeDiagnostic("[RLCX] enabling contact diagnostics with zero terrain triangles because living-entity AABB proxies are available.");
    havePreviousMinecraftBallPosition_ = false;
    previousMinecraftBallBlockContacts_.clear();
    minecraftCarCollisionHistory_.clear();
    minecraftCollisionAuthorityWarningLogged_ = false;
    minecraftCollisionBallTicks_ = minecraftCollisionCarTicks_ = 0;
    minecraftCollisionBallContacts_ = minecraftCollisionCarContacts_ = minecraftCollisionDepenetrations_ = 0;
    minecraftCollisionWaterEntries_ = minecraftCollisionLavaEntries_ = 0;
    minecraftCollisionBallWaterEntries_ = minecraftCollisionBallLavaEntries_ = minecraftCollisionLivingEntityContacts_ = 0;
    minecraftCollisionLivingEntityCandidates_ = 0;
    minecraftCollisionBlockDamageHits_ = minecraftCollisionBlockBreaks_ = 0;
    lastMinecraftBallLiquidType_ = 0;
    lastMinecraftCollisionBallPhysicsFrame_ = lastMinecraftCollisionCarPhysicsFrame_ = -1;
    lastMinecraftCollisionResetEpoch_ = minecraftCollisionResetEpoch_.load(std::memory_order_acquire);
    minecraftCollisionSuspendedForGoal_ = false;
    minecraftCollisionEnabled_.store(true, std::memory_order_release);
    EnsureTickLoop(); // detects field/menu transitions even if SetVehicleInput stops firing after leaving a match
    std::ostringstream out;
    out << "[RLMC C0.8.0] shared-RLMV/RLME-cache collision ON (block contacts are resolved by host; mob contacts are detection/log only; ball host-authoritative)."
        << " sections=" << sectionCount << ", collisionBlocks=" << blockCount << ", triangles=" << triangleCount
        << ", closedMeshes=" << closedMeshCount << ", openMeshes=" << openMeshCount
        << ", scale=" << kMinecraftCollisionScale << " RL-units/block, ballRadius=" << kMinecraftBallRadiusRLUnits
        << ", ballRestitution=" << kMinecraftBallRestitution
        << ", waterHorizontalDrag=" << balance.waterDamping
        << ", lavaHorizontalDrag=" << balance.lavaDamping
        << ", carWaterMinimumHorizontalSpeed=" << balance.carWaterMinSpeed
        << ", carLavaMinimumHorizontalSpeed=" << balance.carLavaMinSpeed
        << ", ballWaterMinimumHorizontalSpeed=" << balance.ballWaterMinSpeed
        << ", ballLavaMinimumHorizontalSpeed=" << balance.ballLavaMinSpeed
        << ", livingEntityProxies=" << livingEntityProxyCount
        << ", livingEntityCandidatesLastTick=" << minecraftCollisionLivingEntityCandidates_
        << ", livingEntityContacts=" << minecraftCollisionLivingEntityContacts_
        << ", blockDamageHits=" << minecraftCollisionBlockDamageHits_
        << ", blockBreaks=" << minecraftCollisionBlockBreaks_
        << ", carBreakableResponse=hardness-HP-speed-scaled."
        << " Use rlmc_collision_minecraft_off to disable both bodies.";
    cvarManager->log(out.str());
    WriteRLMCViewProbeDiagnostic(out.str());
}

void RLMCViewProbe::DisableMinecraftCollision(const std::string& reason, bool report, bool clearRequest)
{
    if (clearRequest) minecraftCollisionRequested_.store(false, std::memory_order_release);
    minecraftCollisionSuspendedForGoal_ = false;
    const bool wasEnabled = minecraftCollisionEnabled_.exchange(false, std::memory_order_acq_rel);
    havePreviousMinecraftBallPosition_ = false;
    lastMinecraftBallLiquidType_ = 0;
    minecraftCarCollisionHistory_.clear();
    lastMinecraftCollisionBallPhysicsFrame_ = -1;
    lastMinecraftCollisionCarPhysicsFrame_ = -1;
    if (!wasEnabled && !report) return;
    const std::string message = "[RLMC C0.8.0] Minecraft mesh collision OFF; reason=" + reason + ".";
    WriteRLMCViewProbeDiagnostic(message);
    if (report && cvarManager) cvarManager->log(message);
}

bool RLMCViewProbe::ReloadBalanceConfig()
{
    if (!gameWrapper || !cvarManager) return false;
    const auto path = gameWrapper->GetBakkesModPath() / "data" / "rlmc-balance.ini";
    std::string error;
    if (LoadBalanceSettings(path, error))
    {
        WriteRLMCViewProbeDiagnostic("[RLMC-balance] loaded " + path.string() + ".");
        cvarManager->log("[RLMC] Gameplay balance loaded from " + path.string() + ". Use rlmc_balance_status to print active values.");
        return true;
    }
    WriteRLMCViewProbeDiagnostic("[RLMC-balance] failed to load " + path.string() + ": " + error + ".");
    cvarManager->log("[RLMC] Could not load gameplay settings: " + error + ". Defaults remain active.");
    return false;
}

void RLMCViewProbe::LogBalanceConfigStatus()
{
    const auto balance = BalanceSnapshot();
    std::filesystem::path path;
    {
        std::lock_guard<std::mutex> lock(gBalanceMutex);
        path = gBalanceConfigPath;
    }
    std::ostringstream out;
    out << "[RLMC-balance] config=" << path.string()
        << ", vehicleDamageScale=" << balance.vehicleDamageScale
        << ", vehicleDamageMaxPerHit=" << balance.vehicleDamageMaxPerHit
        << ", waterDamping=" << balance.waterDamping << ", lavaDamping=" << balance.lavaDamping
        << ", carWaterMin/Max=" << balance.carWaterMinSpeed << "/" << balance.carWaterMaxSpeed
        << ", carLavaMin/Max=" << balance.carLavaMinSpeed << "/" << balance.carLavaMaxSpeed
        << ", ballWaterMin/Max=" << balance.ballWaterMinSpeed << "/" << balance.ballWaterMaxSpeed
        << ", ballLavaMin/Max=" << balance.ballLavaMinSpeed << "/" << balance.ballLavaMaxSpeed
        << ", mobDamagePerSpeed/Max=" << balance.mobImpactDamagePerSpeed << "/" << balance.mobImpactDamageMax
        << ", meleeCarKB=" << balance.meleeCarKnockbackBase << "/" << balance.meleeCarKnockbackPerLevel << "/" << balance.meleeCarKnockbackMax
        << ", meleeBallKB=" << balance.meleeBallKnockbackBase << "/" << balance.meleeBallKnockbackPerDamage << "/" << balance.meleeBallKnockbackPerLevel << "/" << balance.meleeBallKnockbackMax
        << ", arrowBallKB=" << balance.arrowBallKnockbackBase << "/" << balance.arrowBallKnockbackPerDamage << "/" << balance.arrowBallKnockbackMax
        << ", arrowCarKB=" << balance.arrowCarKnockbackBase << "/" << balance.arrowCarKnockbackPerDamage << "/" << balance.arrowCarKnockbackMax
        << ", kickoffLockTicks=" << balance.kickoffLockTicks << ".";
    cvarManager->log(out.str());
}

void RLMCViewProbe::LogMinecraftCollisionStatus()
{
    const auto balance = BalanceSnapshot();
    std::size_t sectionCount = 0;
    std::size_t blockCount = 0;
    std::size_t triangleCount = 0;
    std::size_t closedMeshCount = 0;
    std::size_t openMeshCount = 0;
    std::size_t livingEntityProxyCount = 0;
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
        sectionCount = minecraftCollisionSections_.size();
        generation = minecraftCollisionWorldGeneration_;
        livingEntityProxyCount = minecraftCollisionLivingEntities_.size();
        for (const auto& entry : minecraftCollisionSections_)
        {
            blockCount += entry.second.blocks.size();
            for (const auto& block : entry.second.blocks)
            {
                triangleCount += block->triangles.size();
                if (block->closedTriangleMesh) ++closedMeshCount; else ++openMeshCount;
            }
        }
    }
    std::ostringstream out;
    out << "[RLMC C0.8.1.3] minecraftCollision=" << (minecraftCollisionEnabled_.load(std::memory_order_acquire) ? "ON" : "OFF")
        << ", requested=" << (minecraftCollisionRequested_.load(std::memory_order_acquire) ? "ON" : "OFF")
        << ", mode=server-authoritative-blocks-contact-only-mobs, stream=" << (minecraftCollisionClientConnected_.load(std::memory_order_acquire) ? "connected" : "disconnected")
        << ", listener=" << (minecraftCollisionServerRunning_.load(std::memory_order_acquire) ? "ready" : "not-ready")
        << ", protocol=RLCX-v5, transport=shared-memory"
        << ", worldGeneration=" << generation << ", sections=" << sectionCount << ", collisionBlocks=" << blockCount
        << ", triangles=" << triangleCount
        << ", closedMeshes=" << closedMeshCount << ", openMeshes=" << openMeshCount
        << ", rxPackets=" << minecraftCollisionReceivedPackets_.load(std::memory_order_relaxed)
        << ", rejectedPackets=" << minecraftCollisionRejectedPackets_.load(std::memory_order_relaxed)
        << ", physicsTicksBall=" << minecraftCollisionBallTicks_ << ", physicsTicksCar=" << minecraftCollisionCarTicks_
        << ", ballContacts=" << minecraftCollisionBallContacts_ << ", carContacts=" << minecraftCollisionCarContacts_
        << ", waterEntries=" << minecraftCollisionWaterEntries_ << ", lavaEntries=" << minecraftCollisionLavaEntries_
        << ", depenetrations=" << minecraftCollisionDepenetrations_
        << ", ballPhysicsFrame=" << lastMinecraftCollisionBallPhysicsFrame_
        << ", carPhysicsFrame=" << lastMinecraftCollisionCarPhysicsFrame_
        << ", livingEntityProxies=" << livingEntityProxyCount
        << ", livingEntityCandidatesLastTick=" << minecraftCollisionLivingEntityCandidates_
        << ", livingEntityContacts=" << minecraftCollisionLivingEntityContacts_
        << ", explosionsReceived=" << minecraftExplosionEventsReceived_.load(std::memory_order_relaxed)
        << ", explosionCarImpulses=" << minecraftExplosionCarImpulses_.load(std::memory_order_relaxed)
        << ", explosionBallImpulses=" << minecraftExplosionBallImpulses_.load(std::memory_order_relaxed)
        << ", steveAttackEvents=" << minecraftSteveAttackEventsReceived_.load(std::memory_order_relaxed)
        << ", steveAttackHits=" << minecraftSteveAttackHits_.load(std::memory_order_relaxed)
        << ", arrowSegmentsReceived=" << minecraftArrowSegmentsReceived_.load(std::memory_order_relaxed)
        << ", arrowHits=" << minecraftArrowHits_.load(std::memory_order_relaxed)
        << ", activeMode=block-response-host-only+mobs-contact-only+steve-combat+car-hp, mobPhysicsWrites=disabled, ballAuthority=host/server-only"
        << ", source=existing RLMV + RLME mesh caches, scale=" << kMinecraftCollisionScale << ", renderLift=+10 RL units already included in collision coordinates"
        << ", waterDrag=" << balance.waterDamping << ", lavaDrag=" << balance.lavaDamping
        << ", carWaterSpeedMinMax=" << balance.carWaterMinSpeed << "/" << balance.carWaterMaxSpeed
        << ", carLavaSpeedMinMax=" << balance.carLavaMinSpeed << "/" << balance.carLavaMaxSpeed
        << ", vehicleDamageScale=" << balance.vehicleDamageScale << ", maxDamagePerHit=" << balance.vehicleDamageMaxPerHit << ".";
    cvarManager->log(out.str());
}

void RLMCViewProbe::TickMinecraftCollision(GameWrapper* gw, CarWrapper carForTick)
{
    if (!minecraftCollisionEnabled_.load(std::memory_order_acquire) || !gw || carForTick.IsNull()) return;
    CarWrapper localCar = gw->GetLocalCar();
    if (localCar.IsNull())
    {
        havePreviousMinecraftBallPosition_ = false;
        previousMinecraftBallBlockContacts_.clear();
        minecraftCarCollisionHistory_.clear();
        return; // goals/replays temporarily remove the car; do not clear user intent.
    }
    const bool isLocalCar = carForTick.memory_address == localCar.memory_address;
    const std::uint64_t resetEpoch = minecraftCollisionResetEpoch_.load(std::memory_order_acquire);
    if (resetEpoch != lastMinecraftCollisionResetEpoch_)
    {
        havePreviousMinecraftBallPosition_ = false;
        previousMinecraftBallBlockContacts_.clear();
        lastMinecraftBallLiquidType_ = 0;
        minecraftCarCollisionHistory_.clear();
        lastMinecraftCollisionResetEpoch_ = resetEpoch;
    }
    if (!minecraftCollisionClientConnected_.load(std::memory_order_acquire))
    {
        minecraftCollisionEnabled_.store(false, std::memory_order_release); // requested flag survives; Tick re-arms after fresh geometry.
        havePreviousMinecraftBallPosition_ = false;
        previousMinecraftBallBlockContacts_.clear();
        minecraftCarCollisionHistory_.clear();
        return;
    }

    ServerWrapper server = gw->GetGameEventAsServer();
    const bool hasBallAuthority = !server.IsNull() && server.HasAuthority();
    if (!server.IsNull())
    {
        auto roleCars = server.GetCars();
        for (int i = 0; i < roleCars.Count(); ++i)
            ApplySteveRoleOverride(roleCars.Get(i), hasBallAuthority);
    }
    else
        ApplySteveRoleOverride(localCar, false);
    // In offline training/freeplay, game mode is local even if a build does not expose a
    // server wrapper. In a LAN client, however, HasAuthority=false and neither transform nor
    // velocity may be written locally: Rocket League will overwrite those writes from the host.
    const bool localSandboxAuthority = gw->IsInFreeplay() || gw->IsInCustomTraining();
    const bool mayApplyCarResponse = hasBallAuthority || localSandboxAuthority;
    if (!hasBallAuthority)
    {
        havePreviousMinecraftBallPosition_ = false;
        if (!mayApplyCarResponse && !minecraftCollisionAuthorityWarningLogged_)
        {
            minecraftCollisionAuthorityWarningLogged_ = true;
            WriteRLMCViewProbeDiagnostic(server.IsNull()
                ? "[RLCX] RL server wrapper null; ball response is skipped. Client block contacts are prediction-only; mob contacts are detection-only on every peer."
                : "[RLCX] ServerWrapper.HasAuthority is false; client does not apply authoritative block responses. Mob contacts are detected/logged only and never write physics.");
            if (cvarManager) cvarManager->log("[RLMC C0.8.0] Client-side block response is prediction-only; mob contact detection/logging does not alter physics.");
        }
        else if (mayApplyCarResponse)
            minecraftCollisionAuthorityWarningLogged_ = false;
    }
    else
    {
        minecraftCollisionAuthorityWarningLogged_ = false;
        // Ball response is run exactly once per host physics tick, on the local car's callback.
        if (isLocalCar)
        {
            BallWrapper ball = server.GetBall();
            if (!ball.IsNull()) TickMinecraftBallCollision(gw, localCar, ball);
        }
    }

    // On the authority (host/freeplay), resolve the caller's car. On a remote client, run only
    // local diagnostics/prediction without any authoritative transform or velocity mutation.
    if (hasBallAuthority || localSandboxAuthority || isLocalCar)
    {
        auto& history = minecraftCarCollisionHistory_[static_cast<std::uintptr_t>(carForTick.memory_address)];
        TickMinecraftCarCollision(gw, carForTick, history, mayApplyCarResponse, isLocalCar && !mayApplyCarResponse);
    }
}

RLMCViewProbe::MinecraftBlockDamageResult RLMCViewProbe::ApplyMinecraftBlockImpactDamage(
    const std::shared_ptr<const MinecraftCollisionBlock>& block, float speed, float multiplier)
{
    MinecraftBlockDamageResult result{};
    if (!block || block->fluidVolume || block->fireVolume || !rlmc::block_damage::IsBreakable(block->destroySpeed) ||
        !std::isfinite(speed) || speed <= 0.0f) return result;

    result.damage = rlmc::block_damage::DamageForSpeed(speed, multiplier);
    if (result.damage <= 0.0f) return result;
    const MinecraftBlockKey key = std::make_tuple(block->blockX, block->blockY, block->blockZ, block->blockStateId);
    {
        std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
        auto hp = minecraftBlockRemainingHitPoints_.find(key);
        if (hp == minecraftBlockRemainingHitPoints_.end())
            hp = minecraftBlockRemainingHitPoints_.emplace(key,
                rlmc::block_damage::InitialHitPoints(block->destroySpeed)).first;
        result.hpBefore = hp->second;
        result.hpRemaining = rlmc::block_damage::RemainingHitPoints(result.hpBefore, result.damage);
        result.applied = true;
        if (result.hpRemaining <= 0.0f)
        {
            minecraftBlockRemainingHitPoints_.erase(hp);
            minecraftPendingBrokenBlocksUntilMs_[key] = UnixTimeMillisNow() + 1800u;
            result.destroyed = true;
            result.hpRemaining = 0.0f;
            ++minecraftCollisionBlockBreaks_;
        }
        else
        {
            hp->second = result.hpRemaining;
        }
        ++minecraftCollisionBlockDamageHits_;
    }
    if (result.destroyed)
        RequestMinecraftBlockBreakAsync(block->blockX, block->blockY, block->blockZ, block->blockStateId);
    return result;
}

void RLMCViewProbe::TickMinecraftBallCollision(GameWrapper* gw, CarWrapper localCar, BallWrapper ball)
{
    using namespace rlmc::triangle_mesh_collision;
    if (!minecraftCollisionEnabled_.load(std::memory_order_acquire) || !gw || ball.IsNull()) return;
    const auto balance = BalanceSnapshot();
    const Vector liveLocation = ball.GetLocation();
    const Point3 current{liveLocation.X, liveLocation.Y, liveLocation.Z};
    if (!IsFinite(current)) { havePreviousMinecraftBallPosition_ = false; return; }
    ++minecraftCollisionBallTicks_;
    lastMinecraftCollisionBallPhysicsFrame_ = localCar.IsNull() ? -1 : localCar.GetPhysicsFrame();
    if (!havePreviousMinecraftBallPosition_)
    {
        previousMinecraftBallPosition_ = current;
        havePreviousMinecraftBallPosition_ = true;
        return;
    }

    const Vector liveVelocity = ball.GetVelocity();
    const Point3 originalVelocity{liveVelocity.X, liveVelocity.Y, liveVelocity.Z};
    Point3 velocity = originalVelocity;
    const Point3 previous = previousMinecraftBallPosition_;
    auto candidates = QueryMinecraftCollisionBlocks(previous, current,
        {kMinecraftBallRadiusRLUnits, kMinecraftBallRadiusRLUnits, kMinecraftBallRadiusRLUnits});
    bool overlappingWater = false;
    bool overlappingLava = false;
    for (const auto& block : candidates)
    {
        if (!block->fluidVolume) continue;
        bool intersectsFluid = DistanceSquaredToAabb(current, block->bounds) <=
            kMinecraftBallRadiusRLUnits * kMinecraftBallRadiusRLUnits;
        if (!intersectsFluid)
        {
            SweepHit fluidCrossing{};
            intersectsFluid = SweepSphereAgainstAabb(previous, current, block->bounds,
                kMinecraftBallRadiusRLUnits, fluidCrossing);
        }
        if (!intersectsFluid) continue;
        if (block->lavaVolume) overlappingLava = true;
        else overlappingWater = true;
    }
    const std::uint8_t liquidType = overlappingLava ? 2u : (overlappingWater ? 1u : 0u);
    float liquidDamping = 1.0f;
    float liquidMinimumHorizontalSpeed = 0.0f;
    if (liquidType == 1u)
    {
        liquidDamping = balance.waterDamping;
        liquidMinimumHorizontalSpeed = balance.ballWaterMinSpeed;
    }
    else if (liquidType == 2u)
    {
        liquidDamping = balance.lavaDamping;
        liquidMinimumHorizontalSpeed = balance.ballLavaMinSpeed;
    }
    if (liquidType != 0u)
    {
        velocity = DampHorizontalVelocityAboveThreshold(velocity, liquidDamping, liquidMinimumHorizontalSpeed);
        velocity = ClampHorizontalSpeed(velocity, liquidType == 1u ? balance.ballWaterMaxSpeed : balance.ballLavaMaxSpeed);
        if (lastMinecraftBallLiquidType_ != liquidType)
        {
            if (liquidType == 1u) ++minecraftCollisionBallWaterEntries_;
            else ++minecraftCollisionBallLavaEntries_;
            std::ostringstream fluidLog;
            fluidLog << "[RLCX-ball] fluid=" << (liquidType == 2u ? "lava" : "water")
                << ", drag=" << liquidDamping << ", minimumHorizontalSpeed=" << liquidMinimumHorizontalSpeed
                << ", velocityBefore=(" << originalVelocity.x << "," << originalVelocity.y << "," << originalVelocity.z << ")"
                << ", velocityAfter=(" << velocity.x << "," << velocity.y << "," << velocity.z << ")"
                << ", response=server-authoritative-horizontal-drag.";
            WriteRLMCViewProbeDiagnostic(fluidLog.str());
        }
    }
    lastMinecraftBallLiquidType_ = liquidType;
    bool foundSweep = false;
    SweepHit earliestHit{};
    std::shared_ptr<const MinecraftCollisionBlock> hitBlock;
    for (const auto& block : candidates)
    {
        if (block->fluidVolume || block->fireVolume) continue; // fluids are volumes and fire is a non-solid hazard.
        SweepHit candidate{};
        if (!SweepSphereAgainstTriangleMesh(previous, current, block->triangles.data(), block->triangles.size(),
                                            block->bounds, kMinecraftBallRadiusRLUnits, candidate, block->closedTriangleMesh)) continue;
        if (!foundSweep || candidate.time < earliestHit.time)
        {
            foundSweep = true;
            earliestHit = candidate;
            hitBlock = block;
        }
    }
    if (foundSweep && hitBlock && Dot(velocity, earliestHit.normal) < 0.0f)
    {
        Point3 resolvedVelocity{};
        bool bounced = false;
        // Zero threshold means even a low-speed incoming impact is reflected. Breaking the
        // Minecraft block never disables this bounce for the impact already being resolved.
        const float restitution = hitBlock->slimeBlock ? kMinecraftSlimeBallRestitution : kMinecraftBallRestitution;
        if (ResolveVelocityAgainstNormal(velocity, earliestHit.normal, restitution,
                                         0.0f, resolvedVelocity, bounced))
        {
            const MinecraftBlockKey key = std::make_tuple(hitBlock->blockX, hitBlock->blockY,
                hitBlock->blockZ, hitBlock->blockStateId);
            const bool newImpact = previousMinecraftBallBlockContacts_.find(key) == previousMinecraftBallBlockContacts_.end();
            MinecraftBlockDamageResult damage{};
            const float impactSpeed = std::sqrt((std::max)(0.0f, LengthSquared(velocity)));
            if (newImpact && hitBlock->destroySpeed >= 0.0f)
                damage = ApplyMinecraftBlockImpactDamage(hitBlock, impactSpeed, rlmc::block_damage::kBallDamageMultiplier);

            const Point3 corrected = Add(earliestHit.center, Multiply(earliestHit.normal, kMinecraftCollisionSeparationEpsilon));
            ball.SetLocation(Vector{corrected.x, corrected.y, corrected.z});
            ball.SetVelocity(Vector{resolvedVelocity.x, resolvedVelocity.y, resolvedVelocity.z});
            previousMinecraftBallPosition_ = corrected;
            previousMinecraftBallBlockContacts_.clear();
            previousMinecraftBallBlockContacts_.insert(key);
            ++minecraftCollisionBallContacts_;
            ++minecraftCollisionDepenetrations_;
            std::ostringstream log;
            log << "[RLCX-ball] contact=" << minecraftCollisionBallContacts_
                << ", block=(" << hitBlock->blockX << "," << hitBlock->blockY << "," << hitBlock->blockZ << ")"
                << ", stateId=" << hitBlock->blockStateId << ", slimeBlock=" << (hitBlock->slimeBlock ? 1 : 0)
                << ", restitution=" << restitution << ", triangles=" << hitBlock->triangles.size()
                << ", speed=" << impactSpeed << ", damageMultiplier=" << rlmc::block_damage::kBallDamageMultiplier
                << ", hitDamage=" << damage.damage << ", hpBefore=" << damage.hpBefore
                << ", hpRemaining=" << damage.hpRemaining << ", blockBreakRequested=" << (damage.destroyed ? 1 : 0)
                << ", time=" << earliestHit.time
                << ", normal=(" << earliestHit.normal.x << "," << earliestHit.normal.y << "," << earliestHit.normal.z << ")"
                << ", response=" << (bounced ? "bounce" : "remove-inward-normal")
                << ", velocityBefore=(" << velocity.x << "," << velocity.y << "," << velocity.z << ")"
                << ", velocityAfter=(" << resolvedVelocity.x << "," << resolvedVelocity.y << "," << resolvedVelocity.z << ").";
            WriteRLMCViewProbeDiagnostic(log.str());
            return;
        }
    }

    auto overlapCandidates = QueryMinecraftCollisionBlocks(current, current,
        {kMinecraftBallRadiusRLUnits, kMinecraftBallRadiusRLUnits, kMinecraftBallRadiusRLUnits});
    bool foundOverlap = false;
    SweepHit bestOverlap{};
    std::shared_ptr<const MinecraftCollisionBlock> overlapBlock;
    for (const auto& block : overlapCandidates)
    {
        if (block->fluidVolume || block->fireVolume) continue;
        SweepHit candidate{};
        if (!ComputeSphereTriangleMeshOverlap(current, previous, true, block->triangles.data(),
                                              block->triangles.size(), block->bounds,
                                              kMinecraftBallRadiusRLUnits, candidate, block->closedTriangleMesh)) continue;
        if (!foundOverlap || candidate.penetration > bestOverlap.penetration)
        {
            foundOverlap = true;
            bestOverlap = candidate;
            overlapBlock = block;
        }
    }
    if (foundOverlap && overlapBlock)
    {
        Point3 resolvedVelocity{};
        bool bounced = false;
        const float restitution = overlapBlock->slimeBlock ? kMinecraftSlimeBallRestitution : kMinecraftBallRestitution;
        if (ResolveVelocityAgainstNormal(velocity, bestOverlap.normal, restitution,
                                         0.0f, resolvedVelocity, bounced))
        {
            const MinecraftBlockKey key = std::make_tuple(overlapBlock->blockX, overlapBlock->blockY,
                overlapBlock->blockZ, overlapBlock->blockStateId);
            const bool approaching = Dot(velocity, bestOverlap.normal) < 0.0f;
            const bool newImpact = previousMinecraftBallBlockContacts_.find(key) == previousMinecraftBallBlockContacts_.end();
            MinecraftBlockDamageResult damage{};
            const float impactSpeed = std::sqrt((std::max)(0.0f, LengthSquared(velocity)));
            if (approaching && newImpact && overlapBlock->destroySpeed >= 0.0f)
                damage = ApplyMinecraftBlockImpactDamage(overlapBlock, impactSpeed, rlmc::block_damage::kBallDamageMultiplier);
            Point3 corrected = current;
            if (bestOverlap.penetration > 1.0e-3f)
            {
                corrected = Add(current, Multiply(bestOverlap.normal,
                    bestOverlap.penetration + kMinecraftCollisionSeparationEpsilon));
                ball.SetLocation(Vector{corrected.x, corrected.y, corrected.z});
                ++minecraftCollisionDepenetrations_;
            }
            if (LengthSquared(Subtract(resolvedVelocity, velocity)) > 1.0e-4f)
                ball.SetVelocity(Vector{resolvedVelocity.x, resolvedVelocity.y, resolvedVelocity.z});
            previousMinecraftBallPosition_ = corrected;
            if (approaching) {
                previousMinecraftBallBlockContacts_.clear();
                previousMinecraftBallBlockContacts_.insert(key);
            }
            if (bounced) ++minecraftCollisionBallContacts_;
            if (bounced || bestOverlap.penetration > 0.25f)
            {
                std::ostringstream log;
                log << "[RLCX-ball] overlap block=(" << overlapBlock->blockX << "," << overlapBlock->blockY << "," << overlapBlock->blockZ
                    << "), stateId=" << overlapBlock->blockStateId << ", penetration=" << bestOverlap.penetration
                    << ", speed=" << impactSpeed << ", damageMultiplier=" << rlmc::block_damage::kBallDamageMultiplier
                    << ", hitDamage=" << damage.damage << ", hpBefore=" << damage.hpBefore
                    << ", hpRemaining=" << damage.hpRemaining << ", blockBreakRequested=" << (damage.destroyed ? 1 : 0)
                    << ", normal=(" << bestOverlap.normal.x << "," << bestOverlap.normal.y << "," << bestOverlap.normal.z
                    << "), velocityResponse=" << (bounced ? "bounce" : "separate") << ".";
                WriteRLMCViewProbeDiagnostic(log.str());
            }
            return;
        }
    }
    if (LengthSquared(Subtract(velocity, originalVelocity)) > 1.0e-4f)
        ball.SetVelocity(Vector{velocity.x, velocity.y, velocity.z});
    previousMinecraftBallBlockContacts_.clear();
    previousMinecraftBallPosition_ = current;
}

void RLMCViewProbe::TickMinecraftCarCollision(GameWrapper* gw, CarWrapper car, MinecraftCarCollisionHistory& history, bool applyResponse, bool predictLocalHealthDamage)
{
    (void)predictLocalHealthDamage; // retained for call-site compatibility; HP prediction is now disabled on clients.

    using namespace rlmc::triangle_mesh_collision;
    if (!minecraftCollisionEnabled_.load(std::memory_order_acquire) || !gw || car.IsNull()) return;
    const auto balance = BalanceSnapshot();
    const Vector liveLocation = car.GetLocation();
    const Point3 current{liveLocation.X, liveLocation.Y, liveLocation.Z};
    if (!IsFinite(current)) { history.initialized = false; return; }
    const Rotator rotation = car.GetRotation();
    const std::int32_t currentPitch = rotation.Pitch;
    const std::int32_t currentYaw = rotation.Yaw;
    const std::int32_t currentRoll = rotation.Roll;
    Point3 axes[3]{};
    if (!AxesFromRotatorRadians(static_cast<float>(currentPitch) * kRotatorUnitsToRadians,
                                static_cast<float>(currentYaw) * kRotatorUnitsToRadians,
                                static_cast<float>(currentRoll) * kRotatorUnitsToRadians, axes))
    { history.initialized = false; return; }
    ++minecraftCollisionCarTicks_;
    lastMinecraftCollisionCarPhysicsFrame_ = car.GetPhysicsFrame();
    if (!history.initialized)
    {
        history.previousPosition = current;
        history.previousPitch = currentPitch; history.previousYaw = currentYaw; history.previousRoll = currentRoll;
        history.initialized = true;
        return;
    }
    const Vector liveVelocity = car.GetVelocity();
    const Point3 originalVelocity{liveVelocity.X, liveVelocity.Y, liveVelocity.Z};
    Point3 velocity = originalVelocity;
    const Point3 previous = history.previousPosition;
    const std::int32_t pitchDeltaRaw = currentPitch - history.previousPitch;
    const std::int32_t yawDeltaRaw = currentYaw - history.previousYaw;
    const std::int32_t rollDeltaRaw = currentRoll - history.previousRoll;
    auto shortestRotDelta = [](std::int32_t delta) {
        if (delta > 32767) delta -= 65536;
        else if (delta < -32768) delta += 65536;
        return delta;
    };
    const float pitchDelta = static_cast<float>(shortestRotDelta(pitchDeltaRaw));
    const float yawDelta = static_cast<float>(shortestRotDelta(yawDeltaRaw));
    const float rollDelta = static_cast<float>(shortestRotDelta(rollDeltaRaw));
    const Point3 motion = Subtract(current, previous);
    const float travelDistance = std::sqrt(LengthSquared(motion));
    if (!std::isfinite(travelDistance) || travelDistance > 600.0f)
    {
        // Spawn, demolish/respawn or network correction is a discontinuity, not a physical sweep.
        history.previousPosition = current;
        history.previousPitch = currentPitch; history.previousYaw = currentYaw; history.previousRoll = currentRoll;
        history.previousLivingEntityContacts.clear();
        return;
    }
    const float maxRotationUnits = (std::max)({std::fabs(pitchDelta), std::fabs(yawDelta), std::fabs(rollDelta)});
    // Sweep translation in bounded intervals and interpolate orientation between physics samples.
    // Exact linear OBB sweeps remain the primary test; sampled overlap is a conservative fallback
    // for a high-speed corner impact whose orientation changed significantly during the tick.
    const int steps = (std::max)(1, (std::min)(128, (std::max)(
        static_cast<int>(std::ceil(travelDistance / 12.0f)),
        static_cast<int>(std::ceil(maxRotationUnits / 455.0f)))));
    auto positionAt = [&](float t) { return Add(previous, Multiply(motion, t)); };
    auto axesAt = [&](float t, Point3 outAxes[3]) {
        const float p = static_cast<float>(history.previousPitch) + pitchDelta * t;
        const float y = static_cast<float>(history.previousYaw) + yawDelta * t;
        const float r = static_cast<float>(history.previousRoll) + rollDelta * t;
        return AxesFromRotatorRadians(p * kRotatorUnitsToRadians, y * kRotatorUnitsToRadians,
                                      r * kRotatorUnitsToRadians, outAxes);
    };
    // A sphere radius larger than the OBB's half-diagonal is rotation-independent and guarantees
    // the swept broadphase does not discard a corner that rotates into the segment.
    constexpr float kCarSweepBroadphaseRadius = 78.0f;
    const Point3 broadphaseMargin{kCarSweepBroadphaseRadius, kCarSweepBroadphaseRadius, kCarSweepBroadphaseRadius};
    auto candidates = QueryMinecraftCollisionBlocks(previous, current, broadphaseMargin);

    // Mob proxies use an AABB by design. Their RLME generation is independent of RLMV's
    // terrain generation, so ReShade must relay current RLME proxies under the active RLMV
    // generation. Detection is contact-only: never mutate Rocket League car location/velocity.
    const auto livingProxies = QueryMinecraftLivingEntityProxies(previous, current, broadphaseMargin);
    minecraftCollisionLivingEntityCandidates_ = static_cast<std::uint64_t>(livingProxies.size());
    std::map<std::int32_t, SweepHit> livingHitsThisTick;
    for (const auto& proxy : livingProxies)
    {
        // The entity proxy is semantically an AABB; triangle faces are transport/capture data only.
        if (!proxy || !IsValidAabb(proxy->bounds)) continue;
        bool contactFound = false;
        SweepHit firstContact{};
        for (int step = 0; step < steps; ++step)
        {
            const float t0 = static_cast<float>(step) / static_cast<float>(steps);
            const float t1 = static_cast<float>(step + 1) / static_cast<float>(steps);
            const float tm = (t0 + t1) * 0.5f;
            const Point3 segFrom = positionAt(t0);
            const Point3 segTo = positionAt(t1);
            Point3 segAxes[3]{};
            if (!axesAt(tm, segAxes)) continue;

            // Continuous SAT against the proxy's true AABB catches fast crossings between frames.
            SweepHit candidate{};
            if (SweepObbAgainstAabb(segFrom, segTo, segAxes, kMinecraftCarHalfExtents,
                                    proxy->bounds, candidate))
            {
                candidate.time = t0 + candidate.time * (t1 - t0);
                candidate.center = positionAt(candidate.time);
                firstContact = candidate;
                contactFound = true;
                break;
            }

            // Also catch an already-overlapping car and orientation changes within this physics tick.
            Point3 sampleAxes[3]{};
            if (axesAt(t1, sampleAxes))
            {
                OrientedBox sampleBox{};
                sampleBox.center = segTo;
                sampleBox.halfExtents = kMinecraftCarHalfExtents;
                for (int i = 0; i < 3; ++i) sampleBox.axes[i] = sampleAxes[i];
                Point3 overlapNormal{};
                float overlapDepth = 0.0f;
                if (OverlapObbAabb(sampleBox, proxy->bounds, Subtract(segTo, segFrom),
                                   overlapNormal, overlapDepth))
                {
                    firstContact.time = t1;
                    firstContact.center = segTo;
                    firstContact.normal = overlapNormal;
                    firstContact.penetration = overlapDepth;
                    contactFound = true;
                    break;
                }
            }
        }
        if (contactFound) livingHitsThisTick[proxy->blockX] = firstContact;
    }

    // Diagnostic probe distinguishes a missing/incorrectly positioned proxy from a narrow-phase
    // rejection. It inspects the complete live proxy cache even when the broadphase query returns
    // zero candidates, and reports the nearest Minecraft entity AABB in RL-world coordinates.
    const std::uint64_t probeNowMs = UnixTimeMillisNow();
    std::uint64_t lastProbeMs = lastMinecraftLivingEntityDiagnosticMs_.load(std::memory_order_relaxed);
    if (probeNowMs >= lastProbeMs + 2000u &&
        lastMinecraftLivingEntityDiagnosticMs_.compare_exchange_strong(lastProbeMs, probeNowMs, std::memory_order_relaxed))
    {
        std::shared_ptr<const MinecraftCollisionBlock> nearestProxy;
        float nearestDistanceSquared = (std::numeric_limits<float>::max)();
        std::size_t cachedProxyCount = 0;
        {
            std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
            cachedProxyCount = minecraftCollisionLivingEntities_.size();
            for (const auto& item : minecraftCollisionLivingEntities_)
            {
                const auto& proxy = item.second;
                if (!proxy || !IsValidAabb(proxy->bounds)) continue;
                const float distanceSquared = DistanceSquaredToAabb(current, proxy->bounds);
                if (distanceSquared < nearestDistanceSquared)
                {
                    nearestDistanceSquared = distanceSquared;
                    nearestProxy = proxy;
                }
            }
        }
        std::ostringstream probe;
        probe << "[RLCX-car-entity] PROBE car=(" << current.x << "," << current.y << "," << current.z
              << ") velocity=(" << originalVelocity.x << "," << originalVelocity.y << "," << originalVelocity.z
              << ") broadphaseCandidates=" << livingProxies.size() << " narrowphaseHits=" << livingHitsThisTick.size()
              << " cachedProxies=" << cachedProxyCount << " responseAuthority=" << (applyResponse ? "yes" : "no");
        if (nearestProxy)
        {
            const auto closest = ClosestPointOnAabb(current, nearestProxy->bounds);
            probe << " nearestEntityId=" << nearestProxy->blockX
                  << " distanceToAabb=" << std::sqrt((std::max)(0.0f, nearestDistanceSquared))
                  << " closestPoint=(" << closest.x << "," << closest.y << "," << closest.z << ")"
                  << " aabbMin=(" << nearestProxy->bounds.minimum.x << "," << nearestProxy->bounds.minimum.y << "," << nearestProxy->bounds.minimum.z << ")"
                  << " aabbMax=(" << nearestProxy->bounds.maximum.x << "," << nearestProxy->bounds.maximum.y << "," << nearestProxy->bounds.maximum.z << ")";
        }
        else probe << " nearestEntityId=none";
        probe << ".";
        WriteRLMCViewProbeDiagnostic(probe.str());
    }

    std::unordered_set<std::int32_t> activeLivingContacts;
    for (const auto& entry : livingHitsThisTick)
    {
        const std::int32_t entityId = entry.first;
        activeLivingContacts.insert(entityId);
        if (history.previousLivingEntityContacts.find(entityId) != history.previousLivingEntityContacts.end()) continue;
        ++minecraftCollisionLivingEntityContacts_;
        const SweepHit& hit = entry.second;
        const float impactSpeed = std::sqrt(LengthSquared(originalVelocity));
        const float impactDamage = rlmc::minecraft_combat::LivingEntityImpactDamage(impactSpeed, balance.mobImpactDamagePerSpeed, balance.mobImpactDamageMax);
        if (applyResponse && impactDamage > 0.0f)
            RequestMinecraftMobImpactDamageAsync(entityId, impactSpeed);
        std::ostringstream log;
        log << "[RLCX-car-entity] CONTACT entityId=" << entityId
            << ", carOwner=\"" << car.GetOwnerName() << "\""
            << ", time=" << hit.time
            << ", normal=(" << hit.normal.x << "," << hit.normal.y << "," << hit.normal.z << ")"
            << ", penetration=" << hit.penetration
            << ", speed=" << impactSpeed
            << ", estimatedDamage=" << impactDamage
            << ", nearbyProxies=" << livingProxies.size()
            << ", response=" << (applyResponse ? "server-authoritative-mob-damage-requested" : "client-contact-diagnostics-only") << ".";
        // Contact details are useful in both the diagnostic file and BakkesMod console while
        // validating host authority and the Minecraft MOB_HIT delivery path.
        const std::string contactMessage = log.str();
        WriteRLMCViewProbeDiagnostic(contactMessage);
        if (cvarManager) cvarManager->log(contactMessage);
    }
    history.previousLivingEntityContacts = std::move(activeLivingContacts);

    OrientedBox currentFluidBox{};
    currentFluidBox.center = current;
    currentFluidBox.halfExtents = kMinecraftCarHalfExtents;
    for (int axisIndex = 0; axisIndex < 3; ++axisIndex) currentFluidBox.axes[axisIndex] = axes[axisIndex];
    bool overlappingWater = false;
    bool overlappingLava = false;
    bool overlappingFire = false;
    for (const auto& block : candidates)
    {
        if (!block || (!block->fluidVolume && !block->fireVolume)) continue;
        Point3 unusedNormal{};
        float volumeOverlap = 0.0f;
        if (!OverlapObbAabb(currentFluidBox, block->bounds, motion, unusedNormal, volumeOverlap) || volumeOverlap <= 0.5f)
            continue;
        if (block->fireVolume) overlappingFire = true;
        else if (block->lavaVolume) overlappingLava = true;
        else overlappingWater = true;
    }
    bool applyBurnDamage = false;
    bool burnIsLava = false;
    const auto burnNow = Clock::now();
    {
        std::lock_guard<std::mutex> lock(minecraftCarHealthMutex_);
        auto& health = minecraftCarHealth_[car.GetOwnerName()];
        if (overlappingWater)
        {
            // Water immediately extinguishes the RL car and clears any pending burn tick.
            health.burningUntil = Clock::time_point{};
            health.nextBurnDamageAt = Clock::time_point{};
            health.burningFromLava = false;
        }
        else if (overlappingLava || overlappingFire)
        {
            // Contact refreshes a short burn-after-leaving window. No visual flame overlay is drawn;
            // damage ticks at a stable cadence and only the RL authority changes HP/physics.
            health.burningUntil = burnNow + std::chrono::seconds(2);
            health.burningFromLava = overlappingLava;
        }
        if (health.burningUntil != Clock::time_point{} && burnNow < health.burningUntil)
        {
            burnIsLava = health.burningFromLava;
            if (applyResponse &&
                (health.nextBurnDamageAt == Clock::time_point{} || burnNow >= health.nextBurnDamageAt))
            {
                health.nextBurnDamageAt = burnNow + std::chrono::seconds(1);
                applyBurnDamage = true;
            }
        }
        else if (health.burningUntil != Clock::time_point{} && burnNow >= health.burningUntil)
        {
            health.burningUntil = Clock::time_point{};
            health.nextBurnDamageAt = Clock::time_point{};
            health.burningFromLava = false;
        }
    }
    if (applyBurnDamage)
        ApplyMinecraftCarDamage(car, burnIsLava ? 5.0f : 2.5f, applyResponse,
                                burnIsLava ? (applyResponse ? "lava burn" : "lava burn (host-authoritative network HP and Steve-role synchronization)")
                                           : (applyResponse ? "fire burn" : "fire burn (host-authoritative network HP and Steve-role synchronization)"));
    const std::uint8_t liquidType = overlappingLava ? 2u : (overlappingWater ? 1u : 0u);
    float liquidDamping = 1.0f;
    float liquidMinimumHorizontalSpeed = 0.0f;
    if (liquidType == 1u)
    {
        liquidDamping = balance.waterDamping;
        liquidMinimumHorizontalSpeed = balance.carWaterMinSpeed;
    }
    else if (liquidType == 2u)
    {
        liquidDamping = balance.lavaDamping;
        liquidMinimumHorizontalSpeed = balance.carLavaMinSpeed;
    }
    if (liquidType != 0u)
    {
        const Point3 velocityBeforeDrag = velocity;
        velocity = rlmc::triangle_mesh_collision::DampHorizontalVelocityAboveThreshold(
            velocity, liquidDamping, liquidMinimumHorizontalSpeed);
        velocity = ClampHorizontalSpeed(velocity, liquidType == 1u ? balance.carWaterMaxSpeed : balance.carLavaMaxSpeed);
        if (applyResponse && history.lastLiquidType != liquidType)
        {
            if (liquidType == 1u) ++minecraftCollisionWaterEntries_;
            else ++minecraftCollisionLavaEntries_;
        }
        if (history.lastLiquidType != liquidType)
        {
            std::ostringstream fluidLog;
            fluidLog << "[RLCX-car] fluid=" << (liquidType == 2u ? "lava" : "water")
                << ", carOwner=\"" << car.GetOwnerName() << "\", drag=" << liquidDamping
                << ", minimumHorizontalSpeed=" << liquidMinimumHorizontalSpeed
                << ", velocityBefore=(" << velocityBeforeDrag.x << "," << velocityBeforeDrag.y << "," << velocityBeforeDrag.z << ")"
                << ", velocityAfter=(" << velocity.x << "," << velocity.y << "," << velocity.z << ")"
                << ", response=" << (applyResponse ? "server-authoritative-horizontal-drag" : "client-detection-only") << ".";
            WriteRLMCViewProbeDiagnostic(fluidLog.str());
        }
    }
    history.lastLiquidType = liquidType;

    // Shared hit resolver for swept and recovery contacts. Damage is applied once per distinct
    // impact (the key is re-armed after the car separates), while the remaining HP stays keyed by
    // block position + state ID so later hits continue damaging the same Minecraft block.
    auto resolveCarBlockHit = [&](const std::shared_ptr<const MinecraftCollisionBlock>& block,
                                  Point3 contactCenter, Point3 contactNormal, float penetration,
                                  float impactTime, const char* contactKind) -> bool {
        if (!block || block->fluidVolume || block->fireVolume) return false;
        Point3 normal{};
        if (!Normalize(contactNormal, normal)) return false;
        const float normalVelocity = Dot(velocity, normal);
        if (normalVelocity >= 0.0f && penetration <= 0.05f) return false;

        const MinecraftBlockKey key = std::make_tuple(block->blockX, block->blockY, block->blockZ, block->blockStateId);
        const bool newImpact = history.previousBlockContacts.find(key) == history.previousBlockContacts.end();
        const float speed = std::sqrt((std::max)(0.0f, LengthSquared(originalVelocity)));
        float hitDamage = 0.0f;
        float hpBefore = -1.0f;
        float hpAfter = -1.0f;
        bool destroyed = false;
        if (applyResponse && newImpact && rlmc::block_damage::IsBreakable(block->destroySpeed) && speed > 0.0f) {
            const MinecraftBlockDamageResult damage = ApplyMinecraftBlockImpactDamage(
                block, speed, rlmc::block_damage::kCarDamageMultiplier);
            hitDamage = damage.damage;
            hpBefore = damage.hpBefore;
            hpAfter = damage.hpRemaining;
            destroyed = damage.destroyed;
        } else if (rlmc::block_damage::IsBreakable(block->destroySpeed)) {
            std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
            auto hp = minecraftBlockRemainingHitPoints_.find(key);
            hpBefore = hpAfter = hp == minecraftBlockRemainingHitPoints_.end()
                ? rlmc::block_damage::InitialHitPoints(block->destroySpeed) : hp->second;
        }

        if (destroyed) {
            const Point3 slowedVelocity = Multiply(originalVelocity, kMinecraftCarBreakSpeedDamping);
            if (applyResponse) car.SetVelocity(Vector{slowedVelocity.x, slowedVelocity.y, slowedVelocity.z});
            history.previousPosition = current;
            history.previousPitch = currentPitch; history.previousYaw = currentYaw; history.previousRoll = currentRoll;
            history.previousBlockContacts.clear();
            ++minecraftCollisionCarContacts_;
            std::ostringstream log;
            log << "[RLCX-car] block-destroyed carOwner=\"" << car.GetOwnerName() << "\""
                << ", block=(" << block->blockX << "," << block->blockY << "," << block->blockZ << ")"
                << ", stateId=" << block->blockStateId << ", hardness=" << block->destroySpeed
                << ", speed=" << speed << ", hitDamage=" << hitDamage << ", hpBefore=" << hpBefore
                << ", hpRemaining=0, velocityDamping=" << kMinecraftCarBreakSpeedDamping
                << ", contactKind=" << contactKind
                << ", response=" << (applyResponse ? "break-no-bounce-speed-damped" : "client-detection-only")
                << ", request=server-validated-break-queued.";
            WriteRLMCViewProbeDiagnostic(log.str());
            return true;
        }

        Point3 resolvedVelocity = velocity;
        if (normalVelocity < 0.0f)
            resolvedVelocity = Subtract(resolvedVelocity, Multiply(normal, (1.0f + kMinecraftCarImpactRestitution) * normalVelocity));
        resolvedVelocity = Multiply(resolvedVelocity, kMinecraftCarSoftDamping);
        const Point3 corrected = Add(contactCenter, Multiply(normal,
            (std::max)(0.0f, penetration) + kMinecraftCollisionSeparationEpsilon));
        if (applyResponse) {
            car.SetLocation(Vector{corrected.x, corrected.y, corrected.z});
            car.SetVelocity(Vector{resolvedVelocity.x, resolvedVelocity.y, resolvedVelocity.z});
        }
        history.previousPosition = applyResponse ? corrected : current;
        history.previousPitch = currentPitch; history.previousYaw = currentYaw; history.previousRoll = currentRoll;
        history.previousBlockContacts.clear();
        history.previousBlockContacts.insert(key);
        ++minecraftCollisionCarContacts_;
        if (applyResponse) ++minecraftCollisionDepenetrations_;
        std::ostringstream log;
        log << "[RLCX-car] contact=" << minecraftCollisionCarContacts_
            << ", carOwner=\"" << car.GetOwnerName() << "\""
            << ", block=(" << block->blockX << "," << block->blockY << "," << block->blockZ << ")"
            << ", stateId=" << block->blockStateId << ", hardness=" << block->destroySpeed
            << ", speed=" << speed << ", hitDamage=" << hitDamage
            << ", hpBefore=" << hpBefore << ", hpRemaining=" << hpAfter
            << ", triangles=" << block->triangles.size() << ", time=" << impactTime
            << ", penetration=" << penetration
            << ", normal=(" << normal.x << "," << normal.y << "," << normal.z << ")"
            << ", normalDotMotion=" << Dot(motion, normal) << ", normalDotVelocity=" << Dot(velocity, normal)
            << ", previousPosition=(" << previous.x << "," << previous.y << "," << previous.z << ")"
            << ", positionBefore=(" << current.x << "," << current.y << "," << current.z << ")"
            << ", correctionPosition=(" << corrected.x << "," << corrected.y << "," << corrected.z << ")"
            << ", outcome=" << (block->destroySpeed < 0.0f ? "unbreakable-bounce" : (newImpact ? "damaged-bounce" : "repeat-contact-bounce"))
            << ", response=" << (applyResponse ? "server-authoritative-impact" : "client-prediction-only-no-transform-write")
            << ", velocityBefore=(" << velocity.x << "," << velocity.y << "," << velocity.z << ")"
            << ", velocityAfter=(" << (applyResponse ? resolvedVelocity.x : velocity.x) << ","
            << (applyResponse ? resolvedVelocity.y : velocity.y) << ","
            << (applyResponse ? resolvedVelocity.z : velocity.z) << ").";
        WriteRLMCViewProbeDiagnostic(log.str());
        return true;
    };

    bool foundSweep = false;
    SweepHit earliestHit{};
    std::shared_ptr<const MinecraftCollisionBlock> hitBlock;
    for (int step = 0; step < steps; ++step)
    {
        const float t0 = static_cast<float>(step) / static_cast<float>(steps);
        const float t1 = static_cast<float>(step + 1) / static_cast<float>(steps);
        const float tm = (t0 + t1) * 0.5f;
        const Point3 segFrom = positionAt(t0);
        const Point3 segTo = positionAt(t1);
        Point3 segAxes[3]{};
        if (!axesAt(tm, segAxes)) continue;

        for (const auto& block : candidates)
        {
            if (block->fluidVolume || block->fireVolume) continue;
            SweepHit candidate{};
            if (!SweepObbAgainstTriangleMesh(segFrom, segTo, segAxes, kMinecraftCarHalfExtents,
                                             block->triangles.data(), block->triangles.size(), block->bounds, candidate, block->closedTriangleMesh)) continue;
            const float globalTime = t0 + candidate.time * (t1 - t0);
            if (!foundSweep || globalTime < earliestHit.time)
            {
                foundSweep = true;
                earliestHit = candidate;
                earliestHit.time = globalTime;
                earliestHit.center = positionAt(globalTime);
                hitBlock = block;
            }
        }

        // Continuous sweep is authoritative when it finds an earlier time of impact. This sampled
        // overlap fallback closes numerical edge/vertex and rotating-corner gaps at very high speed.
        Point3 sampleAxes[3]{};
        if (!axesAt(t1, sampleAxes)) continue;
        OrientedBox sampleBox{};
        sampleBox.center = segTo;
        sampleBox.halfExtents = kMinecraftCarHalfExtents;
        for (int axisIndex = 0; axisIndex < 3; ++axisIndex) sampleBox.axes[axisIndex] = sampleAxes[axisIndex];
        for (const auto& block : candidates)
        {
            if (block->fluidVolume || block->fireVolume) continue;
            Point3 overlapNormal{};
            float overlapDepth = 0.0f;
            if (!OverlapObbTriangleMesh(sampleBox, Subtract(segTo, segFrom), block->triangles.data(),
                                        block->triangles.size(), block->bounds, overlapNormal, overlapDepth, block->closedTriangleMesh) ||
                overlapDepth <= 0.05f) continue;
            if (!foundSweep || t1 < earliestHit.time ||
                (std::fabs(t1 - earliestHit.time) <= 1.0e-4f && overlapDepth > earliestHit.penetration))
            {
                foundSweep = true;
                earliestHit.time = t1;
                earliestHit.center = segTo;
                earliestHit.normal = overlapNormal;
                earliestHit.penetration = overlapDepth;
                hitBlock = block;
            }
        }
    }
    if (foundSweep && hitBlock && resolveCarBlockHit(hitBlock, earliestHit.center, earliestHit.normal,
            earliestHit.penetration, earliestHit.time, "sweep")) return;

    auto overlapCandidates = QueryMinecraftCollisionBlocks(current, current, broadphaseMargin);
    OrientedBox currentBox{};
    currentBox.center = current;
    currentBox.halfExtents = kMinecraftCarHalfExtents;
    for (int i = 0; i < 3; ++i) currentBox.axes[i] = axes[i];
    bool foundOverlap = false;
    Point3 combinedNormal{};
    float maxPenetration = 0.0f;
    std::shared_ptr<const MinecraftCollisionBlock> overlapBlock;
    for (const auto& block : overlapCandidates)
    {
        if (block->fluidVolume || block->fireVolume) continue;
        Point3 candidateNormal{};
        float candidatePenetration = 0.0f;
        if (!OverlapObbTriangleMesh(currentBox, Subtract(current, previous), block->triangles.data(),
                                    block->triangles.size(), block->bounds, candidateNormal, candidatePenetration,
                                    block->closedTriangleMesh)) continue;
        if (candidatePenetration > maxPenetration + 2.0f)
        {
            foundOverlap = true;
            maxPenetration = candidatePenetration;
            combinedNormal = candidateNormal;
            overlapBlock = block;
        }
        else if (foundOverlap && std::fabs(candidatePenetration - maxPenetration) <= 2.0f)
            combinedNormal = Add(combinedNormal, candidateNormal);
    }
    Point3 overlapNormal{};
    if (foundOverlap && Normalize(combinedNormal, overlapNormal)) {
        if (resolveCarBlockHit(overlapBlock, current, overlapNormal, maxPenetration, 0.0f, "overlap")) return;
    }
    if (applyResponse && liquidType != 0u && LengthSquared(Subtract(velocity, originalVelocity)) > 1.0e-4f)
        car.SetVelocity(Vector{velocity.x, velocity.y, velocity.z});
    history.previousBlockContacts.clear();
    history.previousPosition = current;
    history.previousPitch = currentPitch; history.previousYaw = currentYaw; history.previousRoll = currentRoll;
}

void RLMCViewProbe::CloseGeometryTestPublisher()
{
    {
        std::lock_guard<std::mutex> lock(geometryTestPacketMutex_);
        geometryTestPacket_.enabled = 0u;
        geometryTestPacket_.timestampMs = UnixTimeMillisNow();
        const std::uint64_t nextEvenSequence = (geometryTestSequence_ & 1u) ? geometryTestSequence_ + 1u : geometryTestSequence_ + 2u;
        geometryTestSequence_ = nextEvenSequence;
        geometryTestPacket_.sequence = nextEvenSequence;
    }
    StopGeometryTestTcpServer();
}

bool RLMCViewProbe::IsCVarNull(const std::string& cvarName)
{
    // This wrapper-null check is used by public CameraControl plugin examples.
    struct CastStructOne
    {
        struct CastStructTwo { void* address; };
        CastStructTwo* casttwo;
    };

    CVarWrapper cvar = cvarManager->getCvar(cvarName);
    auto* castone = reinterpret_cast<CastStructOne*>(&cvar);
    return castone->casttwo == nullptr || castone->casttwo->address == nullptr;
}

bool RLMCViewProbe::CameraControlCvarsAvailable()
{
    return !IsCVarNull("CamControl_Enable") &&
           !IsCVarNull("CamControl_Focus") &&
           !IsCVarNull("CamControl_Rotation") &&
           !IsCVarNull("CamControl_Distance") &&
           !IsCVarNull("CamControl_FOV") &&
           !IsCVarNull("CamControl_Swivel_READONLY");
}


void RLMCViewProbe::CaptureOriginalCameraPov()
{
    if (haveOriginalPov_ || !gameWrapper)
        return;

    CameraWrapper camera = gameWrapper->GetCamera();
    if (camera.IsNull())
        return;

    // Capture the live car camera before lazy-loading CameraControl. Loading that plugin can
    // change the current POV; stop must still be able to return to the real car camera.
    originalStockPov_ = camera.GetPOV();
    originalPov_ = originalStockPov_;
    haveOriginalPov_ = true;
}

bool RLMCViewProbe::EnsureCameraControlReady(std::function<void()> retry)
{
    if (CameraControlCvarsAvailable())
    {
        if (!cameraClampHookInstalled_ && gameWrapper)
        {
            // Hook after CameraControl's own callback: RLMC's camera pose must be the final override.
            gameWrapper->UnhookEvent("Function ProjectX.Camera_X.ClampPOV");
            gameWrapper->HookEvent(
                "Function ProjectX.Camera_X.ClampPOV",
                [this](std::string) { OnCameraClamp(); });
            cameraClampHookInstalled_ = true;
        }
        return true;
    }

    if (cameraControlLoadPending_)
    {
        cvarManager->log("[RLMC] CameraControl is still loading; wait before issuing another camera command.");
        return false;
    }

    if (!gameWrapper || !cvarManager)
        return false;

    cameraControlLoadPending_ = true;
    const std::uint64_t requestGeneration = ++cameraControlRequestGeneration_;
    const auto pluginDir = gameWrapper->GetBakkesModPath() / "plugins";
    if (!std::filesystem::exists(pluginDir / "CameraControl.dll"))
        cvarManager->executeCommand("bpm_install 71", false);
    cvarManager->executeCommand("plugin load CameraControl", false);

    const auto lifetime = alive_;
    gameWrapper->SetTimeout([this, lifetime, requestGeneration, retry = std::move(retry)](GameWrapper*) mutable
    {
        if (!lifetime || !lifetime->load() || requestGeneration != cameraControlRequestGeneration_)
            return;
        cameraControlLoadPending_ = false;
        if (!CameraControlCvarsAvailable())
        {
            cvarManager->log("[RLMC] CameraControl did not load. Check BakkesMod's plugin manager, then retry the RLMC camera command.");
            return;
        }
        if (!cameraClampHookInstalled_ && gameWrapper)
        {
            gameWrapper->UnhookEvent("Function ProjectX.Camera_X.ClampPOV");
            gameWrapper->HookEvent(
                "Function ProjectX.Camera_X.ClampPOV",
                [this](std::string) { OnCameraClamp(); });
            cameraClampHookInstalled_ = true;
        }
        retry();
    }, 1.0f);
    cvarManager->log("[RLMC] Loading CameraControl only for the requested RLMC camera/sync command. Stock camera is untouched before this.");
    return false;
}

void RLMCViewProbe::RestoreOriginalCameraPov()
{
    if (!haveOriginalPov_)
        return;
    if (gameWrapper)
    {
        CameraWrapper camera = gameWrapper->GetCamera();
        if (!camera.IsNull())
            camera.SetPOV(originalStockPov_);
    }
    haveOriginalPov_ = false;
}

void RLMCViewProbe::SaveCameraControlCvars()
{
    if (haveSavedCameraControlCvars_ || !CameraControlCvarsAvailable())
        return;

    savedCameraControlEnabled_ = cvarManager->getCvar("CamControl_Enable").getStringValue();
    savedCameraFocus_ = cvarManager->getCvar("CamControl_Focus").getStringValue();
    savedCameraRotation_ = cvarManager->getCvar("CamControl_Rotation").getStringValue();
    savedCameraDistance_ = cvarManager->getCvar("CamControl_Distance").getStringValue();
    savedCameraFov_ = cvarManager->getCvar("CamControl_FOV").getStringValue();

    cameraControlWasEnabled_ =
        savedCameraControlEnabled_ != "0" && savedCameraControlEnabled_ != "false";
    haveSavedCameraControlCvars_ = true;
}

void RLMCViewProbe::RestoreCameraControlCvars()
{
    if (!haveSavedCameraControlCvars_ || !CameraControlCvarsAvailable())
        return;

    cvarManager->getCvar("CamControl_Focus").setValue(savedCameraFocus_);
    cvarManager->getCvar("CamControl_Rotation").setValue(savedCameraRotation_);
    cvarManager->getCvar("CamControl_Distance").setValue(savedCameraDistance_);
    cvarManager->getCvar("CamControl_FOV").setValue(savedCameraFov_);
    cvarManager->executeCommand(
        std::string("CamControl_Enable ") + (cameraControlWasEnabled_ ? "1" : "0"), false);
    haveSavedCameraControlCvars_ = false;
}

void RLMCViewProbe::StartCameraTest()
{

    if (independentCameraActive_)
    {
        cvarManager->log("[RLMC] Turn off independent camera with rlmc_cam_off first.");
        return;
    }

    CaptureOriginalCameraPov();
    if (!EnsureCameraControlReady([this]() { StartCameraTest(); }))
        return;

    CameraWrapper camera = gameWrapper->GetCamera();
    if (camera.IsNull())
    {
        cvarManager->log("[RLMC] CameraWrapper is null; cannot start the test yet.");
        return;
    }

    if (!CameraControlCvarsAvailable())
    {
        cvarManager->log("[RLMC] CameraControl cvars are unavailable. Run rlmc_camtest_status and try again.");
        return;
    }

    if (cameraTestActive_)
    {
        cvarManager->log("[RLMC] Camera test is already running.");
        return;
    }

    if (!haveOriginalPov_)
        CaptureOriginalCameraPov();
    originalPov_ = originalStockPov_;
    SaveCameraControlCvars();

    cameraTestStart_ = Clock::now();
    cameraTestActive_ = true;
    cameraClampHookCalls_ = 0;
    cvarManager->executeCommand("CamControl_Enable 1", false);

    std::ostringstream out;
    out << "[RLMC] Camera trajectory started. Base POV location = ("
        << originalPov_.location.X << ", " << originalPov_.location.Y << ", "
        << originalPov_.location.Z << "), rotation = ("
        << originalPov_.rotation.Pitch << ", " << originalPov_.rotation.Yaw << ", "
        << originalPov_.rotation.Roll << ").";
    cvarManager->log(out.str());
}

void RLMCViewProbe::StopCameraTest()
{
    ++cameraControlRequestGeneration_;
    cameraControlLoadPending_ = false;
    const bool wasActive = cameraTestActive_;
    cameraTestActive_ = false;
    RestoreCameraControlCvars();
    if (wasActive || (!independentCameraActive_ && haveOriginalPov_))
        RestoreOriginalCameraPov();

    if (wasActive)
        cvarManager->log("[RLMC] Camera test stopped. CameraControl settings and original POV restored.");
    else
        cvarManager->log("[RLMC] Camera test is not running.");
}

void RLMCViewProbe::EnableIndependentCamera()
{

    if (independentCameraActive_)
    {
        cvarManager->log("[RLMC] Independent camera is already active.");
        return;
    }

    if (cameraTestActive_)
        StopCameraTest();

    CaptureOriginalCameraPov();
    if (!EnsureCameraControlReady([this]() { EnableIndependentCamera(); }))
        return;

    CameraWrapper camera = gameWrapper->GetCamera();
    if (camera.IsNull())
    {
        cvarManager->log("[RLMC] CameraWrapper is null; cannot enable independent camera.");
        return;
    }

    if (!CameraControlCvarsAvailable())
    {
        cvarManager->log("[RLMC] CameraControl cvars are unavailable; cannot enable independent camera.");
        return;
    }

    if (!haveOriginalPov_)
        CaptureOriginalCameraPov();
    originalPov_ = originalStockPov_;
    const auto profileCameraSettings = camera.GetCameraSettings();
    const float profileFov = profileCameraSettings.FOV;
    if (std::isfinite(profileFov) && profileFov >= 30.0f && profileFov <= 150.0f)
        originalPov_.FOV = profileFov;
    haveOriginalPov_ = true;
    independentCameraLocation_ = originalPov_.location;
    independentCameraRotation_ = originalPov_.rotation;
    independentCameraRotation_.Roll = 0;
    independentCameraFov_ = originalPov_.FOV;


    SaveCameraControlCvars();
    cameraClampHookCalls_ = 0;
    independentCameraActive_ = true;
    cvarManager->executeCommand("CamControl_Enable 1", false);

    // Visibility and physics are deliberately separate toggles.
    HideLocalCar();
    cvarManager->log(
        "[RLMC] Independent camera enabled. The local car is hidden; physics is unchanged. "
        "Use rlmc_cam_set x y z pitch yaw roll to set the pose.");
}

void RLMCViewProbe::DisableIndependentCamera()
{
    ++cameraControlRequestGeneration_;
    cameraControlLoadPending_ = false;
    if (!independentCameraActive_)
    {
        const bool wasLiveSyncActive = liveSyncActive_;
        liveSyncActive_ = false;
        centerAwaitingPose_ = false;
        if (wasLiveSyncActive) {
            ClearBridgeCommands();
            QueueBridgeCommand("INPUT_MODE OFF\n");
        }
        RestoreCameraControlCvars();
        RestoreOriginalCameraPov();
        if (carHideActive_)
            ShowLocalCar();
        cvarManager->log("[RLMC] Independent camera was already inactive; restored any saved POV/settings to recover the stock camera.");
        return;
    }

    const bool wasLiveSyncActive = liveSyncActive_;
    independentCameraActive_ = false;
    liveSyncActive_ = false;
    centerAwaitingPose_ = false;
    if (wasLiveSyncActive) {
        ClearBridgeCommands();
        QueueBridgeCommand("INPUT_MODE OFF\n");
    }
    RestoreCameraControlCvars();
    RestoreOriginalCameraPov();
    ShowLocalCar();
    cvarManager->log("[RLMC] Independent camera disabled; saved camera settings, original POV and car visibility restored.");
}

void RLMCViewProbe::SetIndependentCamera(std::vector<std::string> args)
{
    if (args.size() < 7)
    {
        cvarManager->log(
            "[RLMC] Usage: rlmc_cam_set x y z pitch_degrees yaw_degrees roll_degrees");
        return;
    }

    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float pitch = 0.0f;
    float yaw = 0.0f;
    float roll = 0.0f;

    try
    {
        x = std::stof(args[1]);
        y = std::stof(args[2]);
        z = std::stof(args[3]);
        pitch = std::stof(args[4]);
        yaw = std::stof(args[5]);
        roll = std::stof(args[6]);
    }
    catch (...)
    {
        cvarManager->log(
            "[RLMC] Invalid camera values. Use: rlmc_cam_set x y z pitch yaw roll");
        return;
    }

    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
        !std::isfinite(pitch) || !std::isfinite(yaw) || !std::isfinite(roll))
    {
        cvarManager->log("[RLMC] Camera values must be finite numbers.");
        return;
    }

    CaptureOriginalCameraPov();
    if (!EnsureCameraControlReady([this, args]() { SetIndependentCamera(args); }))
        return;

    if (liveSyncActive_)
    {
        liveSyncActive_ = false;
        centerAwaitingPose_ = false;
        ClearBridgeCommands();
        cvarManager->log("[RLMC] Live Minecraft camera sync paused for manual rlmc_cam_set.");
    }

    if (!independentCameraActive_)
        EnableIndependentCamera();

    if (!independentCameraActive_)
        return;

    independentCameraLocation_.X = x;
    independentCameraLocation_.Y = y;
    independentCameraLocation_.Z = z;
    independentCameraRotation_.Pitch = DegreesToRotatorUnits(pitch);
    independentCameraRotation_.Yaw = DegreesToRotatorUnits(yaw);
    independentCameraRotation_.Roll = DegreesToRotatorUnits(roll);

    cvarManager->log("[RLMC] Direct camera pose updated.");
}

void RLMCViewProbe::OnCameraClamp()
{
    ++cameraClampHookCalls_;

    if ((!cameraTestActive_ && !independentCameraActive_) ||
        !cvarManager || !CameraControlCvarsAvailable())
    {
        return;
    }

    Vector desiredLocation{};
    Rotator rotation{};
    float fov = originalPov_.FOV;

    if (liveSyncActive_)
    {
        // Retain the last direct pose until a new raw sample arrives; no prediction, history,
        // interpolation, or link to the HUD image timestamp is used.
        desiredLocation = independentCameraLocation_;
        rotation = independentCameraRotation_;
        fov = independentCameraFov_;

        MinecraftPose pose;
        if (TryGetMinecraftPose(pose))
        {
            const bool closeToWorldOrigin =
                std::abs(pose.x - 0.5) < 0.30 && std::abs(pose.z - 0.5) < 0.30;
            if (!centerAwaitingPose_ || closeToWorldOrigin)
            {
                centerAwaitingPose_ = false;
                desiredLocation.X = static_cast<float>((pose.x - 0.5) * minecraftBlockToRLUnits_);
                desiredLocation.Y = static_cast<float>((pose.z - 0.5) * minecraftBlockToRLUnits_);
                desiredLocation.Z = static_cast<float>((pose.eyeY - pose.groundY) * minecraftBlockToRLUnits_);

                // Minecraft yaw=0 looks along +Z; Rocket League yaw=90 degrees looks along +Y.
                rotation.Pitch = DegreesToRotatorUnits(static_cast<float>(-pose.pitch));
                rotation.Yaw = DegreesToRotatorUnits(static_cast<float>(pose.yaw + 90.0));
                rotation.Roll = 0;
                // Keep Rocket League's current/profile FOV independent from Minecraft-driven
                // camera control. The separate RL_FOV_H command synchronizes FOV from RL to MC;
                // the Minecraft pose channel still carries only position and rotation.
                independentCameraLocation_ = desiredLocation;
                independentCameraRotation_ = rotation;
                fov = independentCameraFov_;
            }
        }
    }
    else if (independentCameraActive_)
    {
        desiredLocation = independentCameraLocation_;
        rotation = independentCameraRotation_;
        fov = independentCameraFov_;
    }
    else
    {
        const float t = std::chrono::duration<float>(Clock::now() - cameraTestStart_).count();
        desiredLocation = originalPov_.location;
        desiredLocation.X += std::sin(t * 0.55f) * kTestXRadius;
        desiredLocation.Y += std::cos(t * 0.55f) * kTestYRadius;
        desiredLocation.Z += std::sin(t * 0.40f) * kTestZRadius;

        rotation = originalPov_.rotation;
        rotation.Roll = 0;
    }

    // Do not interpolate, predict, or smooth: apply the latest received Minecraft pose directly.

    const Vector forward = CameraForwardFromRotation(rotation);

    // CameraControl computes the actual camera location from Focus, Rotation and Distance.
    // This offset makes the requested location the camera position when Distance is kCameraDistance.
    Vector focus = desiredLocation;
    focus.X += forward.X * kCameraDistance;
    focus.Y += forward.Y * kCameraDistance;
    focus.Z += forward.Z * kCameraDistance;

    cvarManager->getCvar("CamControl_Focus").setValue(VecString(focus));
    cvarManager->getCvar("CamControl_Rotation").setValue(RotString(rotation));
    cvarManager->getCvar("CamControl_Distance").setValue(std::to_string(kCameraDistance));
    cvarManager->getCvar("CamControl_FOV").setValue(std::to_string(fov));

    // RMG1 deliberately does not publish this requested target. CameraControl may clamp,
    // offset, or otherwise resolve it before Rocket League renders. The projection sender reads
    // the actual CameraWrapper POV from Tick instead, after the requested cvars have been applied.

}

void RLMCViewProbe::HideLocalCar()
{

    CarWrapper car = gameWrapper->GetLocalCar();
    if (car.IsNull())
    {
        cvarManager->log("[RLMC] Local car is null; cannot hide it right now.");
        return;
    }

    if (!carHideActive_)
        originalCarHidden_ = car.GetbHidden() != 0;

    carHideActive_ = true;
    car.SetHidden2(1UL);
    EnsureTickLoop();
    cvarManager->log("[RLMC] Requested local-car hide. Collision/physics remain unchanged unless separately disabled.");
}

void RLMCViewProbe::ShowLocalCar()
{
    carHideActive_ = false;

    if (gameWrapper)
    {
        CarWrapper car = gameWrapper->GetLocalCar();
        if (!car.IsNull())
            car.SetHidden2(originalCarHidden_ ? 1UL : 0UL);
    }

    cvarManager->log("[RLMC] Requested local-car visibility restore.");
}

void RLMCViewProbe::DisableLocalCarPhysics()
{

    CarWrapper car = gameWrapper->GetLocalCar();
    if (car.IsNull())
    {
        cvarManager->log("[RLMC] Local car is null; cannot change its physics.");
        return;
    }

    if (carPhysicsDisabled_)
    {
        cvarManager->log("[RLMC] Car physics override is already active.");
        return;
    }

    // Save the live state once so rlmc_car_physics_on can restore it.
    originalCarCollideActors_ = car.GetbCollideActors();
    originalCarCollideWorld_ = car.GetbCollideWorld();
    originalCarCollideComplex_ = car.GetbCollideComplex();
    originalCarBlockActors_ = car.GetbBlockActors();
    originalCarCollidesWithVehicles_ = car.GetbCollidesWithVehicles();
    originalCarFrozen_ = car.GetbFrozen() != 0;

    PrimitiveComponentWrapper collision = car.GetCollisionComponent();
    originalHadCollisionComponent_ = !collision.IsNull();
    if (originalHadCollisionComponent_)
    {
        originalComponentCollideActors_ = collision.GetCollideActors();
        originalComponentBlockActors_ = collision.GetBlockActors();
        originalComponentBlockRigidBody_ = collision.GetBlockRigidBody();
        originalComponentDisableAllRigidBody_ = collision.GetbDisableAllRigidBody();
    }

    haveSavedCarPhysics_ = true;
    carPhysicsDisabled_ = true;
    ApplyLocalCarPhysicsOff(gameWrapper.get());
    EnsureTickLoop();

    cvarManager->log(
        "[RLMC] Physics override enabled: actor/component collision flags disabled and car frozen. "
        "Please test ball and arena collisions; this is experimental.");
}

void RLMCViewProbe::ApplyLocalCarPhysicsOff(GameWrapper* gw)
{
    if (!gw || !carPhysicsDisabled_)
        return;

    CarWrapper car = gw->GetLocalCar();
    if (car.IsNull())
        return;

    car.SetbCollideActors(0UL);
    car.SetbCollideWorld(0UL);
    car.SetbCollideComplex(0UL);
    car.SetbBlockActors(0UL);
    car.SetbCollidesWithVehicles(0UL);

    PrimitiveComponentWrapper collision = car.GetCollisionComponent();
    if (!collision.IsNull())
    {
        collision.SetCollideActors(0UL);
        collision.SetBlockActors(0UL);
        collision.SetBlockRigidBody(0UL);
        collision.SetbDisableAllRigidBody(1UL);
    }

    if (car.GetbFrozen() == 0)
        car.SetFrozen(1UL);
}

void RLMCViewProbe::RestoreLocalCarPhysics()
{
    carPhysicsDisabled_ = false;

    if (!haveSavedCarPhysics_)
    {
        cvarManager->log("[RLMC] No saved car physics state to restore.");
        return;
    }

    if (!gameWrapper)
    {
        cvarManager->log("[RLMC] GameWrapper unavailable; cannot restore car physics right now.");
        return;
    }

    CarWrapper car = gameWrapper->GetLocalCar();
    if (car.IsNull())
    {
        cvarManager->log("[RLMC] Local car is unavailable; no live object to restore.");
        haveSavedCarPhysics_ = false;
        return;
    }

    car.SetbCollideActors(originalCarCollideActors_);
    car.SetbCollideWorld(originalCarCollideWorld_);
    car.SetbCollideComplex(originalCarCollideComplex_);
    car.SetbBlockActors(originalCarBlockActors_);
    car.SetbCollidesWithVehicles(originalCarCollidesWithVehicles_);

    PrimitiveComponentWrapper collision = car.GetCollisionComponent();
    if (originalHadCollisionComponent_ && !collision.IsNull())
    {
        collision.SetCollideActors(originalComponentCollideActors_);
        collision.SetBlockActors(originalComponentBlockActors_);
        collision.SetBlockRigidBody(originalComponentBlockRigidBody_);
        collision.SetbDisableAllRigidBody(originalComponentDisableAllRigidBody_);
    }

    car.SetFrozen(originalCarFrozen_ ? 1UL : 0UL);
    haveSavedCarPhysics_ = false;
    cvarManager->log("[RLMC] Saved car collision/physics flags restored.");
}

void RLMCViewProbe::RequestMinecraftCombatTick()
{
    minecraftCombatTickRequested_.store(true, std::memory_order_release);
    const auto lifetime = alive_;
    GameWrapper* wrapper = gameWrapper.get();
    if (!wrapper || !lifetime || !lifetime->load(std::memory_order_acquire)) return;
    // Bridge events arrive on the TCP worker. Schedule the repeating game-thread timer safely,
    // including when mesh collisions have been explicitly turned off.
    wrapper->Execute([this, lifetime](GameWrapper* gw)
    {
        if (!lifetime || !lifetime->load(std::memory_order_acquire) || !gw) return;
        EnsureTickLoop();
    });
}

void RLMCViewProbe::QueueMinecraftExplosion(double x, double y, double z, float radiusBlocks)
{
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
        std::fabs(x) > 30000000.0 || std::fabs(y) > 30000000.0 || std::fabs(z) > 30000000.0 ||
        !std::isfinite(radiusBlocks) || radiusBlocks < 0.1f || radiusBlocks > 32.0f)
        return;

    MinecraftExplosionEvent event{};
    event.center = {
        static_cast<float>((x - 0.5) * kMinecraftCollisionScale),
        static_cast<float>((z - 0.5) * kMinecraftCollisionScale),
        static_cast<float>((y + 63.0) * kMinecraftCollisionScale + kMinecraftRenderLiftRLUnits)
    };
    event.radiusRL = radiusBlocks * kMinecraftCollisionScale;
    event.received = Clock::now();
    if (!rlmc::triangle_mesh_collision::IsFinite(event.center) || !std::isfinite(event.radiusRL)) return;

    {
        std::lock_guard<std::mutex> lock(minecraftExplosionMutex_);
        const auto now = Clock::now();
        while (!minecraftExplosionEvents_.empty() &&
               now - minecraftExplosionEvents_.front().received > std::chrono::seconds(3))
            minecraftExplosionEvents_.pop_front();
        if (minecraftExplosionEvents_.size() >= 128u) minecraftExplosionEvents_.pop_front();
        event.id = minecraftExplosionNextId_++;
        minecraftExplosionEvents_.push_back(std::move(event));
        minecraftCombatTickRequested_.store(true, std::memory_order_release);
    }
    RequestMinecraftCombatTick();
    minecraftExplosionEventsReceived_.fetch_add(1, std::memory_order_relaxed);
    WriteRLMCViewProbeDiagnostic("[RLMX-explosion] received Minecraft explosion centerMC=(" +
        std::to_string(x) + "," + std::to_string(y) + "," + std::to_string(z) +
        "), radiusBlocks=" + std::to_string(radiusBlocks) + ", radiusRL=" +
        std::to_string(radiusBlocks * kMinecraftCollisionScale) + ".");
}

void RLMCViewProbe::QueueMinecraftSteveAttack(double x, double y, double z, double dx, double dy, double dz,
                                                    float damage, int knockbackLevel, int entityId, bool kineticSpear,
                                                    float kineticDamageMultiplier,
                                                    float attackerForwardSpeedBlocksPerSecond)
{
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
        !std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz) ||
        !std::isfinite(damage) || damage <= 0.0f || std::fabs(x) > 30000000.0 ||
        std::fabs(y) > 30000000.0 || std::fabs(z) > 30000000.0 ||
        std::fabs(dx) > 2.0 || std::fabs(dy) > 2.0 || std::fabs(dz) > 2.0)
        return;

    MinecraftSteveAttackEvent event{};
    event.origin = rlmc::minecraft_combat::MapMinecraftPositionToRocketLeague(
        {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)},
        kMinecraftCollisionScale, kMinecraftRenderLiftRLUnits);
    event.direction = rlmc::minecraft_combat::MapMinecraftDirectionToRocketLeague(
        {static_cast<float>(dx), static_cast<float>(dy), static_cast<float>(dz)});
    event.damage = std::clamp(damage, 0.1f, 100.0f);
    event.knockbackLevel = std::clamp(knockbackLevel, 0, 10);
    event.entityId = entityId;
    event.kineticSpear = kineticSpear;
    event.kineticDamageMultiplier = std::clamp(std::isfinite(kineticDamageMultiplier) ? kineticDamageMultiplier : 0.0f, 0.0f, 16.0f);
    event.attackerForwardSpeedBlocksPerSecond = std::clamp(
        std::isfinite(attackerForwardSpeedBlocksPerSecond) ? attackerForwardSpeedBlocksPerSecond : 0.0f,
        -100.0f, 100.0f);
    event.received = Clock::now();
    if (!rlmc::triangle_mesh_collision::IsFinite(event.origin) ||
        !rlmc::triangle_mesh_collision::IsFinite(event.direction)) return;

    {
        std::lock_guard<std::mutex> lock(minecraftCombatEventMutex_);
        while (!minecraftSteveAttackEvents_.empty() &&
               event.received - minecraftSteveAttackEvents_.front().received > std::chrono::seconds(2))
            minecraftSteveAttackEvents_.pop_front();
        // Ordinary swing animations are discrete events and may be duplicated by local/replicated
        // callbacks. Kinetic spear messages are continuous 10 Hz active-use samples, so they must
        // reach the target/contact gate below; time-dropping them here would hide contact loss.
        if (entityId >= 0 && !kineticSpear)
        {
            auto found = minecraftSteveAttackLastAccepted_.find(entityId);
            if (found != minecraftSteveAttackLastAccepted_.end() &&
                event.received - found->second < std::chrono::milliseconds(200))
                return;
            minecraftSteveAttackLastAccepted_[entityId] = event.received;
            for (auto it = minecraftSteveAttackLastAccepted_.begin(); it != minecraftSteveAttackLastAccepted_.end(); )
            {
                if (event.received - it->second > std::chrono::seconds(3)) it = minecraftSteveAttackLastAccepted_.erase(it);
                else ++it;
            }
        }
        if (minecraftSteveAttackEvents_.size() >= 128u) minecraftSteveAttackEvents_.pop_front();
        event.id = minecraftSteveAttackNextId_++;
        minecraftSteveAttackEvents_.push_back(std::move(event));
        minecraftCombatTickRequested_.store(true, std::memory_order_release);
    }
    RequestMinecraftCombatTick();
    minecraftSteveAttackEventsReceived_.fetch_add(1, std::memory_order_relaxed);
}

void RLMCViewProbe::QueueMinecraftArrowSegment(double fromX, double fromY, double fromZ,
                                                double toX, double toY, double toZ,
                                                float damage, int shooterEntityId, int projectileEntityId)
{
    if (!std::isfinite(fromX) || !std::isfinite(fromY) || !std::isfinite(fromZ) ||
        !std::isfinite(toX) || !std::isfinite(toY) || !std::isfinite(toZ) ||
        !std::isfinite(damage) || damage <= 0.0f ||
        std::fabs(fromX) > 30000000.0 || std::fabs(fromY) > 30000000.0 || std::fabs(fromZ) > 30000000.0 ||
        std::fabs(toX) > 30000000.0 || std::fabs(toY) > 30000000.0 || std::fabs(toZ) > 30000000.0 ||
        shooterEntityId < 0 || projectileEntityId < 0) return;

    MinecraftArrowSegmentEvent event{};
    event.from = rlmc::minecraft_combat::MapMinecraftPositionToRocketLeague(
        {static_cast<float>(fromX), static_cast<float>(fromY), static_cast<float>(fromZ)},
        kMinecraftCollisionScale, kMinecraftRenderLiftRLUnits);
    event.to = rlmc::minecraft_combat::MapMinecraftPositionToRocketLeague(
        {static_cast<float>(toX), static_cast<float>(toY), static_cast<float>(toZ)},
        kMinecraftCollisionScale, kMinecraftRenderLiftRLUnits);
    event.damage = std::clamp(damage, 0.1f, 100.0f);
    event.shooterEntityId = shooterEntityId;
    event.projectileEntityId = projectileEntityId;
    event.received = Clock::now();
    if (!rlmc::triangle_mesh_collision::IsFinite(event.from) ||
        !rlmc::triangle_mesh_collision::IsFinite(event.to) ||
        rlmc::triangle_mesh_collision::LengthSquared(
            rlmc::triangle_mesh_collision::Subtract(event.to, event.from)) < 1.0e-5f) return;

    {
        std::lock_guard<std::mutex> lock(minecraftCombatEventMutex_);
        while (!minecraftArrowSegmentEvents_.empty() &&
               event.received - minecraftArrowSegmentEvents_.front().received > std::chrono::seconds(2))
            minecraftArrowSegmentEvents_.pop_front();
        if (minecraftArrowSegmentEvents_.size() >= 256u) minecraftArrowSegmentEvents_.pop_front();
        event.id = minecraftArrowNextEventId_++;
        minecraftArrowSegmentEvents_.push_back(std::move(event));
        minecraftCombatTickRequested_.store(true, std::memory_order_release);
    }
    minecraftArrowSegmentsReceived_.fetch_add(1, std::memory_order_relaxed);
    RequestMinecraftCombatTick();
}

bool RLMCViewProbe::HasMinecraftBlockBetween(rlmc::triangle_mesh_collision::Point3 from,
                                             rlmc::triangle_mesh_collision::Point3 to)
{
    using namespace rlmc::triangle_mesh_collision;
    const auto blocks = QueryMinecraftCollisionBlocks(from, to, Point3{1.0f, 1.0f, 1.0f});
    for (const auto& block : blocks)
    {
        if (!block || block->fluidVolume || block->fireVolume || block->triangles.empty()) continue;
        for (const auto& triangle : block->triangles)
            if (rlmc::minecraft_combat::SegmentIntersectsTriangle(from, to, triangle, 0.008f, 0.992f))
                return true;
    }
    return false;
}

float RLMCViewProbe::ApplyMinecraftCarDamage(CarWrapper car, float rawDamage, bool allowDemolish, const char* cause)
{
    if (car.IsNull() || !std::isfinite(rawDamage) || rawDamage <= 0.0f) return 0.0f;
    const std::string key = car.GetOwnerName();
    const auto now = Clock::now();
    const auto balance = BalanceSnapshot();
    const float damage = std::min(balance.vehicleDamageMaxPerHit,
        rlmc::minecraft_combat::DamageAfterIronArmor(rawDamage * balance.vehicleDamageScale));
    if (damage <= 0.0f) return 0.0f;

    float remaining = 20.0f;
    bool shouldDemolish = false;
    {
        std::lock_guard<std::mutex> lock(minecraftCarHealthMutex_);
        auto& state = minecraftCarHealth_[key];
        if (!allowDemolish) return 0.0f; // custom HP is server-authoritative; LAN clients only render replicated snapshots.
        if (state.deathTriggered && state.resetAt != Clock::time_point{} && now >= state.resetAt)
            state = MinecraftCarHealthState{};
        if (state.deathTriggered || state.hp <= 0.0f) return 0.0f;
        state.hp = std::max(0.0f, state.hp - damage);
        state.nextRegenerationAt = state.hp > 0.0f ? now + std::chrono::seconds(20) : Clock::time_point{};
        remaining = state.hp;
        if (state.hp <= 0.0f)
        {
            state.deathTriggered = true;
            state.resetAt = now + std::chrono::seconds(4);
            shouldDemolish = allowDemolish;
        }
    }

    PublishCarHealthSnapshot(car, remaining, false);
    WriteRLMCViewProbeDiagnostic(std::string("[RLMC-health] car=") + car.GetOwnerName() +
        ", cause=" + (cause ? cause : "unknown") + ", incoming=" + std::to_string(rawDamage) +
        ", afterIronArmor=" + std::to_string(damage) + ", hp=" + std::to_string(remaining) + "/20.");
    if (shouldDemolish)
    {
        car.Demolish();
        WriteRLMCViewProbeDiagnostic("[RLMC-health] car depleted and demolished; respawn health will reset to 20 HP.");
    }
    return damage;
}

void RLMCViewProbe::ApplyPendingMinecraftExplosionsToCar(CarWrapper car, bool applyPhysics)
{
    if (car.IsNull()) return;
    struct Pending { std::uint64_t id; rlmc::triangle_mesh_collision::Point3 center; float radius; };
    std::vector<Pending> pending;
    const auto now = Clock::now();
    const auto address = static_cast<std::uintptr_t>(car.memory_address);
    {
        std::lock_guard<std::mutex> lock(minecraftExplosionMutex_);
        while (!minecraftExplosionEvents_.empty() &&
               now - minecraftExplosionEvents_.front().received > std::chrono::seconds(3))
            minecraftExplosionEvents_.pop_front();
        for (auto& event : minecraftExplosionEvents_)
            if (event.affectedCars.insert(address).second)
                pending.push_back({event.id, event.center, event.radiusRL});
    }
    for (const auto& event : pending)
    {
        const Vector location = car.GetLocation();
        const Vector velocity = car.GetVelocity();
        const rlmc::triangle_mesh_collision::Point3 carPosition{location.X, location.Y, location.Z};
        const auto result = rlmc::explosion_physics::ApplyRadialImpulse(
            carPosition, {velocity.X, velocity.Y, velocity.Z}, event.center, event.radius, 0.62f); // reduced vehicle impulse; damage remains distance/cover based.
        if (!result.affected) continue;

        const bool blocked = HasMinecraftBlockBetween(event.center, carPosition);
        const float rawDamage = rlmc::minecraft_combat::ExplosionDamage(
            result.distance, event.radius / kMinecraftCollisionScale, blocked);
        if (rawDamage > 0.0f)
            ApplyMinecraftCarDamage(car, rawDamage, applyPhysics, "Minecraft explosion");

        if (applyPhysics)
            car.SetVelocity(Vector{result.velocity.x, result.velocity.y, result.velocity.z});
        minecraftExplosionCarImpulses_.fetch_add(1, std::memory_order_relaxed);
        WriteRLMCViewProbeDiagnostic("[RLMX-explosion] car=" + car.GetOwnerName() +
            ", event=" + std::to_string(event.id) + ", distanceRL=" + std::to_string(result.distance) +
            ", blocked=" + (blocked ? "true" : "false") + ", rawDamage=" + std::to_string(rawDamage) +
            ", deltaSpeed=" + std::to_string(result.deltaSpeed) + ".");
    }
}

void RLMCViewProbe::ApplyPendingMinecraftExplosionsToBall(BallWrapper ball, bool applyPhysics)
{
    if (ball.IsNull()) return;
    struct Pending { std::uint64_t id; rlmc::triangle_mesh_collision::Point3 center; float radius; };
    std::vector<Pending> pending;
    const auto now = Clock::now();
    {
        std::lock_guard<std::mutex> lock(minecraftExplosionMutex_);
        while (!minecraftExplosionEvents_.empty() &&
               now - minecraftExplosionEvents_.front().received > std::chrono::seconds(3))
            minecraftExplosionEvents_.pop_front();
        for (auto& event : minecraftExplosionEvents_)
            if (!event.ballAffected) {
                event.ballAffected = true;
                pending.push_back({event.id, event.center, event.radiusRL});
            }
    }
    for (const auto& event : pending)
    {
        const Vector location = ball.GetLocation();
        const Vector velocity = ball.GetVelocity();
        const auto result = rlmc::explosion_physics::ApplyRadialImpulse(
            {location.X, location.Y, location.Z}, {velocity.X, velocity.Y, velocity.Z},
            event.center, event.radius, 1.15f);
        if (!result.affected) continue;
        if (applyPhysics) ball.SetVelocity(Vector{result.velocity.x, result.velocity.y, result.velocity.z});
        minecraftExplosionBallImpulses_.fetch_add(1, std::memory_order_relaxed);
        WriteRLMCViewProbeDiagnostic("[RLMX-explosion] ballImpulse event=" + std::to_string(event.id) +
            ", distance=" + std::to_string(result.distance) + ", deltaSpeed=" +
            std::to_string(result.deltaSpeed) + ".");
    }
}

void RLMCViewProbe::ProcessMinecraftSteveAttack(const MinecraftSteveAttackEvent& attack,
                                                  GameWrapper* gw, ServerWrapper server, bool applyPhysics)
{
    using namespace rlmc::triangle_mesh_collision;
    const auto balance = BalanceSnapshot();
    std::optional<CarWrapper> hitCar;
    std::optional<BallWrapper> hitBall;
    // Normal swings retain three-block reach; kinetic spear charge has extended reach.
    float nearest = attack.kineticSpear ? 600.0f : 360.0f;
    bool foundTarget = false;

    if (!server.IsNull())
    {
        auto cars = server.GetCars();
        for (int i = 0; i < cars.Count(); ++i)
        {
            CarWrapper car = cars.Get(i);
            if (car.IsNull()) continue;
            const Vector position = car.GetLocation();
            const Point3 center{position.X, position.Y, position.Z + 35.0f};
            const Point3 extent{70.0f, 55.0f, 42.0f};
            float distance = 0.0f;
            if (rlmc::minecraft_combat::RayAabb(attack.origin, attack.direction,
                    {center.x - extent.x, center.y - extent.y, center.z - extent.z},
                    {center.x + extent.x, center.y + extent.y, center.z + extent.z}, nearest, distance) &&
                distance < nearest)
            {
                nearest = distance;
                hitCar = car;
                hitBall.reset();
                foundTarget = true;
            }
        }
        BallWrapper ball = server.GetBall();
        if (!ball.IsNull())
        {
            const Vector position = ball.GetLocation();
            float distance = 0.0f;
            if (rlmc::minecraft_combat::RaySphere(attack.origin, attack.direction,
                    {position.X, position.Y, position.Z}, kMinecraftBallRadiusRLUnits, nearest, distance) &&
                distance < nearest)
            {
                nearest = distance;
                hitBall = ball;
                hitCar.reset();
                foundTarget = true;
            }
        }
    }
    else if (gw)
    {
        CarWrapper car = gw->GetLocalCar();
        if (!car.IsNull())
        {
            const Vector position = car.GetLocation();
            const Point3 center{position.X, position.Y, position.Z + 35.0f};
            const Point3 extent{70.0f, 55.0f, 42.0f};
            float distance = 0.0f;
            if (rlmc::minecraft_combat::RayAabb(attack.origin, attack.direction,
                    {center.x - extent.x, center.y - extent.y, center.z - extent.z},
                    {center.x + extent.x, center.y + extent.y, center.z + extent.z}, nearest, distance))
            {
                nearest = distance;
                hitCar = car;
                foundTarget = true;
            }
        }
    }

    if (!foundTarget)
    {
        if (attack.kineticSpear && attack.entityId >= 0)
            rlmc::minecraft_combat::AcceptKineticSpearHit(
                minecraftSpearContactStates_[attack.entityId], 0u, false, attack.received);
        return;
    }
    const Point3 hitPoint{attack.origin.x + attack.direction.x * nearest,
                          attack.origin.y + attack.direction.y * nearest,
                          attack.origin.z + attack.direction.z * nearest};
    if (HasMinecraftBlockBetween(attack.origin, hitPoint))
    {
        if (attack.kineticSpear && attack.entityId >= 0)
            rlmc::minecraft_combat::AcceptKineticSpearHit(
                minecraftSpearContactStates_[attack.entityId], 0u, false, attack.received);
        return;
    }

    if (attack.kineticSpear && attack.entityId >= 0)
    {
        const bool targetIsBall = hitBall.has_value() && !hitBall->IsNull();
        const std::uintptr_t targetToken = targetIsBall
            ? static_cast<std::uintptr_t>(hitBall->memory_address)
            : (hitCar.has_value() && !hitCar->IsNull()
                ? static_cast<std::uintptr_t>(hitCar->memory_address) : 0u);
        if (!rlmc::minecraft_combat::AcceptKineticSpearHit(
                minecraftSpearContactStates_[attack.entityId], targetToken, targetIsBall, attack.received))
            return;
    }

    float hitDamage = attack.damage;
    if (attack.kineticSpear)
    {
        Vector targetVelocity{0.0f, 0.0f, 0.0f};
        if (hitCar.has_value() && !hitCar->IsNull()) targetVelocity = hitCar->GetVelocity();
        else if (hitBall.has_value() && !hitBall->IsNull()) targetVelocity = hitBall->GetVelocity();
        const float targetForwardSpeed = (targetVelocity.X * attack.direction.x +
            targetVelocity.Y * attack.direction.y + targetVelocity.Z * attack.direction.z) /
            kMinecraftCollisionScale;
        hitDamage = rlmc::minecraft_combat::KineticSpearDamage(
            attack.damage, attack.attackerForwardSpeedBlocksPerSecond,
            targetForwardSpeed, attack.kineticDamageMultiplier);
    }

    if (hitCar.has_value() && !hitCar->IsNull())
    {
        minecraftSteveAttackHits_.fetch_add(1, std::memory_order_relaxed);
        const float applied = ApplyMinecraftCarDamage(*hitCar, hitDamage, applyPhysics, "Steve melee");
        // Vehicle knockback depends on the Knockback enchantment only, never the weapon damage.
        if (applyPhysics)
        {
            const float delta = rlmc::minecraft_combat::CarKnockbackDeltaSpeed(attack.knockbackLevel, balance.meleeCarKnockbackBase, balance.meleeCarKnockbackPerLevel, balance.meleeCarKnockbackMax);
            Point3 direction{attack.direction.x, attack.direction.y, attack.direction.z * 0.20f + 0.08f};
            Point3 normalized{};
            if (!Normalize(direction, normalized)) normalized = {0.0f, 1.0f, 0.1f};
            const Vector velocity = hitCar->GetVelocity();
            hitCar->SetVelocity(Vector{velocity.X + normalized.x * delta,
                                      velocity.Y + normalized.y * delta,
                                      velocity.Z + normalized.z * delta});
        }
        WriteRLMCViewProbeDiagnostic(std::string("[RLMC-combat] Steve ") + (attack.kineticSpear ? "kinetic spear" : "melee") + " hit car=" + hitCar->GetOwnerName() +
            ", entity=" + std::to_string(attack.entityId) + ", rawDamage=" + std::to_string(hitDamage) +
            ", armorDamage=" + std::to_string(applied) + ", knockbackLevel=" +
            std::to_string(attack.knockbackLevel) + ", physics=" + (applyPhysics ? "host" : "prediction-only") + ".");
    }
    else if (hitBall.has_value() && !hitBall->IsNull())
    {
        minecraftSteveAttackHits_.fetch_add(1, std::memory_order_relaxed);
        if (applyPhysics)
        {
            const float delta = rlmc::minecraft_combat::BallKnockbackDeltaSpeed(hitDamage, attack.knockbackLevel, balance.meleeBallKnockbackBase, balance.meleeBallKnockbackPerDamage, balance.meleeBallKnockbackPerLevel, balance.meleeBallKnockbackMax);
            const Vector velocity = hitBall->GetVelocity();
            const Point3 direction{attack.direction.x, attack.direction.y, attack.direction.z};
            hitBall->SetVelocity(Vector{velocity.X + direction.x * delta,
                                       velocity.Y + direction.y * delta,
                                       velocity.Z + direction.z * delta + 65.0f + attack.knockbackLevel * 25.0f});
        }
        WriteRLMCViewProbeDiagnostic(std::string("[RLMC-combat] Steve ") + (attack.kineticSpear ? "kinetic spear" : "melee") + " hit ball, entity=" + std::to_string(attack.entityId) +
            ", attackDamage=" + std::to_string(hitDamage) + ", knockbackLevel=" +
            std::to_string(attack.knockbackLevel) + ", physics=" + (applyPhysics ? "host" : "prediction-only") + ".");
    }
}

void RLMCViewProbe::ProcessPendingMinecraftArrows(GameWrapper* gw, ServerWrapper server, bool applyPhysics)
{
    using namespace rlmc::triangle_mesh_collision;
    const auto balance = BalanceSnapshot();
    std::deque<MinecraftArrowSegmentEvent> pending;
    const auto now = Clock::now();
    {
        std::lock_guard<std::mutex> lock(minecraftCombatEventMutex_);
        while (!minecraftArrowSegmentEvents_.empty() &&
               now - minecraftArrowSegmentEvents_.front().received > std::chrono::seconds(2))
            minecraftArrowSegmentEvents_.pop_front();
        pending.swap(minecraftArrowSegmentEvents_);
    }

    for (const auto& arrow : pending)
    {
        const std::uint64_t token = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(arrow.shooterEntityId)) << 32) |
                                    static_cast<std::uint32_t>(arrow.projectileEntityId);
        for (auto it = minecraftArrowProcessedProjectiles_.begin(); it != minecraftArrowProcessedProjectiles_.end(); )
        {
            if (now - it->second > std::chrono::seconds(10)) it = minecraftArrowProcessedProjectiles_.erase(it);
            else ++it;
        }
        if (minecraftArrowProcessedProjectiles_.find(token) != minecraftArrowProcessedProjectiles_.end()) continue;

        const Point3 segment = Subtract(arrow.to, arrow.from);
        const float segmentLength = std::sqrt(LengthSquared(segment));
        Point3 direction{};
        if (!std::isfinite(segmentLength) || segmentLength <= 1.0e-4f || !Normalize(segment, direction)) continue;

        float nearestFraction = 2.0f;
        std::optional<CarWrapper> hitCar;
        std::optional<BallWrapper> hitBall;
        if (!server.IsNull())
        {
            auto cars = server.GetCars();
            for (int i = 0; i < cars.Count(); ++i)
            {
                CarWrapper car = cars.Get(i);
                if (car.IsNull()) continue;
                const Vector location = car.GetLocation();
                const Point3 center{location.X, location.Y, location.Z + 35.0f};
                const Point3 half{78.0f, 58.0f, 47.0f};
                float fraction = 0.0f, hitDistance = 0.0f;
                if (rlmc::minecraft_combat::SegmentAabb(arrow.from, arrow.to,
                    {center.x - half.x, center.y - half.y, center.z - half.z},
                    {center.x + half.x, center.y + half.y, center.z + half.z}, fraction, hitDistance) &&
                    fraction < nearestFraction)
                {
                    nearestFraction = fraction;
                    hitCar = car;
                    hitBall.reset();
                }
            }

            BallWrapper ball = server.GetBall();
            if (!ball.IsNull())
            {
                const Vector location = ball.GetLocation();
                float fraction = 0.0f, hitDistance = 0.0f;
                if (rlmc::minecraft_combat::SegmentSphere(arrow.from, arrow.to,
                    {location.X, location.Y, location.Z}, kMinecraftBallRadiusRLUnits,
                    fraction, hitDistance) && fraction < nearestFraction)
                {
                    nearestFraction = fraction;
                    hitBall = ball;
                    hitCar.reset();
                }
            }
        }
        else if (gw)
        {
            CarWrapper car = gw->GetLocalCar();
            if (!car.IsNull())
            {
                const Vector location = car.GetLocation();
                const Point3 center{location.X, location.Y, location.Z + 35.0f};
                const Point3 half{78.0f, 58.0f, 47.0f};
                float fraction = 0.0f, hitDistance = 0.0f;
                if (rlmc::minecraft_combat::SegmentAabb(arrow.from, arrow.to,
                    {center.x - half.x, center.y - half.y, center.z - half.z},
                    {center.x + half.x, center.y + half.y, center.z + half.z}, fraction, hitDistance))
                {
                    nearestFraction = fraction;
                    hitCar = car;
                }
            }
        }

        const bool hitCarTarget = hitCar.has_value() && !hitCar->IsNull();
        const bool hitBallTarget = hitBall.has_value() && !hitBall->IsNull();
        if (!hitCarTarget && !hitBallTarget) continue;
        const Point3 hitPoint = Add(arrow.from, Multiply(segment, nearestFraction));
        if (HasMinecraftBlockBetween(arrow.from, hitPoint)) continue;

        minecraftArrowProcessedProjectiles_[token] = now;
        minecraftArrowHits_.fetch_add(1, std::memory_order_relaxed);
        if (hitCarTarget)
        {
            ApplyMinecraftCarDamage(*hitCar, arrow.damage, applyPhysics, "Minecraft arrow");
            if (applyPhysics)
            {
                Point3 knockDirection{direction.x, direction.y, direction.z * 0.30f + 0.06f};
                Point3 normalized{};
                if (!Normalize(knockDirection, normalized)) normalized = {0.0f, 1.0f, 0.1f};
                const float impulse = rlmc::minecraft_combat::ArrowCarKnockbackDeltaSpeed(arrow.damage, balance.arrowCarKnockbackBase, balance.arrowCarKnockbackPerDamage, balance.arrowCarKnockbackMax);
                const Vector velocity = hitCar->GetVelocity();
                hitCar->SetVelocity(Vector{velocity.X + normalized.x * impulse,
                                           velocity.Y + normalized.y * impulse,
                                           velocity.Z + normalized.z * impulse});
            }
            WriteRLMCViewProbeDiagnostic("[RLMC-arrow] arrow hit car=" + hitCar->GetOwnerName() +
                ", shooter=" + std::to_string(arrow.shooterEntityId) +
                ", projectile=" + std::to_string(arrow.projectileEntityId) +
                ", rawDamage=" + std::to_string(arrow.damage) +
                ", impulse=" + std::to_string(rlmc::minecraft_combat::ArrowCarKnockbackDeltaSpeed(arrow.damage, balance.arrowCarKnockbackBase, balance.arrowCarKnockbackPerDamage, balance.arrowCarKnockbackMax)) + ".");
        }
        else
        {
            if (applyPhysics)
            {
                const float impulse = rlmc::minecraft_combat::ArrowBallKnockbackDeltaSpeed(arrow.damage, balance.arrowBallKnockbackBase, balance.arrowBallKnockbackPerDamage, balance.arrowBallKnockbackMax);
                const Vector velocity = hitBall->GetVelocity();
                hitBall->SetVelocity(Vector{velocity.X + direction.x * impulse,
                                            velocity.Y + direction.y * impulse,
                                            velocity.Z + direction.z * impulse + 45.0f});
            }
            minecraftArrowChargedBallUntil_ = now + std::chrono::seconds(3);
            minecraftArrowBallAffectedCars_.clear();
            WriteRLMCViewProbeDiagnostic("[RLMC-arrow] arrow hit RL ball; shooter=" +
                std::to_string(arrow.shooterEntityId) + ", projectile=" +
                std::to_string(arrow.projectileEntityId) + ", damage=" + std::to_string(arrow.damage) +
                ", deltaSpeed=" + std::to_string(rlmc::minecraft_combat::ArrowBallKnockbackDeltaSpeed(
                    arrow.damage, balance.arrowBallKnockbackBase, balance.arrowBallKnockbackPerDamage,
                    balance.arrowBallKnockbackMax)) + ", chargedBallWindowMs=3000.");
        }
    }
}

void RLMCViewProbe::ApplyArrowChargedBallCarImpacts(ServerWrapper server, bool applyPhysics)
{
    using namespace rlmc::triangle_mesh_collision;
    const auto balance = BalanceSnapshot();

    if (minecraftArrowChargedBallUntil_ == Clock::time_point{}) return;
    const auto now = Clock::now();
    if (now >= minecraftArrowChargedBallUntil_)
    {
        minecraftArrowChargedBallUntil_ = Clock::time_point{};
        minecraftArrowBallAffectedCars_.clear();
        return;
    }
    if (!applyPhysics || server.IsNull()) return;

    BallWrapper ball = server.GetBall();
    if (ball.IsNull()) return;
    const Vector ballLocation = ball.GetLocation();
    const Vector ballVelocity = ball.GetVelocity();
    const Point3 ballPos{ballLocation.X, ballLocation.Y, ballLocation.Z};
    const Point3 ballVel{ballVelocity.X, ballVelocity.Y, ballVelocity.Z};
    const float speed = std::sqrt(LengthSquared(ballVel));
    const float damage = rlmc::minecraft_combat::ArrowBallCarImpactDamage(speed);
    if (damage <= 0.0f) return;
    Point3 travelDirection{};
    if (!Normalize(ballVel, travelDirection)) return;

    auto cars = server.GetCars();
    for (int i = 0; i < cars.Count(); ++i)
    {
        CarWrapper car = cars.Get(i);
        if (car.IsNull()) continue;
        const std::string key = car.GetOwnerName();
        if (minecraftArrowBallAffectedCars_.find(key) != minecraftArrowBallAffectedCars_.end()) continue;
        const Vector carLocation = car.GetLocation();
        const Point3 carCenter{carLocation.X, carLocation.Y, carLocation.Z + 35.0f};
        const Point3 toCar = Subtract(carCenter, ballPos);
        const float distanceSquared = LengthSquared(toCar);
        if (!std::isfinite(distanceSquared) || distanceSquared > 170.0f * 170.0f) continue;
        Point3 towardCar{};
        if (!Normalize(toCar, towardCar) || Dot(travelDirection, towardCar) < 0.25f) continue;

        ApplyMinecraftCarDamage(car, damage, true, "Minecraft arrow-propelled ball");
        const float impulse = rlmc::minecraft_combat::ArrowCarKnockbackDeltaSpeed(damage, balance.arrowCarKnockbackBase, balance.arrowCarKnockbackPerDamage, balance.arrowCarKnockbackMax) * 0.35f;
        const Vector velocity = car.GetVelocity();
        car.SetVelocity(Vector{velocity.X + towardCar.x * impulse,
                               velocity.Y + towardCar.y * impulse,
                               velocity.Z + towardCar.z * impulse + 8.0f});
        minecraftArrowBallAffectedCars_.insert(key);
        WriteRLMCViewProbeDiagnostic("[RLMC-arrow] arrow-charged ball hit car=" + car.GetOwnerName() +
            ", ballSpeed=" + std::to_string(speed) + ", damage=" + std::to_string(damage) +
            ", impulse=" + std::to_string(impulse) + ".");
    }
}

void RLMCViewProbe::ProcessMinecraftCombat(GameWrapper* gw)
{
    if (!gw) return;
    ServerWrapper server = gw->GetGameEventAsServer();
    if (server.IsNull()) server = gw->GetCurrentGameState();
    const bool applyPhysics = (!server.IsNull() && server.HasAuthority()) || gw->IsInFreeplay() || gw->IsInCustomTraining();

    if (!server.IsNull())
    {
        auto cars = server.GetCars();
        for (int i = 0; i < cars.Count(); ++i)
            ApplyPendingMinecraftExplosionsToCar(cars.Get(i), applyPhysics);
        BallWrapper ball = server.GetBall();
        if (!ball.IsNull()) ApplyPendingMinecraftExplosionsToBall(ball, applyPhysics);
    }
    else
    {
        CarWrapper localCar = gw->GetLocalCar();
        if (!localCar.IsNull()) ApplyPendingMinecraftExplosionsToCar(localCar, applyPhysics);
    }

    std::deque<MinecraftSteveAttackEvent> attacks;
    const auto now = Clock::now();
    {
        std::lock_guard<std::mutex> lock(minecraftCombatEventMutex_);
        while (!minecraftSteveAttackEvents_.empty() &&
               now - minecraftSteveAttackEvents_.front().received > std::chrono::seconds(2))
            minecraftSteveAttackEvents_.pop_front();
        attacks.swap(minecraftSteveAttackEvents_);
    }
    for (const auto& attack : attacks)
        ProcessMinecraftSteveAttack(attack, gw, server, applyPhysics);

    ProcessPendingMinecraftArrows(gw, server, applyPhysics);
    ApplyArrowChargedBallCarImpacts(server, applyPhysics);

    // Keep the tick alive while any recent combat event may still need to reach a target.
    // car/ball. Acquire both queues together so a concurrently queued event cannot lose its wakeup.
    {
        std::scoped_lock lock(minecraftExplosionMutex_, minecraftCombatEventMutex_);
        while (!minecraftExplosionEvents_.empty() && now - minecraftExplosionEvents_.front().received > std::chrono::seconds(3))
            minecraftExplosionEvents_.pop_front();
        while (!minecraftSteveAttackEvents_.empty() && now - minecraftSteveAttackEvents_.front().received > std::chrono::seconds(2))
            minecraftSteveAttackEvents_.pop_front();
        while (!minecraftArrowSegmentEvents_.empty() && now - minecraftArrowSegmentEvents_.front().received > std::chrono::seconds(2))
            minecraftArrowSegmentEvents_.pop_front();
        const bool arrowBallWindowActive = minecraftArrowChargedBallUntil_ != Clock::time_point{} && now < minecraftArrowChargedBallUntil_;
        minecraftCombatTickRequested_.store(!minecraftExplosionEvents_.empty() || !minecraftSteveAttackEvents_.empty() ||
                                            !minecraftArrowSegmentEvents_.empty() || arrowBallWindowActive,
                                            std::memory_order_release);
    }
}

void RLMCViewProbe::RenderCarHealth(CanvasWrapper canvas)
{
    if (!gameWrapper) return;
    ServerWrapper server = gameWrapper->GetGameEventAsServer();
    if (server.IsNull()) server = gameWrapper->GetCurrentGameState();
    std::vector<CarWrapper> cars;
    if (!server.IsNull())
    {
        auto serverCars = server.GetCars();
        for (int i = 0; i < serverCars.Count(); ++i)
            if (!serverCars.Get(i).IsNull()) cars.push_back(serverCars.Get(i));
    }
    else
    {
        CarWrapper local = gameWrapper->GetLocalCar();
        if (!local.IsNull()) cars.push_back(local);
    }

    const Vector2 screenSize = canvas.GetSize();
    const auto now = Clock::now();
    const bool authoritativeHealth = (!server.IsNull() && server.HasAuthority()) ||
        gameWrapper->IsInFreeplay() || gameWrapper->IsInCustomTraining();
    CarWrapper locallyHiddenCar = gameWrapper->GetLocalCar();
    const auto locallyHiddenAddress = carHideActive_ && !locallyHiddenCar.IsNull()
        ? static_cast<std::uintptr_t>(locallyHiddenCar.memory_address) : std::uintptr_t{0};
    for (auto car : cars)
    {
        // A hidden vehicle (e.g. RLMC independent camera mode) must not leave a floating HP bar.
        // Check the plugin's own hide state too because SDK visibility getters can lag SetHidden2.
        if (car.GetbHidden() != 0 || (locallyHiddenAddress != 0 &&
            static_cast<std::uintptr_t>(car.memory_address) == locallyHiddenAddress)) continue;
        const std::string key = car.GetOwnerName();
        float hp = 20.0f;
        {
            std::lock_guard<std::mutex> lock(minecraftCarHealthMutex_);
            auto& state = minecraftCarHealth_[key];
            if (authoritativeHealth && state.deathTriggered && state.resetAt != Clock::time_point{} && now >= state.resetAt)
                state = MinecraftCarHealthState{};
            if (authoritativeHealth && !state.deathTriggered && state.hp < 20.0f)
            {
                if (state.nextRegenerationAt == Clock::time_point{})
                    state.nextRegenerationAt = now + std::chrono::seconds(20);
                while (state.hp < 20.0f && now >= state.nextRegenerationAt)
                {
                    state.hp = std::min(20.0f, state.hp + 1.0f);
                    state.nextRegenerationAt += std::chrono::seconds(20);
                }
                if (state.hp >= 20.0f) state.nextRegenerationAt = Clock::time_point{};
            }
            hp = std::clamp(state.hp, 0.0f, 20.0f);
        }
        if (authoritativeHealth) PublishCarHealthSnapshot(car, hp, false);
        Vector world = car.GetLocation();
        world.Z += 120.0f;
        const Vector2F screen = canvas.ProjectF(world);
        if (screen.X < 0.0f || screen.Y < 0.0f || screen.X > screenSize.X || screen.Y > screenSize.Y)
            continue;
        const float left = screen.X - 32.0f;
        const float top = screen.Y - 16.0f;
        canvas.SetColor(static_cast<unsigned char>(18), static_cast<unsigned char>(18), static_cast<unsigned char>(18), static_cast<unsigned char>(210));
        canvas.SetPosition(Vector2F{left, top + 13.0f});
        canvas.FillBox(Vector2F{64.0f, 7.0f});
        if (hp >= 12.0f) canvas.SetColor(static_cast<unsigned char>(65), static_cast<unsigned char>(220), static_cast<unsigned char>(95), static_cast<unsigned char>(255));
        else if (hp >= 6.0f) canvas.SetColor(static_cast<unsigned char>(245), static_cast<unsigned char>(190), static_cast<unsigned char>(50), static_cast<unsigned char>(255));
        else canvas.SetColor(static_cast<unsigned char>(240), static_cast<unsigned char>(65), static_cast<unsigned char>(55), static_cast<unsigned char>(255));
        canvas.SetPosition(Vector2F{left + 1.0f, top + 14.0f});
        canvas.FillBox(Vector2F{62.0f * hp / 20.0f, 5.0f});
        canvas.SetColor(static_cast<unsigned char>(255), static_cast<unsigned char>(255), static_cast<unsigned char>(255), static_cast<unsigned char>(255));
        canvas.SetPosition(Vector2F{left - 2.0f, top - 1.0f});
        canvas.DrawString("HP " + std::to_string(static_cast<int>(std::ceil(hp))) + "/20", 1.15f, 1.15f, true);
    }
}

void RLMCViewProbe::SyncCenter()
{
    CaptureOriginalCameraPov();
    if (!EnsureCameraControlReady([this]() { SyncCenter(); }))
        return;

    if (!independentCameraActive_)
        EnableIndependentCamera();
    if (!independentCameraActive_)
        return;

    if (!carPhysicsDisabled_)
        DisableLocalCarPhysics();

    // Initial center view: origin of Rocket League arena, Steve's eye-height guess,
    // and Minecraft yaw=0 mapped to Rocket League yaw=90 degrees.
    independentCameraLocation_.X = 0.0f;
    independentCameraLocation_.Y = 0.0f;
    independentCameraLocation_.Z = static_cast<float>(kMinecraftEyeHeightBlocks * minecraftBlockToRLUnits_);
    independentCameraRotation_.Pitch = 0;
    independentCameraRotation_.Yaw = DegreesToRotatorUnits(90.0f);
    independentCameraRotation_.Roll = 0;
    independentCameraFov_ = originalPov_.FOV;

    {
        std::lock_guard<std::mutex> lock(minecraftPoseMutex_);
        haveMinecraftPose_ = false;
    }

    centerAwaitingPose_ = true;
    liveSyncActive_ = true;
    EnsureTickLoop();
    ClearBridgeCommands();
    QueueBridgeCommand("CENTER\n");
    QueueBridgeCommand("INPUT_MODE ON\n");

    std::ostringstream out;
    out << "[RLMC] Sync center requested. RL camera set to (0, 0, "
        << (kMinecraftEyeHeightBlocks * minecraftBlockToRLUnits_) << "); "
        << (bridgeConnected_.load() ? "CENTER + INPUT_MODE ON sent to connected Minecraft client." :
                                      "commands queued until Minecraft client connects.")
        << " Runtime scale=" << minecraftBlockToRLUnits_ << " RL-units/block."
        << " Minecraft server mod + Fabric API are required for authoritative teleport."
        << " Arena barriers are intentionally not created before scale calibration.";
    cvarManager->log(out.str());
}

void RLMCViewProbe::SyncStart()
{
    CaptureOriginalCameraPov();
    if (!EnsureCameraControlReady([this]() { SyncStart(); }))
        return;

    if (!independentCameraActive_)
        EnableIndependentCamera();
    if (!independentCameraActive_)
        return;

    if (!carPhysicsDisabled_)
        DisableLocalCarPhysics();

    liveSyncActive_ = true;
    centerAwaitingPose_ = false;
    PublishSteveRoleState(gameWrapper->GetLocalCar(), true);
    EnsureTickLoop();
    QueueBridgeCommand("INPUT_MODE ON\n");
    cvarManager->log(
        std::string("[RLMC] Live camera sync enabled. Minecraft input routing enabled. Bridge is ") +
        (bridgeConnected_.load() ? "connected." : "not connected yet; waiting for Minecraft."));
}

void RLMCViewProbe::SyncStop()
{
    // Cancel a pending first-time CameraControl load too; no delayed callback may re-enable sync.
    ++cameraControlRequestGeneration_;
    cameraControlLoadPending_ = false;
    const bool wasLiveSyncActive = liveSyncActive_;
    std::optional<CarWrapper> roleCar;
    if (gameWrapper) roleCar.emplace(gameWrapper->GetLocalCar());
    centerAwaitingPose_ = false;

    if (independentCameraActive_)
    {
        // DisableIndependentCamera queues INPUT_MODE OFF if live sync was active.
        DisableIndependentCamera();
    }
    else
    {
        liveSyncActive_ = false;
        ClearBridgeCommands();
        if (wasLiveSyncActive)
            QueueBridgeCommand("INPUT_MODE OFF\n");
        RestoreCameraControlCvars();
        RestoreOriginalCameraPov();
    }

    if (carPhysicsDisabled_)
        RestoreLocalCarPhysics();
    if (carHideActive_)
        ShowLocalCar();
    if (wasLiveSyncActive && roleCar.has_value() && !roleCar->IsNull()) PublishSteveRoleState(*roleCar, false);
    cvarManager->log("[RLMC] Minecraft camera sync stopped; local car and camera restored, input routing disabled; normal respawn requested.");
}

void RLMCViewProbe::LogSyncStatus()
{
    std::ostringstream out;
    out << "[RLMC] bridge=" << (bridgeConnected_.load() ? "connected" : "disconnected")
        << ", listener=" << (bridgeServerReady_.load() ? "ready" : "not-ready")
        << ", serverError=" << (bridgeServerFailed_.load() ? "yes" : "no")
        << ", liveSync=" << (liveSyncActive_ ? "on" : "off")
        << ", centerAwaitingPlayer=" << (centerAwaitingPose_ ? "yes" : "no")
        << ", posePackets=" << minecraftPosePackets_.load()
        << ", scale=" << minecraftBlockToRLUnits_ << " RL-units/block"
        << ", cameraMode=raw-latest (no prediction/interpolation/smoothing or image delay)"
        << ", Steve-height=" << (kSteveHeightBlocks * minecraftBlockToRLUnits_) << " RL-units"
        << ", ball-diameter=" << kBallDiameterRLUnits << " RL-units"
        << ", Steve/ball=" << ((kSteveHeightBlocks * minecraftBlockToRLUnits_) / kBallDiameterRLUnits) << "x"
        << ", camera-eye-height=" << (kMinecraftEyeHeightBlocks * minecraftBlockToRLUnits_) << " RL-units";

    MinecraftPose pose;
    if (TryGetMinecraftPose(pose))
    {
        const auto ageMs = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - pose.received).count();
        const double mappedX = (pose.x - 0.5) * minecraftBlockToRLUnits_;
        const double mappedY = (pose.z - 0.5) * minecraftBlockToRLUnits_;
        const double mappedZ = (pose.eyeY - pose.groundY) * minecraftBlockToRLUnits_;
        out << ", MC pos=(" << pose.x << ", " << pose.y << ", " << pose.z << ")"
            << ", eyeY=" << pose.eyeY << ", groundY=" << pose.groundY
            << ", MC yaw/pitch=(" << pose.yaw << ", " << pose.pitch << ")"
            << ", mapped camera target RL=(" << mappedX << ", " << mappedY << ", " << mappedZ << ")"
            << ", poseAgeMs=" << ageMs;
    }
    else
    {
        out << ", pose=unavailable/stale";
    }

    if (gameWrapper)
    {
        CameraWrapper camera = gameWrapper->GetCamera();
        if (!camera.IsNull())
        {
            const POV pov = camera.GetPOV();
            out << ", actual RL camera=(" << pov.location.X << ", " << pov.location.Y << ", " << pov.location.Z << ")"
                << ", camera rotation=(" << pov.rotation.Pitch << ", " << pov.rotation.Yaw << ", " << pov.rotation.Roll << ")";
        }
    }

    {
        std::lock_guard<std::mutex> lock(bridgeErrorMutex_);
        if (!bridgeServerError_.empty())
            out << ", error=" << bridgeServerError_;
    }
    cvarManager->log(out.str());
}

void RLMCViewProbe::SetSyncScale(std::vector<std::string> args)
{
    if (args.size() < 2)
    {
        std::ostringstream help;
        help << "[RLMC] Current scale=" << minecraftBlockToRLUnits_
             << " RL-units/block. Usage: rlmc_sync_scale <RL-units-per-block>. "
             << "Starting recommendation is 120 (Steve 1.18x ball height).";
        cvarManager->log(help.str());
        return;
    }

    double scale = 0.0;
    try
    {
        scale = std::stod(args[1]);
    }
    catch (...)
    {
        cvarManager->log("[RLMC] Invalid scale. Use: rlmc_sync_scale 120");
        return;
    }

    if (!std::isfinite(scale) || scale < 20.0 || scale > 500.0)
    {
        cvarManager->log("[RLMC] Scale must be between 20 and 500 Rocket League units per Minecraft block.");
        return;
    }

    minecraftBlockToRLUnits_ = scale;
    if (centerAwaitingPose_)
        independentCameraLocation_.Z = static_cast<float>(kMinecraftEyeHeightBlocks * minecraftBlockToRLUnits_);

    std::ostringstream out;
    out << "[RLMC] Scale set to " << minecraftBlockToRLUnits_ << " RL-units/block. "
        << "Steve model height estimate=" << (kSteveHeightBlocks * minecraftBlockToRLUnits_)
        << " RL units; ball diameter=" << kBallDiameterRLUnits
        << "; Steve/ball=" << ((kSteveHeightBlocks * minecraftBlockToRLUnits_) / kBallDiameterRLUnits)
        << "x; eye height=" << (kMinecraftEyeHeightBlocks * minecraftBlockToRLUnits_)
        << " RL units. No arena barriers were created.";
    cvarManager->log(out.str());
}

void RLMCViewProbe::StartBridgeServer()
{
    if (bridgeThread_.joinable())
        return;
    bridgeStop_.store(false);
    bridgeServerFailed_.store(false);
    bridgeServerReady_.store(false);
    {
        std::lock_guard<std::mutex> lock(bridgeErrorMutex_);
        bridgeServerError_.clear();
    }
    bridgeThread_ = std::thread([this]() { BridgeServerLoop(); });
}

void RLMCViewProbe::StopBridgeServer()
{
    bridgeStop_.store(true);
    if (bridgeThread_.joinable())
        bridgeThread_.join();
    bridgeConnected_.store(false);
    bridgeServerReady_.store(false);
}

void RLMCViewProbe::QueueBridgeCommand(const std::string& command)
{
    std::lock_guard<std::mutex> lock(bridgeCommandMutex_);
    bridgeCommands_.push(command);
}

void RLMCViewProbe::PublishSteveRoleState(CarWrapper car, bool enabled)
{
    if (car.IsNull()) return;
    const std::string owner = car.GetOwnerName();
    if (owner.empty() || owner.size() > 64) return;
    std::string encoded;
    static constexpr char hex[] = "0123456789abcdef";
    encoded.reserve(owner.size() * 2);
    for (unsigned char c : owner) { encoded.push_back(hex[c >> 4]); encoded.push_back(hex[c & 0x0f]); }
    minecraftSteveRoleNextSequence_ = (std::max)(minecraftSteveRoleNextSequence_ + 1, static_cast<std::uint64_t>(GetTickCount64()) * 1000u);
    const std::uint64_t sequence = minecraftSteveRoleNextSequence_;
    QueueBridgeCommand("STEVE_ROLE " + std::to_string(sequence) + " " + (enabled ? "1 " : "0 ") + encoded + "\n");
    if (enabled) lastSteveRoleHeartbeatAt_ = Clock::now();
    else lastSteveRoleHeartbeatAt_ = Clock::time_point{};
}

void RLMCViewProbe::ApplySteveRoleOverride(CarWrapper car, bool authoritative)
{
    if (car.IsNull()) return;
    const std::string owner = car.GetOwnerName();
    if (owner.empty()) return;
    if (!gameWrapper) return;
    CarWrapper local = gameWrapper->GetLocalCar();
    // The local Steve car is handled by the existing camera/physics save-and-restore path.
    if (!local.IsNull() && local.memory_address == car.memory_address)
    {
        bool pending = false;
        {
            std::lock_guard<std::mutex> lock(minecraftCarHealthMutex_);
            pending = minecraftSteveRespawnPending_.erase(owner) != 0;
        }
        if (pending && authoritative)
        {
            car.Demolish();
            WriteRLMCViewProbeDiagnostic("[RLMC-role] Local Steve role ended on host; car demolished to force the normal Rocket League respawn.");
        }
        return;
    }
    const auto address = static_cast<std::uintptr_t>(car.memory_address);
    bool enabled = false;
    bool respawnPending = false;
    {
        std::lock_guard<std::mutex> lock(minecraftCarHealthMutex_);
        enabled = minecraftSteveRoleOwners_.find(owner) != minecraftSteveRoleOwners_.end();
        respawnPending = minecraftSteveRespawnPending_.find(owner) != minecraftSteveRespawnPending_.end();
    }
    auto it = minecraftSteveCarOverrides_.find(address);
    if (it != minecraftSteveCarOverrides_.end() && it->second.owner != owner)
    {
        minecraftSteveCarOverrides_.erase(it);
        it = minecraftSteveCarOverrides_.end();
    }
    if (!enabled && it == minecraftSteveCarOverrides_.end())
    {
        if (respawnPending)
        {
            if (authoritative)
            {
                car.Demolish();
                WriteRLMCViewProbeDiagnostic("[RLMC-role] Steve role ended for " + owner + "; host requested normal demolition/respawn even though no local override snapshot remained.");
            }
            std::lock_guard<std::mutex> lock(minecraftCarHealthMutex_);
            minecraftSteveRespawnPending_.erase(owner);
        }
        return;
    }
    if (enabled)
    {
        if (it == minecraftSteveCarOverrides_.end())
        {
            SteveCarOverrideState saved{};
            saved.owner = owner;
            saved.originalHidden = car.GetbHidden() != 0;
            saved.collideActors = car.GetbCollideActors();
            saved.collideWorld = car.GetbCollideWorld();
            saved.collideComplex = car.GetbCollideComplex();
            saved.blockActors = car.GetbBlockActors();
            saved.collidesWithVehicles = car.GetbCollidesWithVehicles();
            saved.frozen = car.GetbFrozen() != 0;
            PrimitiveComponentWrapper component = car.GetCollisionComponent();
            saved.hadCollisionComponent = !component.IsNull();
            if (saved.hadCollisionComponent)
            {
                saved.componentCollideActors = component.GetCollideActors();
                saved.componentBlockActors = component.GetBlockActors();
                saved.componentBlockRigidBody = component.GetBlockRigidBody();
                saved.componentDisableAllRigidBody = component.GetbDisableAllRigidBody() != 0;
            }
            it = minecraftSteveCarOverrides_.emplace(address, saved).first;
        }
        car.SetHidden2(1UL);
        car.SetbCollideActors(0UL); car.SetbCollideWorld(0UL); car.SetbCollideComplex(0UL);
        car.SetbBlockActors(0UL); car.SetbCollidesWithVehicles(0UL);
        PrimitiveComponentWrapper component = car.GetCollisionComponent();
        if (!component.IsNull())
        {
            component.SetCollideActors(0UL); component.SetBlockActors(0UL);
            component.SetBlockRigidBody(0UL); component.SetbDisableAllRigidBody(1UL);
        }
        if (car.GetbFrozen() == 0) car.SetFrozen(1UL);
        return;
    }
    if (it == minecraftSteveCarOverrides_.end()) return;
    const SteveCarOverrideState saved = it->second;
    car.SetHidden2(saved.originalHidden ? 1UL : 0UL);
    car.SetbCollideActors(saved.collideActors); car.SetbCollideWorld(saved.collideWorld);
    car.SetbCollideComplex(saved.collideComplex); car.SetbBlockActors(saved.blockActors);
    car.SetbCollidesWithVehicles(saved.collidesWithVehicles);
    PrimitiveComponentWrapper component = car.GetCollisionComponent();
    if (saved.hadCollisionComponent && !component.IsNull())
    {
        component.SetCollideActors(saved.componentCollideActors);
        component.SetBlockActors(saved.componentBlockActors);
        component.SetBlockRigidBody(saved.componentBlockRigidBody);
        component.SetbDisableAllRigidBody(saved.componentDisableAllRigidBody ? 1UL : 0UL);
    }
    car.SetFrozen(saved.frozen ? 1UL : 0UL);
    minecraftSteveCarOverrides_.erase(it);
    if (respawnPending)
    {
        if (authoritative)
        {
            car.Demolish();
            WriteRLMCViewProbeDiagnostic("[RLMC-role] Steve role ended for " + owner + "; host restored car state and triggered a normal demolition/respawn.");
        }
        std::lock_guard<std::mutex> lock(minecraftCarHealthMutex_);
        minecraftSteveRespawnPending_.erase(owner);
    }
}

void RLMCViewProbe::PublishCarHealthSnapshot(CarWrapper car, float hp, bool steveMode)
{
    if (car.IsNull() || !bridgeConnected_.load(std::memory_order_acquire)) return;
    if (!gameWrapper) return;
    ServerWrapper server = gameWrapper->GetGameEventAsServer();
    const bool authoritative = (!server.IsNull() && server.HasAuthority()) ||
        (gameWrapper && (gameWrapper->IsInFreeplay() || gameWrapper->IsInCustomTraining()));
    if (!authoritative) return;
    const std::string owner = car.GetOwnerName();
    if (owner.empty() || owner.size() > 64) return;
    hp = std::clamp(hp, 0.0f, 20.0f);
    const auto now = Clock::now();
    std::lock_guard<std::mutex> lock(minecraftCarHealthMutex_);
    auto& published = minecraftCarHealthPublish_[owner];
    const bool changed = published.hp < 0.0f || std::fabs(published.hp - hp) >= 0.01f;
    const bool heartbeat = published.sent == Clock::time_point{} || now - published.sent >= std::chrono::seconds(1);
    if (!changed && !heartbeat) return;
    published.sequence = (std::max)(published.sequence + 1, static_cast<std::uint64_t>(GetTickCount64()) * 1000u);
    published.hp = hp;
    published.sent = now;
    static constexpr char hex[] = "0123456789abcdef";
    std::string encoded;
    encoded.reserve(owner.size() * 2);
    for (unsigned char c : owner) { encoded.push_back(hex[c >> 4]); encoded.push_back(hex[c & 0x0f]); }
    std::ostringstream command;
    command << "CAR_STATE " << published.sequence << " " << hp << " " << (steveMode ? 1 : 0)
            << " " << encoded << "\n";
    QueueBridgeCommand(command.str());
}

void RLMCViewProbe::ClearBridgeCommands()
{
    std::lock_guard<std::mutex> lock(bridgeCommandMutex_);
    std::queue<std::string> empty;
    bridgeCommands_.swap(empty);
}

bool RLMCViewProbe::TryGetMinecraftPose(MinecraftPose& pose)
{
    std::lock_guard<std::mutex> lock(minecraftPoseMutex_);
    if (!haveMinecraftPose_)
        return false;
    if (Clock::now() - latestMinecraftPose_.received > std::chrono::milliseconds(1000))
        return false;
    pose = latestMinecraftPose_;
    return true;
}

void RLMCViewProbe::HandleBridgeLine(const std::string& line)
{
    std::istringstream input(line);
    std::string type;
    input >> type;
    if (type == "STEVE_ROLE")
    {
        std::uint64_t sequence = 0;
        int enabled = 0;
        std::string encodedOwner;
        if (!(input >> sequence >> enabled >> encodedOwner) || sequence == 0 ||
            (enabled != 0 && enabled != 1) || encodedOwner.empty() || encodedOwner.size() > 128 ||
            (encodedOwner.size() & 1u) != 0u) return;
        std::string owner;
        owner.reserve(encodedOwner.size() / 2);
        auto hexValue = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        for (std::size_t i = 0; i < encodedOwner.size(); i += 2)
        {
            const int hi = hexValue(encodedOwner[i]);
            const int lo = hexValue(encodedOwner[i + 1]);
            if (hi < 0 || lo < 0) return;
            owner.push_back(static_cast<char>((hi << 4) | lo));
        }
        if (owner.empty() || owner.size() > 64) return;
        std::lock_guard<std::mutex> lock(minecraftCarHealthMutex_);
        auto& lastSequence = minecraftSteveRoleReceiveSequence_[owner];
        if (sequence <= lastSequence) return;
        lastSequence = sequence;
        if (enabled != 0) minecraftSteveRoleOwners_.insert(owner);
        else
        {
            minecraftSteveRoleOwners_.erase(owner);
            minecraftSteveRespawnPending_.insert(owner);
        }
        return;
    }
    if (type == "CAR_STATE")
    {
        std::uint64_t sequence = 0;
        float hp = 20.0f;
        int steveMode = 0;
        std::string encodedOwner;
        if (!(input >> sequence >> hp >> steveMode >> encodedOwner) || sequence == 0 ||
            !std::isfinite(hp) || hp < 0.0f || hp > 20.0f || (steveMode != 0 && steveMode != 1) ||
            encodedOwner.empty() || encodedOwner.size() > 128 || (encodedOwner.size() & 1u) != 0u) return;
        std::string owner;
        owner.reserve(encodedOwner.size() / 2);
        auto hexValue = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        for (std::size_t i = 0; i < encodedOwner.size(); i += 2)
        {
            const int hi = hexValue(encodedOwner[i]);
            const int lo = hexValue(encodedOwner[i + 1]);
            if (hi < 0 || lo < 0) return;
            owner.push_back(static_cast<char>((hi << 4) | lo));
        }
        if (owner.empty() || owner.size() > 64) return;
        std::lock_guard<std::mutex> lock(minecraftCarHealthMutex_);
        auto& lastSequence = minecraftCarHealthReceiveSequence_[owner];
        if (sequence <= lastSequence) return;
        lastSequence = sequence;
        auto& state = minecraftCarHealth_[owner];
        state.hp = hp;
        state.deathTriggered = hp <= 0.0f;
        state.resetAt = state.deathTriggered ? Clock::now() + std::chrono::seconds(4) : Clock::time_point{};
        state.nextRegenerationAt = Clock::time_point{};
        return;
    }
    if (type == "EXPLOSION")
    {
        double x = 0.0, y = 0.0, z = 0.0;
        float radiusBlocks = 0.0f;
        if (input >> x >> y >> z >> radiusBlocks)
            QueueMinecraftExplosion(x, y, z, radiusBlocks);
        return;
    }
    if (type == "ARROW")
    {
        double fromX = 0.0, fromY = 0.0, fromZ = 0.0;
        double toX = 0.0, toY = 0.0, toZ = 0.0;
        float damage = 2.0f;
        int shooterEntityId = -1, projectileEntityId = -1;
        if (input >> fromX >> fromY >> fromZ >> toX >> toY >> toZ >> damage >> shooterEntityId >> projectileEntityId)
            QueueMinecraftArrowSegment(fromX, fromY, fromZ, toX, toY, toZ, damage, shooterEntityId, projectileEntityId);
        return;
    }
    if (type == "STEVE_ATTACK" || type == "STEVE_SPEAR")
    {
        double x = 0.0, y = 0.0, z = 0.0, dx = 0.0, dy = 0.0, dz = 0.0;
        float damage = 1.0f;
        int knockback = 0, entityId = -1;
        if (!(input >> x >> y >> z >> dx >> dy >> dz >> damage >> knockback >> entityId)) return;
        float kineticMultiplier = 0.0f;
        float attackerForwardSpeed = 0.0f;
        if (type == "STEVE_SPEAR")
        {
            if (!(input >> kineticMultiplier >> attackerForwardSpeed))
            {
                // Compatibility with a v0.2.43.2/0.2.43.3 client still sending the old spear frame.
                input.clear();
                kineticMultiplier = 0.0f;
                attackerForwardSpeed = 0.0f;
            }
        }
        QueueMinecraftSteveAttack(x, y, z, dx, dy, dz, damage, knockback, entityId,
                                  type == "STEVE_SPEAR", kineticMultiplier, attackerForwardSpeed);
        return;
    }
    if (type == "SPRINT")
    {
        // Legacy message kept for compatibility only. Sprint FOV is computed by Minecraft's
        // GameRenderer and returned as MC_FOV_V; no Rocket League-side offset is applied.
        return;
    }
    if (type == "MC_FOV_V")
    {
        float verticalFov = -1.0f;
        float aspect = 16.0f / 9.0f;
        if (!(input >> verticalFov >> aspect) || !std::isfinite(verticalFov) ||
            !std::isfinite(aspect) || verticalFov < 20.0f || verticalFov > 150.0f ||
            aspect < 0.2f || aspect > 8.0f)
            return;
        minecraftEffectiveVerticalFov_.store(verticalFov, std::memory_order_release);
        minecraftEffectiveFovAspect_.store(aspect, std::memory_order_release);
        const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            Clock::now().time_since_epoch()).count();
        minecraftEffectiveFovReceivedMs_.store(nowMs, std::memory_order_release);
        return;
    }
    if (type != "POSE") return;

    MinecraftPose pose;
    if (!(input >> pose.x >> pose.y >> pose.z >> pose.eyeY >> pose.groundY >> pose.yaw >> pose.pitch))
        return;
    if (!std::isfinite(pose.x) || !std::isfinite(pose.y) || !std::isfinite(pose.z) ||
        !std::isfinite(pose.eyeY) || !std::isfinite(pose.groundY) ||
        !std::isfinite(pose.yaw) || !std::isfinite(pose.pitch))
        return;

    pose.received = Clock::now();
    {
        std::lock_guard<std::mutex> lock(minecraftPoseMutex_);
        latestMinecraftPose_ = pose; // overwrite with the newest raw pose; no history is retained
        haveMinecraftPose_ = true;
    }
    minecraftPosePackets_.fetch_add(1);
}

void RLMCViewProbe::BridgeServerLoop()
{
    WSADATA wsaData{};
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
    {
        std::lock_guard<std::mutex> lock(bridgeErrorMutex_);
        bridgeServerError_ = "WSAStartup failed";
        bridgeServerFailed_.store(true);
        return;
    }

    SOCKET listenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSocket == INVALID_SOCKET)
    {
        std::lock_guard<std::mutex> lock(bridgeErrorMutex_);
        bridgeServerError_ = "socket() failed: " + std::to_string(WSAGetLastError());
        bridgeServerFailed_.store(true);
        WSACleanup();
        return;
    }

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(kBridgePort);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); // Only local machine can connect.

    u_long nonBlocking = 1;
    ioctlsocket(listenSocket, FIONBIO, &nonBlocking);
    if (bind(listenSocket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR ||
        listen(listenSocket, 4) == SOCKET_ERROR)
    {
        std::lock_guard<std::mutex> lock(bridgeErrorMutex_);
        bridgeServerError_ = "bind/listen failed: " + std::to_string(WSAGetLastError());
        bridgeServerFailed_.store(true);
        closesocket(listenSocket);
        WSACleanup();
        return;
    }

    bridgeServerReady_.store(true);
    SOCKET clientSocket = INVALID_SOCKET;
    std::string inputBuffer;
    std::string pendingOutput;

    while (!bridgeStop_.load())
    {
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(listenSocket, &readSet);
        if (clientSocket != INVALID_SOCKET)
            FD_SET(clientSocket, &readSet);

        timeval timeout{};
        timeout.tv_sec = 0;
        timeout.tv_usec = 5000; // Poll often enough to consume the 60 Hz Minecraft pose stream.
        const int selected = select(0, &readSet, nullptr, nullptr, &timeout);
        if (selected == SOCKET_ERROR)
        {
            if (bridgeStop_.load())
                break;
            continue;
        }

        if (FD_ISSET(listenSocket, &readSet))
        {
            sockaddr_in clientAddress{};
            int clientLength = sizeof(clientAddress);
            SOCKET accepted = accept(listenSocket, reinterpret_cast<sockaddr*>(&clientAddress), &clientLength);
            if (accepted != INVALID_SOCKET)
            {
                if (clientSocket != INVALID_SOCKET)
                {
                    shutdown(clientSocket, SD_BOTH);
                    closesocket(clientSocket);
                }
                clientSocket = accepted;
                ioctlsocket(clientSocket, FIONBIO, &nonBlocking);
                BOOL noDelay = TRUE;
                setsockopt(clientSocket, IPPROTO_TCP, TCP_NODELAY,
                    reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
                inputBuffer.clear();
                pendingOutput.clear();
                {
                    std::lock_guard<std::mutex> lock(minecraftPoseMutex_);
                    haveMinecraftPose_ = false;
                }
                bridgeConnected_.store(true);
                bridgeServerFailed_.store(false);
            }
        }

        if (clientSocket != INVALID_SOCKET && FD_ISSET(clientSocket, &readSet))
        {
            char buffer[2048];
            const int received = recv(clientSocket, buffer, sizeof(buffer), 0);
            if (received == 0)
            {
                shutdown(clientSocket, SD_BOTH);
                closesocket(clientSocket);
                clientSocket = INVALID_SOCKET;
                bridgeConnected_.store(false);
                std::lock_guard<std::mutex> lock(minecraftPoseMutex_);
                haveMinecraftPose_ = false;
                inputBuffer.clear();
                pendingOutput.clear();
            }
            else if (received > 0)
            {
                inputBuffer.append(buffer, buffer + received);
                std::size_t newline = std::string::npos;
                while ((newline = inputBuffer.find('\n')) != std::string::npos)
                {
                    std::string line = inputBuffer.substr(0, newline);
                    if (!line.empty() && line.back() == '\r')
                        line.pop_back();
                    HandleBridgeLine(line);
                    inputBuffer.erase(0, newline + 1);
                }
            }
            else if (WSAGetLastError() != WSAEWOULDBLOCK)
            {
                shutdown(clientSocket, SD_BOTH);
                closesocket(clientSocket);
                clientSocket = INVALID_SOCKET;
                bridgeConnected_.store(false);
                std::lock_guard<std::mutex> lock(minecraftPoseMutex_);
                haveMinecraftPose_ = false;
                inputBuffer.clear();
                pendingOutput.clear();
            }
        }

        if (clientSocket != INVALID_SOCKET && pendingOutput.empty())
        {
            std::lock_guard<std::mutex> lock(bridgeCommandMutex_);
            if (!bridgeCommands_.empty())
            {
                pendingOutput = std::move(bridgeCommands_.front());
                bridgeCommands_.pop();
            }
        }

        if (clientSocket != INVALID_SOCKET && !pendingOutput.empty())
        {
            const int sent = send(clientSocket, pendingOutput.c_str(),
                static_cast<int>(pendingOutput.size()), 0);
            if (sent > 0)
                pendingOutput.erase(0, static_cast<std::size_t>(sent));
            else if (sent == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK)
            {
                shutdown(clientSocket, SD_BOTH);
                closesocket(clientSocket);
                clientSocket = INVALID_SOCKET;
                bridgeConnected_.store(false);
                pendingOutput.clear();
            }
        }
    }

    if (clientSocket != INVALID_SOCKET)
    {
        shutdown(clientSocket, SD_BOTH);
        closesocket(clientSocket);
    }
    closesocket(listenSocket);
    bridgeConnected_.store(false);
    bridgeServerReady_.store(false);
    WSACleanup();
}

void RLMCViewProbe::LogStatus()
{
    if (!gameWrapper)
        return;

    CameraWrapper camera = gameWrapper->GetCamera();
    CarWrapper car = gameWrapper->GetLocalCar();
    const bool cvarsAvailable = CameraControlCvarsAvailable();

    std::ostringstream out;
    out << "[RLMC] cameraTest=" << (cameraTestActive_ ? "on" : "off")
        << ", independentCamera=" << (independentCameraActive_ ? "on" : "off")
        << ", carHide=" << (carHideActive_ ? "on" : "off")
        << ", carPhysicsOverride=" << (carPhysicsDisabled_ ? "on" : "off")
        << ", CameraControlCvars=" << (cvarsAvailable ? "available" : "MISSING")
        << ", ClampPOV hook calls=" << cameraClampHookCalls_;

    if (!camera.IsNull())
    {
        const POV pov = camera.GetPOV();
        out << ", cameraState=" << camera.GetCameraState()
            << ", pov.location=(" << pov.location.X << ", " << pov.location.Y << ", " << pov.location.Z << ")"
            << ", pov.rotation=(" << pov.rotation.Pitch << ", " << pov.rotation.Yaw << ", " << pov.rotation.Roll << ")";
    }
    else
    {
        out << ", camera=null";
    }

    if (!car.IsNull())
        out << ", carHidden=" << (car.GetbHidden() != 0 ? "yes" : "no")
            << ", carFrozen=" << (car.GetbFrozen() != 0 ? "yes" : "no");
    else
        out << ", car=null";

    cvarManager->log(out.str());
}

void RLMCViewProbe::EnsureTickLoop()
{
    if (timerScheduled_ || !alive_ || !alive_->load() ||
        (!carHideActive_ && !carPhysicsDisabled_ && !liveSyncActive_ && !independentCameraActive_ &&
         !geometryTestPublisherActive_ && !minecraftCollisionEnabled_.load(std::memory_order_acquire) &&
         !minecraftCollisionRequested_.load(std::memory_order_acquire) &&
         !minecraftCombatTickRequested_.load(std::memory_order_acquire) && !fovSyncEnabled_))
    {
        return;
    }

    timerScheduled_ = true;
    const auto lifetime = alive_;

    gameWrapper->SetTimeout([this, lifetime](GameWrapper* gw)
    {
        if (!lifetime || !lifetime->load())
            return;

        timerScheduled_ = false;
        Tick(gw);

        // Isolate the previous geometry packet crash report with a one-shot camera sample. In diagnostic mode,
        // deliberately stop after this single camera sample rather than rescheduling the 16 ms loop.
        // Other already-active features keep their normal timer if they need it.
        if (geometryTestOneShotDiagnostic_ && geometryTestPublisherActive_)
        {
            geometryTestPublisherActive_ = false;
            geometryTestOneShotDiagnostic_ = false;
            WriteRLMCViewProbeDiagnostic("[tick] one-shot diagnostic completed; recurring RMG1 timer intentionally not rescheduled.");
        }

        if (carHideActive_ || carPhysicsDisabled_ || liveSyncActive_ || independentCameraActive_ ||
            geometryTestPublisherActive_ || minecraftCollisionEnabled_.load(std::memory_order_acquire) ||
            minecraftCollisionRequested_.load(std::memory_order_acquire) || minecraftCombatTickRequested_.load(std::memory_order_acquire) || fovSyncEnabled_)
            EnsureTickLoop();
        else
            WriteRLMCViewProbeDiagnostic("[tick] no other plugin feature requires timer rescheduling.");
    }, kTickSeconds);
}

void RLMCViewProbe::UpdateMinecraftEffectiveFov(GameWrapper* gw)
{
    if (!gw || !fovSyncEnabled_) return;
    const auto receivedMs = minecraftEffectiveFovReceivedMs_.load(std::memory_order_acquire);
    if (receivedMs <= 0) return;
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        Clock::now().time_since_epoch()).count();
    if (nowMs - receivedMs > 1500) return; // Don't apply stale FOV after Minecraft's render stream pauses.

    const float verticalFov = minecraftEffectiveVerticalFov_.load(std::memory_order_acquire);
    const float aspect = minecraftEffectiveFovAspect_.load(std::memory_order_acquire);
    if (!std::isfinite(verticalFov) || !std::isfinite(aspect) ||
        verticalFov < 20.0f || verticalFov > 150.0f || aspect < 0.2f || aspect > 8.0f)
        return;

    const float halfVerticalRadians = verticalFov * (kPi / 360.0f);
    const float horizontalFov = 2.0f * std::atan(std::tan(halfVerticalRadians) * aspect) * (180.0f / kPi);
    if (!std::isfinite(horizontalFov) || horizontalFov < 30.0f || horizontalFov > 170.0f)
        return;

    CameraWrapper camera = gw->GetCamera();
    if (camera.IsNull()) return;
    POV pov = camera.GetPOV();
    if (!std::isfinite(pov.FOV) || pov.FOV < 20.0f || pov.FOV > 170.0f) return;

    // Capture the original Rocket League/profile base before the first Minecraft effective-FOV
    // sample can overwrite CameraWrapper::FOV. Otherwise, if Minecraft is already sprinting on
    // connect, the first +7-ish vanilla projection would accidentally become the next base FOV.
    if (synchronizedBaseFov_ < 30.0f || synchronizedBaseFov_ > 150.0f)
    {
        synchronizedBaseFov_ = pov.FOV;
        WriteRLMCViewProbeDiagnostic("[fov-sync] captured Rocket League base horizontal FOV=" +
            std::to_string(synchronizedBaseFov_) + " deg before applying Minecraft effective-FOV feedback.");
    }

    // Keep CameraControl's desired FOV and the active camera in lockstep. Input is the real
    // vanilla projection FOV, not a synthetic sprint state or fixed degree offset.
    if (liveSyncActive_ || independentCameraActive_ || cameraTestActive_)
        independentCameraFov_ = horizontalFov;

    if (std::fabs(pov.FOV - horizontalFov) > 0.05f)
    {
        pov.FOV = horizontalFov;
        camera.SetPOV(pov);
    }
    if (lastAppliedMinecraftHorizontalFov_ < 0.0f ||
        std::fabs(lastAppliedMinecraftHorizontalFov_ - horizontalFov) >= 0.25f)
    {
        lastAppliedMinecraftHorizontalFov_ = horizontalFov;
        WriteRLMCViewProbeDiagnostic("[fov-sync] Minecraft effective vertical FOV=" + std::to_string(verticalFov) +
            " deg at aspect=" + std::to_string(aspect) + " -> Rocket League horizontal FOV=" +
            std::to_string(horizontalFov) + " deg; sourced from vanilla GameRenderer, no synthetic sprint offset.");
    }
}

void RLMCViewProbe::UpdateKickoffFreeze(GameWrapper* gw)
{
    if (!gw || !bridgeConnected_.load(std::memory_order_acquire)) return;
    ServerWrapper server = gw->GetGameEventAsServer();
    if (server.IsNull()) server = gw->GetCurrentGameState();
    if (server.IsNull()) { kickoffArmed_ = true; return; }
    BallWrapper ball = server.GetBall();
    if (ball.IsNull()) { kickoffArmed_ = true; return; }

    const Vector ballLocation = ball.GetLocation();
    const Vector ballVelocity = ball.GetVelocity();
    const float ballRadiusSquared = ballLocation.X * ballLocation.X + ballLocation.Y * ballLocation.Y;
    const float ballSpeedSquared = ballVelocity.X * ballVelocity.X + ballVelocity.Y * ballVelocity.Y + ballVelocity.Z * ballVelocity.Z;
    // Leaving the kickoff circle rearms the next kickoff (including after a goal/replay reset).
    if (ballRadiusSquared > 450.0f * 450.0f || ballSpeedSquared > 140.0f * 140.0f)
    {
        kickoffArmed_ = true;
        return;
    }
    if (!kickoffArmed_) return;

    const auto now = Clock::now();
    if (lastKickoffLockSent_ != Clock::time_point{} && now - lastKickoffLockSent_ < std::chrono::seconds(6))
        return;
    CarWrapper car = gw->GetLocalCar();
    if (car.IsNull()) return;
    const Vector carLocation = car.GetLocation();
    const Vector carVelocity = car.GetVelocity();
    const float carRadius = std::sqrt(carLocation.X * carLocation.X + carLocation.Y * carLocation.Y);
    const float carSpeedSquared = carVelocity.X * carVelocity.X + carVelocity.Y * carVelocity.Y + carVelocity.Z * carVelocity.Z;
    // Avoid mistaking a dead ball in the middle of ordinary play for kickoff: a kickoff car is
    // on its own half, several thousand RL units from center, and both car and ball are settled.
    if (carRadius < 2800.0f || carRadius > 6500.0f || carSpeedSquared > 100.0f * 100.0f)
        return;
    MinecraftPose pose{};
    if (!TryGetMinecraftPose(pose)) return;

    const auto balance = BalanceSnapshot();
    const double mcX = 0.5 + static_cast<double>(carLocation.X) / kMinecraftCollisionScale;
    const double mcZ = 0.5 + static_cast<double>(carLocation.Y) / kMinecraftCollisionScale;
    if (!std::isfinite(mcX) || !std::isfinite(mcZ) || std::fabs(mcX) > 64.0 || std::fabs(mcZ) > 64.0)
        return;
    std::ostringstream command;
    command << "KICKOFF_LOCK " << mcX << " " << mcZ << " " << balance.kickoffLockTicks << "\n";
    QueueBridgeCommand(command.str());
    kickoffArmed_ = false;
    lastKickoffLockSent_ = now;
    const std::string detail = "[RLMC-kickoff] lock requested for Steve at MC gate=(" +
        std::to_string(mcX) + "," + std::to_string(mcZ) + "), ticks=" +
        std::to_string(balance.kickoffLockTicks) + ", carRL=(" + std::to_string(carLocation.X) + "," +
        std::to_string(carLocation.Y) + ").";
    WriteRLMCViewProbeDiagnostic(detail);
    if (cvarManager) cvarManager->log(detail);
}

void RLMCViewProbe::Tick(GameWrapper* gw)
{
    if (!gw)
        return;

    UpdateKickoffFreeze(gw);
    UpdateMinecraftEffectiveFov(gw);
    ServerWrapper roleServer = gw->GetGameEventAsServer();
    if (roleServer.IsNull()) roleServer = gw->GetCurrentGameState();
    const bool roleAuthority = (!roleServer.IsNull() && roleServer.HasAuthority()) ||
        gw->IsInFreeplay() || gw->IsInCustomTraining();
    if (!roleServer.IsNull())
    {
        const auto gameEventAddress = static_cast<std::uintptr_t>(roleServer.memory_address);
        if (minecraftHealthGameEventAddress_ != 0 && gameEventAddress != minecraftHealthGameEventAddress_)
        {
            std::lock_guard<std::mutex> lock(minecraftCarHealthMutex_);
            minecraftCarHealth_.clear();
            for (auto& entry : minecraftCarHealthPublish_)
            {
                entry.second.hp = -1.0f;
                entry.second.sent = Clock::time_point{};
            }
            WriteRLMCViewProbeDiagnostic("[RLMC-health] new Rocket League game event detected; per-match car HP state reset to 20 and will be republished.");
        }
        minecraftHealthGameEventAddress_ = gameEventAddress;
    }
    if (!roleServer.IsNull())
    {
        auto roleCars = roleServer.GetCars();
        std::unordered_set<std::uintptr_t> liveCarAddresses;
        for (int i = 0; i < roleCars.Count(); ++i)
        {
            CarWrapper roleCar = roleCars.Get(i);
            if (!roleCar.IsNull()) liveCarAddresses.insert(static_cast<std::uintptr_t>(roleCar.memory_address));
            ApplySteveRoleOverride(roleCar, roleAuthority);
        }
        for (auto it = minecraftSteveCarOverrides_.begin(); it != minecraftSteveCarOverrides_.end(); )
        {
            if (liveCarAddresses.find(it->first) == liveCarAddresses.end()) it = minecraftSteveCarOverrides_.erase(it);
            else ++it;
        }
    }
    else
        ApplySteveRoleOverride(gw->GetLocalCar(), false);
    if (liveSyncActive_ && bridgeConnected_.load(std::memory_order_acquire))
    {
        const auto now = Clock::now();
        if (lastSteveRoleHeartbeatAt_ == Clock::time_point{} || now - lastSteveRoleHeartbeatAt_ >= std::chrono::seconds(1))
            PublishSteveRoleState(gw->GetLocalCar(), true);
    }

    // Combat/health is independent of the opt-in mesh-collision switch so TNT and Steve
    // attacks still work when a player toggles terrain collision off.
    ProcessMinecraftCombat(gw);

    CarWrapper collisionCar = gw->GetLocalCar();
    if (minecraftCollisionEnabled_.load(std::memory_order_acquire))
    {
        if (collisionCar.IsNull())
        {
            // Goal replay/reset temporarily removes the local car. Keep the user's requested
            // collision state armed and clear trajectory histories so the next car starts clean.
            if (!minecraftCollisionSuspendedForGoal_)
            {
                havePreviousMinecraftBallPosition_ = false;
                previousMinecraftBallBlockContacts_.clear();
                minecraftCarCollisionHistory_.clear();
                lastMinecraftCollisionBallPhysicsFrame_ = -1;
                lastMinecraftCollisionCarPhysicsFrame_ = -1;
                minecraftCollisionSuspendedForGoal_ = true;
                WriteRLMCViewProbeDiagnostic("[RLCX] local car temporarily unavailable (goal/replay); collision request retained.");
            }
        }
        else if (minecraftCollisionSuspendedForGoal_)
        {
            havePreviousMinecraftBallPosition_ = false;
            previousMinecraftBallBlockContacts_.clear();
            minecraftCarCollisionHistory_.clear();
            lastMinecraftCollisionBallPhysicsFrame_ = -1;
            lastMinecraftCollisionCarPhysicsFrame_ = -1;
            minecraftCollisionSuspendedForGoal_ = false;
            WriteRLMCViewProbeDiagnostic("[RLCX] local car returned; Minecraft collision resumed without manual toggle.");
        }
    }

    // If the geometry sender disconnected during a goal or map transition, automatically
    // restore collision once a fresh stream and fresh geometry are both available.
    if (minecraftCollisionRequested_.load(std::memory_order_acquire) &&
        !minecraftCollisionEnabled_.load(std::memory_order_acquire) &&
        minecraftCollisionServerRunning_.load(std::memory_order_acquire) &&
        minecraftCollisionClientConnected_.load(std::memory_order_acquire))
    {
        bool geometryReady = false;
        {
            std::lock_guard<std::mutex> lock(minecraftCollisionMutex_);
            bool hasTriangles = false;
            for (const auto& section : minecraftCollisionSections_)
            {
                for (const auto& block : section.second.blocks)
                    if (block && !block->triangles.empty()) { hasTriangles = true; break; }
                if (hasTriangles) break;
            }
            geometryReady = hasTriangles || !minecraftCollisionLivingEntities_.empty();
        }
        if (geometryReady) EnableMinecraftCollision(false);
    }

    if (fovSyncEnabled_)
    {
        if (!bridgeConnected_.load(std::memory_order_acquire))
        {
            lastSentRocketLeagueFov_ = -1.0f;
            lastLoggedMinecraftFov_ = -1;
            lastFovSyncSent_ = Clock::time_point{};
        }
        else
        {
            if (HasPlayableWorld(gw))
            {
                CameraWrapper fovCamera = gw->GetCamera();
                if (!fovCamera.IsNull())
                {
                    const POV fovPov = fovCamera.GetPOV();
                    const auto now = Clock::now();
                    const auto receivedMs = minecraftEffectiveFovReceivedMs_.load(std::memory_order_acquire);
                    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
                    const bool mcFeedbackFresh = receivedMs > 0 && nowMs - receivedMs <= 1500;
                    // Capture RL profile/base FOV before Minecraft starts feeding effective (sprint/effect)
                    // FOV back. Never feed effective FOV back as the next base; that creates positive feedback.
                    if (synchronizedBaseFov_ < 30.0f || synchronizedBaseFov_ > 150.0f)
                        synchronizedBaseFov_ = fovPov.FOV;
                    else if (!mcFeedbackFresh && lastAppliedMinecraftHorizontalFov_ > 0.0f &&
                             std::fabs(fovPov.FOV - lastAppliedMinecraftHorizontalFov_) > 0.5f)
                        synchronizedBaseFov_ = fovPov.FOV; // accept an external/profile change after MC feedback stops.

                    const int mcVerticalFov = RocketLeagueHorizontalFovToMinecraftVerticalFov(synchronizedBaseFov_);
                    const bool heartbeatDue = lastFovSyncSent_ == Clock::time_point{} ||
                        now - lastFovSyncSent_ >= std::chrono::milliseconds(1000);
                    const bool sourceFovChanged = lastSentRocketLeagueFov_ < 0.0f ||
                        std::fabs(synchronizedBaseFov_ - lastSentRocketLeagueFov_) > 0.01f;
                    if (mcVerticalFov >= 30 && (sourceFovChanged || heartbeatDue))
                    {
                        QueueBridgeCommand("RL_FOV_H " + std::to_string(static_cast<int>(std::lround(synchronizedBaseFov_))) + "\n");
                        lastSentRocketLeagueFov_ = synchronizedBaseFov_;
                        lastFovSyncSent_ = now;
                        if (mcVerticalFov != lastLoggedMinecraftFov_)
                        {
                            WriteRLMCViewProbeDiagnostic("[fov-sync] Rocket League base horizontal FOV=" + std::to_string(synchronizedBaseFov_) +
                                " deg -> Minecraft base vertical FOV=" + std::to_string(mcVerticalFov) +
                                " deg at 16:9; vanilla FOV effects stay enabled and effective MC FOV returns via MC_FOV_V.");
                            lastLoggedMinecraftFov_ = mcVerticalFov;
                        }
                    }
                }
            }
            else
            {
                lastSentRocketLeagueFov_ = -1.0f;
                lastLoggedMinecraftFov_ = -1;
                lastFovSyncSent_ = Clock::time_point{};
            }
        }
    }

    if (geometryTestPublisherActive_)
    {
        ++geometryTestTickCount_;
        const bool traceTick = geometryTestTickCount_ <= 5;
        if (traceTick) WriteRLMCViewProbeDiagnostic("[tick " + std::to_string(geometryTestTickCount_) + "] entered.");

        CarWrapper activeCar = gw->GetLocalCar();
        CameraWrapper camera = gw->GetCamera();
        const bool worldActive = !activeCar.IsNull() && !camera.IsNull();
        if (traceTick)
        {
            std::ostringstream state;
            state << "[tick " << geometryTestTickCount_ << "] playableWorld=" << (worldActive ? "true" : "false")
                  << ", localCarNull=" << (activeCar.IsNull() ? "true" : "false")
                  << ", cameraNull=" << (camera.IsNull() ? "true" : "false")
                  << ". Render output is suppressed whenever the local field car or game camera is absent (including menus).";
            WriteRLMCViewProbeDiagnostic(state.str());
        }
        if (worldActive)
        {
            if (!geometryTestWorldWasActive_.exchange(true, std::memory_order_acq_rel))
            {
                // start/render may be armed from a menu. The fixed test cube must be placed from
                // the first real field POV, not from the menu camera, or it can be miles off-screen.
                {
                    std::lock_guard<std::mutex> lock(geometryTestPacketMutex_);
                    if (geometryTestShape_.load(std::memory_order_acquire) == 1)
                        BuildMockArenaPlaneMesh(geometryTestPacket_);
                    else
                        BuildMockCubeMesh(geometryTestPacket_, camera.GetPOV());
                    geometryTestStartPov_ = camera.GetPOV();
                    geometryTestStartPovValid_ = true;
                    geometryTestPacket_.timestampMs = 0; // force immediate publication of the rebuilt mesh
                }
                WriteRLMCViewProbeDiagnostic("[tcp-publisher] field detected after menu state; rebuilt fixed test geometry around the active field camera.");
            }
            // This is the sole RMG1 camera source. Sample the actual POV after Rocket League's
            // camera-control path has resolved focus/distance/clamps; never substitute the desired
            // CamControl target, which need not equal the rendered camera position. Publishing is
            // change-driven with a 100 ms idle heartbeat, so a timer sample does not cause jitter.
            const POV actualPov = camera.GetPOV();
            if (traceTick) WriteRLMCViewProbeDiagnostic("[tick " + std::to_string(geometryTestTickCount_) + "] publishing actual CameraWrapper POV for RMG1.");
            // Low-rate diagnostic compares the camera position Rocket League actually reports
            // with the position RLMC requested. This makes any camera-control offset observable
            // without feeding the requested position back into projection or flooding the log.
            if (liveSyncActive_ && (geometryTestTickCount_ == 1 || geometryTestTickCount_ % 60 == 0))
            {
                std::ostringstream poseDetail;
                poseDetail << "[projection-camera] actual=(" << actualPov.location.X << "," << actualPov.location.Y << "," << actualPov.location.Z
                    << ") requested=(" << independentCameraLocation_.X << "," << independentCameraLocation_.Y << "," << independentCameraLocation_.Z
                    << ") delta=(" << (actualPov.location.X - independentCameraLocation_.X) << ","
                    << (actualPov.location.Y - independentCameraLocation_.Y) << ","
                    << (actualPov.location.Z - independentCameraLocation_.Z) << ").";
                WriteRLMCViewProbeDiagnostic(poseDetail.str());
            }
            PublishGeometryTestPacket(actualPov, true);
        }
        else
        {
            geometryTestWorldWasActive_.store(false, std::memory_order_release);
            if (traceTick) WriteRLMCViewProbeDiagnostic("[tick " + std::to_string(geometryTestTickCount_) + "] no active field camera/local car; publishing disabled packet.");
            PublishGeometryTestPacket(POV{}, false);
        }
        if (traceTick) WriteRLMCViewProbeDiagnostic("[tick " + std::to_string(geometryTestTickCount_) + "] packet publish returned.");
    }

    if (carHideActive_)
        ApplyLocalCarHide(gw);

    if (carPhysicsDisabled_)
        ApplyLocalCarPhysicsOff(gw);

    // Do not forcibly rewrite the player's Ball Camera state here. The native input
    // router decides whether gameplay input is routed to Minecraft or temporarily
    // restored to Rocket League (for example, while the F6 console is open).
}

void RLMCViewProbe::ApplyLocalCarHide(GameWrapper* gw)
{
    if (!gw || !carHideActive_)
        return;

    CarWrapper car = gw->GetLocalCar();
    if (!car.IsNull())
        car.SetHidden2(1UL);
}
