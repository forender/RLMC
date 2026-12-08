package dev.rlmc.bridge;

import net.fabricmc.loader.api.FabricLoader;
import net.minecraft.client.Minecraft;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Properties;

/** Small editable settings file for capture-window geometry only. */
public final class OverlayCaptureSettings {
    public static final int WINDOW_WIDTH = 1920;
    public static final int WINDOW_HEIGHT = 1080;
    public static final double DEFAULT_RL_HORIZONTAL_FOV = 110.0;
    public static final double RL_UNITS_PER_MINECRAFT_BLOCK = 120.0;
    private static final Path CONFIG = FabricLoader.getInstance().getConfigDir().resolve("rlmc-overlay.properties");
    private static final Properties PROPS = new Properties();
    private static boolean loaded;

    private OverlayCaptureSettings() {}

    public static synchronized void load() {
        if (loaded) return;
        loaded = true;
        PROPS.setProperty("hideWindow", "false");
        PROPS.setProperty("windowWidth", Integer.toString(WINDOW_WIDTH));
        PROPS.setProperty("windowHeight", Integer.toString(WINDOW_HEIGHT));
        try {
            Files.createDirectories(CONFIG.getParent());
            if (Files.exists(CONFIG)) {
                try (InputStream in = Files.newInputStream(CONFIG)) { PROPS.load(in); }
                // Capture window must remain switchable and fit on a 1920x1080 desktop.
                // Migrate the previous default rather than overwriting a user's custom size.
                boolean migrated = false;
                if (!"false".equalsIgnoreCase(PROPS.getProperty("hideWindow", "false"))) {
                    PROPS.setProperty("hideWindow", "false");
                    migrated = true;
                }
                if ("1600".equals(PROPS.getProperty("windowWidth")) && "900".equals(PROPS.getProperty("windowHeight"))) {
                    PROPS.setProperty("windowWidth", Integer.toString(WINDOW_WIDTH));
                    PROPS.setProperty("windowHeight", Integer.toString(WINDOW_HEIGHT));
                    migrated = true;
                }
                if (migrated) save();
            } else {
                save();
            }
        } catch (IOException error) {
            RlMcBridgeClient.LOGGER.warn("Could not read RLMC overlay settings {}; using defaults", CONFIG, error);
        }
    }

    public static synchronized void save() {
        try {
            Files.createDirectories(CONFIG.getParent());
            try (OutputStream out = Files.newOutputStream(CONFIG)) {
                PROPS.store(out, "RLMC transparent overlay settings. Restart Minecraft after edits.");
            }
        } catch (IOException error) {
            RlMcBridgeClient.LOGGER.warn("Could not save RLMC overlay settings {}", CONFIG, error);
        }
    }

    public static int windowWidth() { return boundedInt("windowWidth", WINDOW_WIDTH, 640, 7680); }

    public static int windowHeight() { return boundedInt("windowHeight", WINDOW_HEIGHT, 360, 4320); }

    private static int boundedInt(String key, int fallback, int min, int max) {
        load();
        try { return Math.max(min, Math.min(max, Integer.parseInt(PROPS.getProperty(key, Integer.toString(fallback))))); }
        catch (NumberFormatException ignored) { return fallback; }
    }

    /** Keep view bobbing off; Rocket League controls Minecraft base FOV over the existing bridge. */
    public static void applyCaptureOptions(Minecraft client) {
        load();
        client.options.bobView().set(false);
        RlMcBridgeClient.LOGGER.info("RLMC capture options: view bobbing OFF; live horizontal-to-vertical FOV sync is supplied by Rocket League; HUD+HAND transport is 1920x1080 at up to 60 FPS.");
    }
}
