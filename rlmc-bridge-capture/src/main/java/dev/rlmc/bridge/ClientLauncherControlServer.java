package dev.rlmc.bridge;

import net.minecraft.client.Minecraft;
import net.fabricmc.fabric.api.client.networking.v1.ClientPlayNetworking;
import java.io.*;
import java.net.*;
import java.nio.charset.StandardCharsets;

/** Local launcher-to-Minecraft client control; commands are intentionally allow-listed. */
public final class ClientLauncherControlServer {
    private static volatile boolean running;
    private ClientLauncherControlServer() {}
    public static void start() {
        if (running) return; running = true;
        Thread thread = new Thread(() -> {
            try (ServerSocket server = new ServerSocket()) {
                server.setReuseAddress(true); server.bind(new InetSocketAddress(InetAddress.getByName("127.0.0.1"), 31419));
                while (running) try (Socket socket = server.accept(); BufferedReader in = new BufferedReader(new InputStreamReader(socket.getInputStream(), StandardCharsets.UTF_8)); BufferedWriter out = new BufferedWriter(new OutputStreamWriter(socket.getOutputStream(), StandardCharsets.UTF_8))) {
                    socket.setSoTimeout(3000);
                    String command = in.readLine();
                    if (!"TELEPORT_SELF".equals(command)) out.write("ERR|UNKNOWN_COMMAND\n");
                    else {
                        Minecraft client = Minecraft.getInstance();
                        if (client.player == null || client.getConnection() == null) out.write("ERR|NOT_CONNECTED\n");
                        else { client.execute(() -> {
                            if (client.player != null && client.getConnection() != null)
                                ClientPlayNetworking.send(new CarPlayerPositionPayload());
                        }); out.write("OK|REQUEST_QUEUED\n"); }
                    }
                    out.flush();
                } catch (IOException ignored) { if (!running) break; }
            } catch (IOException error) { RlMcBridgeClient.LOGGER.error("Launcher client-control listener failed", error); }
        }, "RLMC-Launcher-Client-Control");
        thread.setDaemon(true); thread.start();
    }
}
