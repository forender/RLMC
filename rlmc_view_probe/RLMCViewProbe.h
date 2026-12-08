#pragma once

#include "bakkesmod/plugin/bakkesmodplugin.h"
#include "bakkesmod/wrappers/includes.h"
#include "../rlmc_geometry_test_protocol.h"
#include "../rlmc_collision_protocol.h"
#include "TriangleMeshCollision.h"
#include "MinecraftExplosionPhysics.h"
#include "MinecraftCombatPhysics.h"

#include <atomic>
#include <cstdint>
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <mutex>
#include <queue>
#include <deque>
#include <thread>
#include <functional>
#include <map>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <limits>
#include <set>

class RLMCViewProbe : public BakkesMod::Plugin::BakkesModPlugin
{
public:
    void onLoad() override;
    void onUnload() override;

private:
    using Clock = std::chrono::steady_clock;

    // Existing scripted camera test.
    void StartCameraTest();
    void StopCameraTest();

    // Direct, independently controlled camera mode.
    void EnableIndependentCamera();
    void DisableIndependentCamera();
    void SetIndependentCamera(std::vector<std::string> args);

    // Local car visibility.
    void HideLocalCar();
    void ShowLocalCar();
    void ApplyLocalCarHide(GameWrapper* gw);

    // Experimental local car collision/physics override.
    void DisableLocalCarPhysics();
    void RestoreLocalCarPhysics();
    void ApplyLocalCarPhysicsOff(GameWrapper* gw);

    void LogStatus();
    void EnsureTickLoop();
    void Tick(GameWrapper* gw);
    void UpdateKickoffFreeze(GameWrapper* gw);
    bool ReloadBalanceConfig();
    void LogBalanceConfigStatus();
    void OnCameraClamp();
    bool EnsureCameraControlReady(std::function<void()> retry);
    void CaptureOriginalCameraPov();
    void RestoreOriginalCameraPov();

    // Minecraft <-> Rocket League local TCP bridge (loopback only).
    struct MinecraftPose
    {
        double x = 0.5;
        double y = 0.0;
        double z = 0.5;
        double eyeY = 0.0;
        double groundY = 0.0;
        double yaw = 0.0;
        double pitch = 0.0;
        Clock::time_point received{};
    };
    void StartBridgeServer();
    void StopBridgeServer();
    void BridgeServerLoop();
    void StartLauncherControlPipe();
    void StopLauncherControlPipe();
    void LauncherControlPipeLoop();
    std::string ExecuteLauncherControlRequest(const std::string& request);
    void QueueBridgeCommand(const std::string& command);
    void PublishCarHealthSnapshot(CarWrapper car, float hp, bool steveMode = false);
    void PublishSteveRoleState(CarWrapper car, bool enabled);
    void ApplySteveRoleOverride(CarWrapper car, bool authoritative);
    void ClearBridgeCommands();
    void HandleBridgeLine(const std::string& line);
    bool TryGetMinecraftPose(MinecraftPose& pose);
    struct MinecraftExplosionEvent
    {
        std::uint64_t id = 0;
        rlmc::triangle_mesh_collision::Point3 center{};
        float radiusRL = 0.0f;
        Clock::time_point received{};
        std::unordered_set<std::uintptr_t> affectedCars;
        bool ballAffected = false;
    };
    void QueueMinecraftExplosion(double x, double y, double z, float radiusBlocks);
    void RequestMinecraftCombatTick();
    struct MinecraftSteveAttackEvent
    {
        std::uint64_t id = 0;
        rlmc::triangle_mesh_collision::Point3 origin{};
        rlmc::triangle_mesh_collision::Point3 direction{};
        float damage = 1.0f;
        int knockbackLevel = 0;
        int entityId = -1;
        bool kineticSpear = false;
        float kineticDamageMultiplier = 0.0f;
        float attackerForwardSpeedBlocksPerSecond = 0.0f;
        Clock::time_point received{};
    };
    void QueueMinecraftSteveAttack(double x, double y, double z, double dx, double dy, double dz,
                                   float damage, int knockbackLevel, int entityId, bool kineticSpear = false,
                                   float kineticDamageMultiplier = 0.0f,
                                   float attackerForwardSpeedBlocksPerSecond = 0.0f);
    struct MinecraftArrowSegmentEvent
    {
        std::uint64_t id = 0;
        rlmc::triangle_mesh_collision::Point3 from{};
        rlmc::triangle_mesh_collision::Point3 to{};
        float damage = 2.0f;
        int shooterEntityId = -1;
        int projectileEntityId = -1;
        Clock::time_point received{};
    };
    void QueueMinecraftArrowSegment(double fromX, double fromY, double fromZ,
                                    double toX, double toY, double toZ,
                                    float damage, int shooterEntityId, int projectileEntityId);
    void ProcessPendingMinecraftArrows(GameWrapper* gw, ServerWrapper server, bool applyPhysics);
    void ApplyArrowChargedBallCarImpacts(ServerWrapper server, bool applyPhysics);
    void ProcessMinecraftCombat(GameWrapper* gw);
    void ProcessMinecraftSteveAttack(const MinecraftSteveAttackEvent& attack, GameWrapper* gw, ServerWrapper server, bool applyPhysics);
    void ApplyPendingMinecraftExplosionsToCar(CarWrapper car, bool applyPhysics);
    void ApplyPendingMinecraftExplosionsToBall(BallWrapper ball, bool applyPhysics);
    bool HasMinecraftBlockBetween(rlmc::triangle_mesh_collision::Point3 from,
                                  rlmc::triangle_mesh_collision::Point3 to);
    float ApplyMinecraftCarDamage(CarWrapper car, float rawDamage, bool allowDemolish, const char* cause);
    void RenderCarHealth(CanvasWrapper canvas);
    void SyncCenter();
    void SyncStart();
    void SyncStop();
    void LogSyncStatus();
    void SetSyncScale(std::vector<std::string> args);

