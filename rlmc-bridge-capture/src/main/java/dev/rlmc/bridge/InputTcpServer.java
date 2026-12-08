package dev.rlmc.bridge;

import java.io.BufferedReader;
import java.io.BufferedWriter;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStreamWriter;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.atomic.AtomicBoolean;

/** Loopback-only input channel to the native Windows raw-input collector. */
public final class InputTcpServer {
    private static final String HOST = "127.0.0.1";
    private static final int PORT = 31417;
    private static final AtomicBoolean started = new AtomicBoolean();
    private static volatile boolean ready;
    private static volatile boolean requestedMode;
    private static volatile boolean requestedGuiOpen;
    private static volatile BufferedWriter activeWriter;

    private InputTcpServer() {}

    public static boolean isReady() {
        return ready;
    }

    /** Called by the Minecraft client bridge when Rocket League enters/leaves Steve mode. */
    public static void setMode(boolean enabled) {
        requestedMode = enabled;
        sendMode(enabled);
    }

    private static synchronized void sendMode(boolean enabled) {
        BufferedWriter writer = activeWriter;
        if (writer == null) return;
        try {
            writer.write(enabled ? "MODE ON\n" : "MODE OFF\n");
            writer.flush();
        } catch (IOException error) {
            RlMcBridgeClient.LOGGER.warn("Could not send input mode to native collector: {}", error.getMessage());
        }
    }

    /** Tell the global hook whether text characters should be generated for Minecraft screens. */
    public static void setGuiOpen(boolean open) {
        requestedGuiOpen = open;
        sendGuiState(open);
    }

    private static synchronized void sendGuiState(boolean open) {
        BufferedWriter writer = activeWriter;
        if (writer == null) return;
        try {
            writer.write(open ? "GUI ON\n" : "GUI OFF\n");
            writer.flush();
        } catch (IOException error) {
            RlMcBridgeClient.LOGGER.warn("Could not send Minecraft GUI state to native collector: {}", error.getMessage());
        }
    }

    public static void start() {
        if (!started.compareAndSet(false, true)) return;
        Thread thread = new Thread(InputTcpServer::run, "RL-MC-Input-TCP");
        thread.setDaemon(true);
        thread.start();
    }

    private static void run() {
        while (!Thread.currentThread().isInterrupted()) {
            try (ServerSocket server = new ServerSocket()) {
                server.setReuseAddress(true);
                server.bind(new InetSocketAddress(InetAddress.getByName(HOST), PORT), 2);
                ready = true;
                RlMcBridgeClient.LOGGER.info(
                        "Background input channel ready on {}:{} (loopback only); bindings are resolved by Minecraft.", HOST, PORT);
                while (!Thread.currentThread().isInterrupted()) {
                    try (Socket client = server.accept()) {
                        client.setTcpNoDelay(true);
                        BufferedWriter writer = new BufferedWriter(
                                new OutputStreamWriter(client.getOutputStream(), StandardCharsets.US_ASCII));
                        activeWriter = writer;
                        sendMode(requestedMode);
                        sendGuiState(requestedGuiOpen);
                        RlMcBridgeClient.LOGGER.info("Native RL-MC input collector connected.");
                        try (BufferedReader reader = new BufferedReader(
                                new InputStreamReader(client.getInputStream(), StandardCharsets.US_ASCII))) {
                            String line;
                            while ((line = reader.readLine()) != null) {
                                parseInput(line);
                            }
                        }
                    } catch (IOException error) {
                        RlMcBridgeClient.LOGGER.warn("Input collector connection ended: {}", error.getMessage());
                    } finally {
                        activeWriter = null;
                        BridgeTcpClient.acceptExternalInput("-", 0, 0, 0);
                    }
                }
            } catch (IOException error) {
                ready = false;
                RlMcBridgeClient.LOGGER.error("Could not bind input listener to {}:{}: {}", HOST, PORT, error.getMessage());
                try {
                    Thread.sleep(1000L);
                } catch (InterruptedException interrupted) {
                    Thread.currentThread().interrupt();
                    return;
                }
            } finally {
                ready = false;
            }
        }
    }

    private static void parseInput(String line) {
        if (line == null || line.length() > 1024) return;
        String[] parts = line.trim().split("\\s+");
        try {
            switch (parts[0]) {
                case "INPUT" -> {
                    if (parts.length != 5) return;
                    String pressedKeys = "-".equals(parts[1]) ? "" : parts[1];
                    int mouseButtons = Integer.parseInt(parts[2]);
                    int dx = Integer.parseInt(parts[3]);
                    int dy = Integer.parseInt(parts[4]);
                    BridgeTcpClient.acceptExternalInput(pressedKeys, mouseButtons, dx, dy);
                }
                case "ROUTER_RESET" -> BridgeTcpClient.acceptExternalRouterReset();
                case "KEY" -> {
                    if (parts.length != 5) return;
                    int action = switch (parts[3]) {
                        case "D" -> 1; // GLFW_PRESS
                        case "R" -> 2; // GLFW_REPEAT
                        case "U" -> 0; // GLFW_RELEASE
                        default -> -1;
                    };
                    if (action >= 0) {
                        BridgeTcpClient.acceptExternalScreenKey(
                            Integer.parseInt(parts[1]), Integer.parseInt(parts[2]),
                            action, Integer.parseInt(parts[4]));
                    }
                }
                case "CHAR" -> {
                    if (parts.length == 3) {
                        // Compatible with an older helper build; the source key isn't known.
                        BridgeTcpClient.acceptExternalChar(
                                Integer.parseInt(parts[1]), Integer.parseInt(parts[2]), -1, -1);
                    } else if (parts.length == 5) {
                        BridgeTcpClient.acceptExternalChar(
                                Integer.parseInt(parts[1]), Integer.parseInt(parts[2]),
                                Integer.parseInt(parts[3]), Integer.parseInt(parts[4]));
                    }
                }
                case "MBUTTON" -> {
                    if (parts.length != 3) return;
                    BridgeTcpClient.acceptExternalMouseButton(Integer.parseInt(parts[1]), "D".equals(parts[2]));
                }
                case "WHEEL" -> {
                    if (parts.length != 2) return;
                    BridgeTcpClient.acceptExternalWheel(Integer.parseInt(parts[1]), false);
                }
                case "HWHEEL" -> {
                    if (parts.length != 2) return;
                    BridgeTcpClient.acceptExternalWheel(Integer.parseInt(parts[1]), true);
                }
                default -> { /* ignore unrecognized helper records */ }
            }
        } catch (NumberFormatException ignored) {
            // Malformed packets are ignored; the client-side stale-input timeout releases held mappings.
        }
    }
}
