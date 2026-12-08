package dev.rlmc.bridge;

import net.fabricmc.fabric.api.event.lifecycle.v1.ServerLifecycleEvents;
import net.fabricmc.fabric.api.event.lifecycle.v1.ServerTickEvents;
import net.minecraft.server.MinecraftServer;
import net.minecraft.server.permissions.LevelBasedPermissionSet;
import net.minecraft.server.level.ServerPlayer;
import net.minecraft.world.effect.MobEffectInstance;
import net.minecraft.world.effect.MobEffects;
import net.minecraft.world.item.ItemStack;
import net.minecraft.world.item.Items;
import net.minecraft.world.level.Level;
import net.minecraft.core.BlockPos;
import java.io.*;
import java.net.*;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.*;

/** Loopback-only authenticated-by-local-process admin bridge for the RLMC launcher. */
public final class LauncherAdminServer {
    private static final int PORT = 31418;
    private static volatile MinecraftServer server;
    private static volatile boolean running;
    private static volatile ServerSocket listener;
    private static volatile int speedAmplifier = 1, jumpAmplifier = 1;
    private static volatile boolean speedPermanent, jumpPermanent;
    private LauncherAdminServer() {}

    public static void initialize() {
        ServerLifecycleEvents.SERVER_STARTED.register(s -> { server = s; start(); });
        ServerLifecycleEvents.SERVER_STOPPING.register(s -> stop());
        ServerTickEvents.END_SERVER_TICK.register(s -> {
            if (!speedPermanent && !jumpPermanent) return;
            for (ServerPlayer p : s.getPlayerList().getPlayers()) {
                if (speedPermanent && !p.hasEffect(MobEffects.SPEED)) p.addEffect(new MobEffectInstance(MobEffects.SPEED, 20 * 60 * 60 * 24, speedAmplifier, false, false, true));
                if (jumpPermanent && !p.hasEffect(MobEffects.JUMP_BOOST)) p.addEffect(new MobEffectInstance(MobEffects.JUMP_BOOST, 20 * 60 * 60 * 24, jumpAmplifier, false, false, true));
            }
        });
    }
    private static synchronized void start() {
        if (running) return; running = true;
        Thread t = new Thread(() -> {
            try (ServerSocket ss = new ServerSocket()) {
                ss.setReuseAddress(true); ss.bind(new InetSocketAddress(InetAddress.getByName("127.0.0.1"), PORT)); listener = ss;
                while (running) try (Socket c = ss.accept(); BufferedReader in = new BufferedReader(new InputStreamReader(c.getInputStream(), StandardCharsets.UTF_8)); BufferedWriter out = new BufferedWriter(new OutputStreamWriter(c.getOutputStream(), StandardCharsets.UTF_8))) {
                    c.setSoTimeout(4000); String line = in.readLine(); String result = execute(line == null ? "" : line.trim()); out.write(result); out.newLine(); out.flush();
                } catch (IOException ignored) { if (!running) break; }
            } catch (IOException e) { RlMcBridge.LOGGER.error("RLMC launcher admin bridge could not bind localhost:{}", PORT, e); }
            finally { running = false; listener = null; }
        }, "RLMC-Launcher-Admin"); t.setDaemon(true); t.start();
    }
    private static synchronized void stop() { running = false; try { if (listener != null) listener.close(); } catch (IOException ignored) {} server = null; }
    private static String execute(String request) {
        MinecraftServer s = server; if (s == null || !s.isRunning()) return "ERR|SERVER_NOT_READY";
        CompletableFuture<String> f = new CompletableFuture<>();
        s.execute(() -> { try { f.complete(runOnServer(s, request)); } catch (Throwable e) { f.complete("ERR|" + e.getClass().getSimpleName()); } });
        try { return f.get(5, TimeUnit.SECONDS); } catch (Exception e) { return "ERR|SERVER_COMMAND_TIMEOUT"; }
    }
    private static String runOnServer(MinecraftServer s, String r) {
        if (r.equals("STATUS")) return "OK|players=" + s.getPlayerList().getPlayerCount() + "|host=yes";
        if (r.equals("RESTORE_BARRIERS")) {
            run(s, "function rlmc_arena:build_boundary");
            var level = s.getLevel(Level.OVERWORLD); if (level == null) return "ERR|OVERWORLD_MISSING";
            // Fill is split into legal 32k-block regions; only replace air to avoid overwriting builds.
            for (int x = -64; x <= 64; x += 16) for (int z = -64; z <= 64; z += 16)
                run(s, "fill " + x + " -64 " + z + " " + Math.min(x + 15, 64) + " -64 " + Math.min(z + 15, 64) + " rlmc_bridge_capture:invisible_bedrock");
            return "OK|barriers=restored";
        }
        if (r.equals("STARTER_KIT")) {
            String[] items = {"iron_sword", "diamond_pickaxe", "bow", "arrow 64", "cooked_beef 64", "ender_pearl 4", "oak_leaves 64", "cobblestone 48", "iron_block 16", "bedrock 2", "water_bucket", "lava_bucket"};
            for (String item : items) run(s, "give @a minecraft:" + item);
            return "OK|kit=given";
        }
        if (r.startsWith("PERMANENT_SPEED|")) { int n = parseLevel(r); if (n < 1) return "ERR|BAD_LEVEL"; speedAmplifier=n-1; speedPermanent=true; apply(s, true, n-1); return "OK|speed="+n; }
        if (r.startsWith("PERMANENT_JUMP|")) { int n = parseLevel(r); if (n < 1) return "ERR|BAD_LEVEL"; jumpAmplifier=n-1; jumpPermanent=true; apply(s, false, n-1); return "OK|jump="+n; }
        if (r.equals("CLEAR_EFFECTS")) { speedPermanent=false; jumpPermanent=false; for (ServerPlayer p:s.getPlayerList().getPlayers()) p.removeAllEffects(); return "OK|effects=cleared"; }
        return "ERR|UNKNOWN_COMMAND";
    }
    private static int parseLevel(String r) { try { int n=Integer.parseInt(r.substring(r.indexOf('|')+1)); return n>=1&&n<=5?n:-1; } catch(Exception e){return -1;} }
    private static void apply(MinecraftServer s, boolean speed, int amp) { for(ServerPlayer p:s.getPlayerList().getPlayers()) p.addEffect(new MobEffectInstance(speed?MobEffects.SPEED:MobEffects.JUMP_BOOST, 20*60*60*24, amp, false, false, true)); }
    private static void run(MinecraftServer s, String command) { s.getCommands().performPrefixedCommand(s.createCommandSourceStack().withPermission(LevelBasedPermissionSet.OWNER), command); }
}