    // Test-only SkyCraft-style mesh packet + current camera pose for the ReShade FX prototype.
    // This telemetry only reads the active camera; it never enables or moves CameraControl.
    void InitializeGeometryTestPublisher();
    bool StartGeometryTestTcpServer();
    void StopGeometryTestTcpServer();
    void GeometryTestTcpServerLoop(std::uintptr_t listenerSocket);
    void PublishGeometryTestPacket(const POV& pov, bool worldActive);
    void SetGeometryTestShape(std::vector<std::string> args);

    // Stage C0.6: collision triangles are forwarded from the ReShade RLMV cache; one switch controls ball+car.
    struct MinecraftCollisionBlock
    {
        std::int32_t blockX = 0, blockY = 0, blockZ = 0;
        std::uint32_t blockStateId = 0;
        std::uint32_t materialFlags = 0; // RLCX block flags (e.g. slime restitution).
        float destroySpeed = -1.0f; // Minecraft hardness; negative means unbreakable.
        bool slimeBlock = false;
        bool fireVolume = false;
        std::uint64_t sequence = 0;
        std::vector<rlmc::triangle_mesh_collision::Triangle> triangles;
        rlmc::triangle_mesh_collision::Aabb bounds{};
        bool closedTriangleMesh = false;
        bool fluidVolume = false;
        bool lavaVolume = false;
    };
    struct MinecraftCollisionSection
    {
        std::int32_t sectionX = 0, sectionY = 0, sectionZ = 0, groundY = -63;
        std::uint32_t materialMode = 0;
        std::uint64_t worldGeneration = 0, sequence = 0;
        rlmc::triangle_mesh_collision::Aabb bounds{};
        std::vector<std::shared_ptr<const MinecraftCollisionBlock>> blocks;
    };
    void EnableMinecraftCollision(bool setRequested = true);
    void DisableMinecraftCollision(const std::string& reason, bool report = true, bool clearRequest = true);
    void LogMinecraftCollisionStatus();
    struct MinecraftCarCollisionHistory
    {
        bool initialized = false;
        rlmc::triangle_mesh_collision::Point3 previousPosition{};
        std::int32_t previousPitch = 0;
        std::int32_t previousYaw = 0;
        std::int32_t previousRoll = 0;
        std::uint8_t lastLiquidType = 0; // 0=none, 1=water, 2=lava; log only on transitions.
        std::unordered_set<std::int32_t> previousLivingEntityContacts; // deduplicates contact-start diagnostics while overlap persists.
        std::set<std::tuple<std::int32_t, std::int32_t, std::int32_t, std::uint32_t>> previousBlockContacts;
    };
    // SetVehicleInput fires once per physics tick for each car on the LAN host. Keep history
    // per actor; a single previous-position slot cross-contaminates the trajectories of players.
    void TickMinecraftCollision(GameWrapper* gw, CarWrapper carForTick);
    void TickMinecraftBallCollision(GameWrapper* gw, CarWrapper localCar, BallWrapper ball);
    struct MinecraftBlockDamageResult
    {
        bool applied = false;
        bool destroyed = false;
        float damage = 0.0f;
        float hpBefore = -1.0f;
        float hpRemaining = -1.0f;
    };
    MinecraftBlockDamageResult ApplyMinecraftBlockImpactDamage(
        const std::shared_ptr<const MinecraftCollisionBlock>& block, float speed, float multiplier);
    void TickMinecraftCarCollision(GameWrapper* gw, CarWrapper car, MinecraftCarCollisionHistory& history, bool applyResponse, bool predictLocalHealthDamage = false);
    void StartMinecraftCollisionSharedMemoryReader();
    void StopMinecraftCollisionSharedMemoryReader();
    void MinecraftCollisionSharedMemoryLoop();
    bool ProcessMinecraftCollisionMessage(const rlmc::collision::Header& header, const std::vector<std::uint8_t>& payload);
    std::vector<std::shared_ptr<const MinecraftCollisionBlock>> QueryMinecraftCollisionBlocks(
        rlmc::triangle_mesh_collision::Point3 from, rlmc::triangle_mesh_collision::Point3 to,
        rlmc::triangle_mesh_collision::Point3 margin);
    std::vector<std::shared_ptr<const MinecraftCollisionBlock>> QueryMinecraftLivingEntityProxies(
        rlmc::triangle_mesh_collision::Point3 from, rlmc::triangle_mesh_collision::Point3 to,
        rlmc::triangle_mesh_collision::Point3 margin);
    void ClearMinecraftCollisionWorld(const std::string& reason);
    void SetDepthCorrectionGlobalParameter(std::vector<std::string> args, const std::string& parameter);
    void SetDepthCorrectionGlobalParameters(std::vector<std::string> args);
    void SyncDepthCorrectionGlobalParametersToPacket();
    void CloseGeometryTestPublisher();

