package dev.rlmc.bridge;

import net.fabricmc.api.ClientModInitializer;
import net.fabricmc.fabric.api.client.event.lifecycle.v1.ClientTickEvents;
import net.fabricmc.fabric.api.client.networking.v1.ClientPlayNetworking;
import net.fabricmc.fabric.api.client.networking.v1.ClientPlayConnectionEvents;
import net.minecraft.client.InactivityFpsLimit;
import net.minecraft.client.Minecraft;

public final class RlMcBridgeClient implements ClientModInitializer {
    public static final org.slf4j.Logger LOGGER = org.slf4j.LoggerFactory.getLogger("RL-MC-Bridge");
    private static boolean performanceSettingsApplied;
    private static boolean captureOptionsApplied;
    private static boolean captureWindowConfigured;

    @Override
    public void onInitializeClient() {
        OverlayCaptureSettings.load();
        FrameSharedMemoryPublisher.start();
        ClientPlayNetworking.registerGlobalReceiver(RlmcCarStatePayload.TYPE, (payload, context) ->
                context.client().execute(() -> BridgeTcpClient.acceptServerCarState(payload)));
        ClientPlayNetworking.registerGlobalReceiver(RlmcSteveRolePayload.TYPE, (payload, context) ->
                context.client().execute(() -> BridgeTcpClient.acceptServerSteveRole(payload)));
        ClientPlayConnectionEvents.DISCONNECT.register((handler, client) -> BridgeTcpClient.clearServerStateCache());
        BridgeTcpClient.start();
        ClientLauncherControlServer.start();
        MinecraftVisualTcpClient.start();
        EntityVisualTcpClient.start();
        BlockDamageTcpServer.start();
        InputTcpServer.start();
        // Dispatch synthetic key-down/up at the beginning of the game tick, before vanilla consumes
        // click/key-mapping states (notably keyChat). GUI-state feedback and camera capture remain at END.
        ClientTickEvents.START_CLIENT_TICK.register(BridgeTcpClient::beginClientTick);
        ClientTickEvents.END_CLIENT_TICK.register(client -> {
            if (!performanceSettingsApplied) {
                client.options.framerateLimit().set(60);
                client.options.inactivityFpsLimit().set(InactivityFpsLimit.MINIMIZED);
                client.options.pauseOnLostFocus = false;
                performanceSettingsApplied = true;
                LOGGER.info("RLMC capture: Minecraft FPS capped at 60, inactive throttling is minimized-only, pause-on-lost-focus disabled.");
            }

            if (!captureWindowConfigured && client.level != null && client.player != null) {
                try {
                    client.getWindow().setWindowed(OverlayCaptureSettings.windowWidth(), OverlayCaptureSettings.windowHeight());
                    captureWindowConfigured = true;
                    LOGGER.info(
                        "RLMC capture window set to {}x{} and left VISIBLE; one composited HUD+HAND image is {}x{} at up to 60 FPS; world/depth image layers are not transmitted.",
                        OverlayCaptureSettings.windowWidth(), OverlayCaptureSettings.windowHeight(),
                        FrameCapture.WIDTH, FrameCapture.HEIGHT);
                } catch (Throwable error) {
                    captureWindowConfigured = true;
                    LOGGER.warn("Could not resize the visible Minecraft capture window; continue with current size.", error);
                }
            }

            // Capture-only option: disable view bobbing. FOV and camera movement are not synchronized
            // here; the plugin receives raw pose snapshots separately and handles synchronization.
            if (!captureOptionsApplied && client.options != null && captureWindowConfigured) {
                OverlayCaptureSettings.applyCaptureOptions(client);
                captureOptionsApplied = true;
            }

            BridgeTcpClient.tick(client);
            MinecraftVisualTcpClient.tick(client);
            EntityVisualTcpClient.tick(client);
        });
        LOGGER.info("RL-MC Bridge loaded. Minecraft camera pose and commands use loopback TCP 127.0.0.1:31416; native input uses TCP 31417; HUD+HAND is RLM7 named shared memory Local\\RLMC_FrameBuffer_RLM7_v1. World sections, shared atlas, particles and ownership metadata use RLMV v7 named shared memory Local\\RLMC_PacketMailbox_RLMV_v1 (map transport magic/version plus original packet magic/version validated); entity/block-entity model layers use independent RLME v1 named shared memory Local\\RLMC_PacketMailbox_RLME_v1; ReShade forwards the same cached render geometry/proxies to BakkesMod through RLCX v5 named shared memory Local\\RLMC_PacketMailbox_RLCX_v1. RMG1 v9 on TCP 38761 remains the live camera/projection feed used by ReShade to project RLMV section meshes, so BakkesMod keeps publishing current CameraWrapper POV/FOV while Minecraft pose is active; the add-on prefers live RLMV sections over the diagnostic mesh. Event commands BREAK/MOB_HIT remain on TCP 38765. No second Minecraft mesh exporter is used. Authoritative RL car HP and Steve-role state is relayed by the Minecraft server to all peers.");
    }
}