    bool CameraControlCvarsAvailable();
    bool IsCVarNull(const std::string& name);
    void SaveCameraControlCvars();
    void RestoreCameraControlCvars();

    bool cameraTestActive_ = false;
    bool fovSyncEnabled_ = true; // FOV-only sync; does not alter camera position or rotation.
    float lastSentRocketLeagueFov_ = -1.0f;
    float synchronizedBaseFov_ = -1.0f;
    float lastAppliedMinecraftHorizontalFov_ = -1.0f;
    int lastLoggedMinecraftFov_ = -1;
    Clock::time_point lastFovSyncSent_{};
    std::atomic<float> minecraftEffectiveVerticalFov_{ -1.0f };
    std::atomic<float> minecraftEffectiveFovAspect_{ 16.0f / 9.0f };
    std::atomic<std::int64_t> minecraftEffectiveFovReceivedMs_{ 0 };
    bool independentCameraActive_ = false;
    bool carHideActive_ = false;
    bool liveSyncActive_ = false;
    bool kickoffArmed_ = true;
    Clock::time_point lastKickoffLockSent_{};
    bool centerAwaitingPose_ = false;
    bool originalCarHidden_ = false;
    bool timerScheduled_ = false;
    std::atomic_bool geometryTestPublisherActive_{ false };
    std::atomic_bool geometryTestDrawEnabled_{ false };
    std::atomic_bool geometryTestForce_{ false }; // enabled=3 tells ReShade to override live Minecraft section meshes.
    std::atomic_bool geometryTestWorldWasActive_{ false }; // rebuild test mesh when a field appears after menu startup.
    bool geometryTestOneShotDiagnostic_ = false; // crash isolation: one camera sample, no recurring timer
    bool cameraControlWasEnabled_ = false;
    bool haveSavedCameraControlCvars_ = false;
    bool cameraClampHookInstalled_ = false;
    bool cameraControlLoadPending_ = false;
    std::uint64_t cameraControlRequestGeneration_ = 0;
    bool haveOriginalPov_ = false;

    bool carPhysicsDisabled_ = false;
    bool haveSavedCarPhysics_ = false;
    bool originalCarFrozen_ = false;
    bool originalHadCollisionComponent_ = false;

    std::string savedCameraControlEnabled_;
    std::string savedCameraFocus_;
    std::string savedCameraRotation_;
    std::string savedCameraDistance_;
    std::string savedCameraFov_;

    // Actor collision flags (CarWrapper inherits ActorWrapper/RBActorWrapper).
    unsigned long originalCarCollideActors_ = 1;
    unsigned long originalCarCollideWorld_ = 1;
    unsigned long originalCarCollideComplex_ = 1;
    unsigned long originalCarBlockActors_ = 1;
    unsigned long originalCarCollidesWithVehicles_ = 1;

    // Collision component flags (PrimitiveComponentWrapper has different names).
    unsigned long originalComponentCollideActors_ = 1;
    unsigned long originalComponentBlockActors_ = 1;
    unsigned long originalComponentBlockRigidBody_ = 1;
    unsigned long originalComponentDisableAllRigidBody_ = 0;

    POV originalPov_{};
    POV originalStockPov_{};
    Vector independentCameraLocation_{};
    Rotator independentCameraRotation_{};
    float independentCameraFov_ = 90.0f;
    rlmc::geometry_test::Packet geometryTestPacket_{};
    std::mutex geometryTestPacketMutex_;
    // 0=cube, 1=arena plane. The chosen mode persists across publisher stop/start during this session.
    std::atomic_int geometryTestShape_{ 0 };

    // Minecraft collision receiver/cache is independent from the render-only test geometry publisher.
    std::atomic_bool minecraftCollisionEnabled_{ false };
    // User intent survives goal resets and temporary RLCX reconnects; only the explicit _off command clears it.
    std::atomic_bool minecraftCollisionRequested_{ false };
    bool minecraftCollisionSuspendedForGoal_ = false;
    std::atomic_bool minecraftCollisionServerStop_{ false };
    std::atomic_bool minecraftCollisionServerRunning_{ false };
    std::atomic_bool minecraftCollisionClientConnected_{ false };
    std::thread minecraftCollisionSharedMemoryThread_;
    std::mutex minecraftCollisionMutex_;
    std::map<std::tuple<std::int32_t, std::int32_t, std::int32_t, std::uint32_t>, MinecraftCollisionSection> minecraftCollisionSections_;
    std::mutex minecraftExplosionMutex_;
    std::deque<MinecraftExplosionEvent> minecraftExplosionEvents_;
    std::uint64_t minecraftExplosionNextId_ = 1;
    std::atomic_uint64_t minecraftExplosionEventsReceived_{0};
    std::atomic_uint64_t minecraftSteveAttackEventsReceived_{0};
    std::atomic_uint64_t minecraftSteveAttackHits_{0};
    std::atomic_bool minecraftCombatTickRequested_{ false };
    void UpdateMinecraftEffectiveFov(GameWrapper* gw);
    std::mutex minecraftCombatEventMutex_;
    std::deque<MinecraftSteveAttackEvent> minecraftSteveAttackEvents_;
    std::uint64_t minecraftSteveAttackNextId_ = 1;
    std::unordered_map<std::int32_t, Clock::time_point> minecraftSteveAttackLastAccepted_;
    std::unordered_map<std::int32_t, rlmc::minecraft_combat::KineticSpearContactState> minecraftSpearContactStates_;
    std::deque<MinecraftArrowSegmentEvent> minecraftArrowSegmentEvents_;
    std::uint64_t minecraftArrowNextEventId_ = 1;
    std::unordered_map<std::uint64_t, Clock::time_point> minecraftArrowProcessedProjectiles_;
    Clock::time_point minecraftArrowChargedBallUntil_{};
    std::unordered_set<std::string> minecraftArrowBallAffectedCars_;
    std::atomic_uint64_t minecraftArrowSegmentsReceived_{0};
    std::atomic_uint64_t minecraftArrowHits_{0};
    struct MinecraftCarHealthState
    {
        float hp = 20.0f;
        bool deathTriggered = false;
        Clock::time_point resetAt{};
        Clock::time_point nextRegenerationAt{};
        Clock::time_point burningUntil{};
        Clock::time_point nextBurnDamageAt{};
        bool burningFromLava = false;
    };
    std::mutex minecraftCarHealthMutex_;
    std::unordered_map<std::string, MinecraftCarHealthState> minecraftCarHealth_;
    struct CarHealthPublishState { float hp = -1.0f; Clock::time_point sent{}; std::uint64_t sequence = 0; };
    std::unordered_map<std::string, CarHealthPublishState> minecraftCarHealthPublish_;
    std::unordered_map<std::string, std::uint64_t> minecraftCarHealthReceiveSequence_;
    struct SteveCarOverrideState
    {
        std::string owner;
        bool originalHidden = false;
        unsigned long collideActors = 0, collideWorld = 0, collideComplex = 0, blockActors = 0, collidesWithVehicles = 0;
        bool frozen = false, hadCollisionComponent = false;
        unsigned long componentCollideActors = 0, componentBlockActors = 0, componentBlockRigidBody = 0;
        bool componentDisableAllRigidBody = false;
    };
    std::unordered_set<std::string> minecraftSteveRoleOwners_;
    std::unordered_map<std::string, std::uint64_t> minecraftSteveRoleReceiveSequence_;
    std::unordered_set<std::string> minecraftSteveRespawnPending_;
    std::unordered_map<std::uintptr_t, SteveCarOverrideState> minecraftSteveCarOverrides_;
    std::uint64_t minecraftSteveRoleNextSequence_ = 0;
    Clock::time_point lastSteveRoleHeartbeatAt_{};
    std::uintptr_t minecraftHealthGameEventAddress_ = 0;
    std::atomic_uint64_t minecraftExplosionCarImpulses_{0};
    std::atomic_uint64_t minecraftExplosionBallImpulses_{0};
    std::map<std::tuple<std::int32_t, std::int32_t, std::int32_t>, std::shared_ptr<const MinecraftCollisionBlock>> minecraftCollisionLivingEntities_;
    using MinecraftBlockKey = std::tuple<std::int32_t, std::int32_t, std::int32_t, std::uint32_t>;
    std::map<MinecraftBlockKey, float> minecraftBlockRemainingHitPoints_;
    std::map<MinecraftBlockKey, std::uint64_t> minecraftPendingBrokenBlocksUntilMs_;
    std::uint64_t minecraftCollisionWorldGeneration_ = 0;
    std::atomic_uint64_t minecraftCollisionResetEpoch_{0};
    std::uint64_t lastMinecraftCollisionResetEpoch_ = 0;
    std::atomic_uint64_t minecraftCollisionReceivedPackets_{0};
    std::atomic_uint64_t minecraftCollisionRejectedPackets_{0};
    std::uint64_t minecraftCollisionBallTicks_ = 0;
    std::uint64_t minecraftCollisionCarTicks_ = 0;
    std::uint64_t minecraftCollisionBallContacts_ = 0;
    std::uint64_t minecraftCollisionCarContacts_ = 0;
    std::uint64_t minecraftCollisionDepenetrations_ = 0;
    std::uint64_t minecraftCollisionWaterEntries_ = 0;
    std::uint64_t minecraftCollisionLavaEntries_ = 0;
    std::uint64_t minecraftCollisionBallWaterEntries_ = 0;
    std::uint64_t minecraftCollisionBallLavaEntries_ = 0;
    std::uint64_t minecraftCollisionLivingEntityContacts_ = 0;
    std::uint64_t minecraftCollisionLivingEntityCandidates_ = 0;
    std::atomic_uint64_t lastMinecraftLivingEntityDiagnosticMs_{0};
    std::uint64_t minecraftCollisionBlockDamageHits_ = 0;
    std::uint64_t minecraftCollisionBlockBreaks_ = 0;
    std::int32_t lastMinecraftCollisionBallPhysicsFrame_ = -1;
    std::int32_t lastMinecraftCollisionCarPhysicsFrame_ = -1;
    bool havePreviousMinecraftBallPosition_ = false;
    std::uint8_t lastMinecraftBallLiquidType_ = 0;
    bool minecraftCollisionAuthorityWarningLogged_ = false;
    rlmc::triangle_mesh_collision::Point3 previousMinecraftBallPosition_{};
    std::set<MinecraftBlockKey> previousMinecraftBallBlockContacts_;
    std::unordered_map<std::uintptr_t, MinecraftCarCollisionHistory> minecraftCarCollisionHistory_;
    std::atomic<float> depthCorrectionGlobalA_{ rlmc::geometry_test::kDepthCorrectionGlobalA };
    std::atomic<float> depthCorrectionGlobalScale_{ rlmc::geometry_test::kDepthCorrectionGlobalScale };
    std::atomic<float> depthCorrectionGlobalShift_{ rlmc::geometry_test::kDepthCorrectionGlobalShift };
    std::atomic<float> depthCorrectionGlobalWidth_{ rlmc::geometry_test::kDepthCorrectionGlobalWidth };
    POV geometryTestStartPov_{};
    bool geometryTestStartPovValid_ = false;
    std::uint64_t geometryTestSequence_ = 0;
    std::atomic_bool geometryTcpStop_{ false };
    std::atomic_bool geometryTcpServerRunning_{ false };
    std::thread geometryTcpThread_;
    HANDLE geometryPacketUpdatedEvent_ = nullptr; // wakes the RMG1 writer immediately after a new POV snapshot
    bool geometryTcpWinsockStarted_ = false;
    std::uint64_t geometryTestTickCount_ = 0;
    Clock::time_point cameraTestStart_{};
    uint64_t cameraClampHookCalls_ = 0;
    std::shared_ptr<std::atomic_bool> alive_;

    // The socket thread only updates the latest pose and an outbound command queue.
    // CameraWrapper/CVar operations remain on the Rocket League game thread.
    std::atomic_bool bridgeStop_{false};
    std::atomic_bool bridgeConnected_{false};
    std::atomic_bool bridgeServerReady_{false};
    std::atomic_bool bridgeServerFailed_{false};
    std::thread bridgeThread_;
    std::mutex bridgeCommandMutex_;
    std::queue<std::string> bridgeCommands_;
    std::mutex minecraftPoseMutex_;
    MinecraftPose latestMinecraftPose_{};
    bool haveMinecraftPose_ = false;
    double minecraftBlockToRLUnits_ = 120.0; // Runtime-calibratable; no arena barriers until calibrated.
    std::atomic_uint64_t minecraftPosePackets_{0};
    std::mutex bridgeErrorMutex_;
    std::string bridgeServerError_;

    // Private launcher control channel. Kept separate from Minecraft pose TCP (31416)
    // and RLMCInputRouter (31417). Requests are marshalled onto the game thread.
    std::atomic_bool launcherPipeStop_{ false };
    std::thread launcherPipeThread_;
};
