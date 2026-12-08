package dev.rlmc.bridge;

import net.minecraft.server.level.ServerPlayer;
import net.minecraft.server.level.ServerLevel;
import java.util.UUID;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ConcurrentMap;
import net.minecraft.world.entity.Entity;
import net.minecraft.world.entity.player.Player;
import net.minecraft.world.level.Level;
import net.minecraft.world.phys.Vec3;

/**
 * Symmetric, continuous arena boundary shared by client prediction and the authoritative server.
 * It sweeps each requested horizontal movement segment, finds the first outward boundary crossing,
 * removes only the outward normal component, then retries with the remaining tangential motion.
 */
public final class ArenaBoundary {
    private static final double RL_UNITS_PER_BLOCK = 120.0;
    private static final double INWARD_EPSILON_RL = 3.0;
    private static final double GEOMETRY_EPSILON = 1.0e-7;
    private static final int MAX_SLIDE_ITERATIONS = 8;
    private static final ConcurrentMap<UUID, Long> SERVER_KICKOFF_LOCK_UNTIL = new ConcurrentHashMap<>();
    private static volatile long localKickoffLockUntilMs;

    // Clockwise player-center-safe contour in Rocket League XY (Minecraft X/Z).
    // Straight physical boundary rows use the invisible bedrock block; diagonal edges remain virtual.
    private static final Point[] POLYGON = {
        new Point(-3984.0, -3744.0),
        new Point(-3984.0,  3744.0),
        new Point(-2784.0,  4944.0),
        new Point(-1704.0,  4944.0),
        new Point( -892.755, 5120.0),
        new Point( -862.755, 5150.0),
        new Point( -862.755, 5970.0),
        new Point(  862.755, 5970.0),
        new Point(  862.755, 5150.0),
        new Point(  892.755, 5120.0),
        new Point( 1704.0,  4944.0),
        new Point( 2784.0,  4944.0),
        new Point( 3984.0,  3744.0),
        new Point( 3984.0, -3744.0),
        new Point( 2784.0, -4944.0),
        new Point( 1704.0, -4944.0),
        new Point(  892.755, -5120.0),
        new Point(  862.755, -5150.0),
        new Point(  862.755, -5970.0),
        new Point( -862.755, -5970.0),
        new Point( -862.755, -5150.0),
        new Point( -892.755, -5120.0),
        new Point(-1704.0, -4944.0),
        new Point(-2784.0, -4944.0)
    };

    private ArenaBoundary() {}

    /**
     * Returns a safe contact point for an Ender Pearl that crosses a virtual diagonal edge.
     * Axis-aligned edges are backed by physical boundary blocks and deliberately remain vanilla.
     */
    public static Vec3 findPearlBoundaryImpact(Vec3 fromWorld, Vec3 toWorld) {
        if (fromWorld == null || toWorld == null ||
                !Double.isFinite(fromWorld.x) || !Double.isFinite(fromWorld.y) || !Double.isFinite(fromWorld.z) ||
                !Double.isFinite(toWorld.x) || !Double.isFinite(toWorld.y) || !Double.isFinite(toWorld.z)) return null;
        Point start = toRl(fromWorld.x, fromWorld.z);
        Point end = toRl(toWorld.x, toWorld.z);
        // Do not reject an endpoint that lands exactly on the virtual wall. That is still a
        // valid swept collision at t=1; rejecting it lets vanilla advance the pearl beyond the
        // wall before the next tick, when the start point is already outside the arena.
        if (!containsOrOnBoundary(start)) return null;
        Point delta = end.subtract(start);
        if (delta.lengthSquared() <= 1.0e-12) return null;
        EdgeHit hit = findFirstOutwardCrossing(start, delta, true);
        if (hit == null) return null;
        Point contact = start.add(delta.scale(hit.t)).add(hit.inward.scale(INWARD_EPSILON_RL));
        double y = fromWorld.y + (toWorld.y - fromWorld.y) * hit.t;
        return new Vec3(0.5 + contact.x / RL_UNITS_PER_BLOCK, y, 0.5 + contact.y / RL_UNITS_PER_BLOCK);
    }

    /** Server-authoritative check. */
    public static Vec3 constrainServerPlayerMovement(Entity entity, Vec3 movement) {
        if (!(entity instanceof ServerPlayer player)) return movement;
        Long until = SERVER_KICKOFF_LOCK_UNTIL.get(player.getUUID());
        if (until != null) {
            long tick = player.level().getGameTime();
            if (tick < until) return Vec3.ZERO;
            SERVER_KICKOFF_LOCK_UNTIL.remove(player.getUUID(), until);
        }
        return constrainPlayerMovement(entity, movement);
    }

    /** Teleport and freeze only the player whose RLMC-linked client requested this kickoff lock. */
    public static void startServerKickoffLock(ServerPlayer player, double x, double z, int durationTicks) {
        if (player == null || !(player.level() instanceof ServerLevel level)) return;
        if (!Double.isFinite(x) || !Double.isFinite(z) || durationTicks < 1 || durationTicks > 120 ||
                x < -64.0 || x > 64.0 || z < -64.0 || z > 64.0) return;
        int blockX = (int) Math.floor(x);
        int blockZ = (int) Math.floor(z);
        int floorY = level.getHeight(net.minecraft.world.level.levelgen.Heightmap.Types.MOTION_BLOCKING_NO_LEAVES, blockX, blockZ);
        long until = level.getGameTime() + durationTicks;
        SERVER_KICKOFF_LOCK_UNTIL.put(player.getUUID(), until);
        player.teleportTo(level, x, floorY, z, java.util.Set.of(), player.getYRot(), player.getXRot(), true);
        player.setDeltaMovement(Vec3.ZERO);
        player.fallDistance = 0.0F;
    }

    /** Locally freezes prediction immediately while the authoritative kickoff teleport is in flight. */
    public static void startLocalKickoffLock(int durationTicks) {
        if (durationTicks < 1 || durationTicks > 120) return;
        localKickoffLockUntilMs = System.currentTimeMillis() + durationTicks * 50L;
    }

    private static boolean localKickoffLockActive() {
        long until = localKickoffLockUntilMs;
        return until != 0L && System.currentTimeMillis() < until;
    }


    /** Client-side prediction; caller must only invoke this for Minecraft's local player. */
    public static Vec3 constrainLocalPlayerMovement(Entity entity, Vec3 movement) {
        if (!(entity instanceof Player)) return movement;
        if (localKickoffLockActive()) return Vec3.ZERO;
        return constrainPlayerMovement(entity, movement);
    }

    private static Vec3 constrainPlayerMovement(Entity player, Vec3 movement) {
        if (!player.level().dimension().equals(Level.OVERWORLD)) return movement;

        // Keep unrelated activity in the surrounding superflat world untouched.
        if (Math.abs(player.getX() - 0.5) > 45.0 || Math.abs(player.getZ() - 0.5) > 60.0)
            return movement;

        Point start = toRl(player.getX(), player.getZ());
        Point delta = new Point(movement.x * RL_UNITS_PER_BLOCK,
                                movement.z * RL_UNITS_PER_BLOCK);
        Point constrained = sweepAndSlide(start, delta);
        if (constrained == null) return movement;

        double nextWorldX = 0.5 + constrained.x / RL_UNITS_PER_BLOCK;
        double nextWorldZ = 0.5 + constrained.y / RL_UNITS_PER_BLOCK;
        return new Vec3(nextWorldX - player.getX(), movement.y,
                        nextWorldZ - player.getZ());
    }

    /**
     * Sweep from the current position toward the requested endpoint. At each first exit, move
     * to the contact point plus a tiny inward bias, remove only outward normal movement, and
     * continue with the remaining tangent. Unlike endpoint projection, this preserves walking
     * along a wall even when the requested vector also pushes slightly into it.
     */
    private static Point sweepAndSlide(Point originalStart, Point requestedDelta) {
        Point position = originalStart;
        if (!containsOrOnBoundary(position)) {
            position = closestValidInteriorProjection(position);
            if (position == null) return null;
        }

        Point remaining = requestedDelta;
        for (int iteration = 0; iteration < MAX_SLIDE_ITERATIONS; iteration++) {
            if (remaining.lengthSquared() <= 1.0e-12) return position;

            EdgeHit hit = findFirstOutwardCrossing(position, remaining);
            if (hit == null) {
                Point target = position.add(remaining);
                if (containsOrOnBoundary(target)) return target;

                // Numerical fallback only: bisect to the last point inside. Keep the player's
                // tangent component if an edge can be recovered instead of freezing the vector.
                Point safe = lastInsidePoint(position, remaining);
                if (safe == null) return closestValidInteriorProjection(target);
                EdgeNormal near = closestOutwardBlockingEdge(safe, remaining);
                if (near == null) return safe;
                Point rest = remaining.scale(1.0 - safe.parameterFrom(position, remaining));
                double inwardComponent = dot(rest, near.inward);
                if (inwardComponent < 0.0) rest = rest.subtract(near.inward.scale(inwardComponent));
                position = safe.add(near.inward.scale(INWARD_EPSILON_RL));
                remaining = rest;
                continue;
            }

            Point contact = position.add(remaining.scale(hit.t));
            Point rest = remaining.scale(Math.max(0.0, 1.0 - hit.t));
            double inwardComponent = dot(rest, hit.inward);
            // Inward normal has positive dot for movement back into the arena. A negative
            // component points out of the polygon and is the only component removed.
            if (inwardComponent < 0.0) rest = rest.subtract(hit.inward.scale(inwardComponent));

            position = contact.add(hit.inward.scale(INWARD_EPSILON_RL));
            remaining = rest;
        }

        Point finalPoint = position.add(remaining);
        if (containsOrOnBoundary(finalPoint)) return finalPoint;
        Point recovered = closestValidInteriorProjection(finalPoint);
        return recovered != null ? recovered : position;
    }

    /** Earliest segment/edge intersection at which motion is outward through that edge. */
    private static EdgeHit findFirstOutwardCrossing(Point start, Point delta) {
        return findFirstOutwardCrossing(start, delta, false);
    }

    /** For projectiles, optionally ignore physical axis-aligned edges and sweep only virtual diagonals. */
    private static EdgeHit findFirstOutwardCrossing(Point start, Point delta, boolean diagonalsOnly) {
        EdgeHit best = null;
        for (int i = 0; i < POLYGON.length; i++) {
            Point a = POLYGON[i];
            Point b = POLYGON[(i + 1) % POLYGON.length];
            Point edge = b.subtract(a);
            double edgeLength = Math.sqrt(edge.lengthSquared());
            if (edgeLength <= 1.0e-12) continue;
            boolean diagonal = Math.abs(edge.x) > GEOMETRY_EPSILON && Math.abs(edge.y) > GEOMETRY_EPSILON;
            if (diagonalsOnly && !diagonal) continue;

            // Polygon is clockwise, so this right-hand normal points to the interior.
            Point inward = new Point(edge.y / edgeLength, -edge.x / edgeLength);
            double normalMotion = dot(delta, inward);
            if (normalMotion >= -GEOMETRY_EPSILON) continue;

            double denominator = cross(delta, edge);
            if (Math.abs(denominator) <= GEOMETRY_EPSILON) continue;
            Point fromStartToA = a.subtract(start);
            double t = cross(fromStartToA, edge) / denominator;
            double u = cross(fromStartToA, delta) / denominator;
            if (t < -GEOMETRY_EPSILON || t > 1.0 + GEOMETRY_EPSILON ||
                u < -GEOMETRY_EPSILON || u > 1.0 + GEOMETRY_EPSILON) continue;
            t = Math.max(0.0, Math.min(1.0, t));

            if (best == null || t < best.t - GEOMETRY_EPSILON ||
                (Math.abs(t - best.t) <= GEOMETRY_EPSILON && normalMotion < best.normalMotion)) {
                best = new EdgeHit(t, inward, normalMotion, diagonal);
            }
        }
        return best;
    }

    private static Point lastInsidePoint(Point start, Point delta) {
        double low = 0.0;
        double high = 1.0;
        if (!containsOrOnBoundary(start)) return null;
        for (int i = 0; i < 48; i++) {
            double mid = (low + high) * 0.5;
            Point test = start.add(delta.scale(mid));
            if (containsOrOnBoundary(test)) low = mid;
            else high = mid;
        }
        return start.add(delta.scale(low));
    }

    private static EdgeNormal closestOutwardBlockingEdge(Point point, Point requestedDelta) {
        EdgeNormal best = null;
        double bestDistance = Double.POSITIVE_INFINITY;
        for (int i = 0; i < POLYGON.length; i++) {
            Point a = POLYGON[i];
            Point b = POLYGON[(i + 1) % POLYGON.length];
            Point edge = b.subtract(a);
            double length = Math.sqrt(edge.lengthSquared());
            if (length <= 1.0e-12) continue;
            Point inward = new Point(edge.y / length, -edge.x / length);
            if (dot(requestedDelta, inward) >= -GEOMETRY_EPSILON) continue;
            double distance = distanceToSegment(point, a, b);
            if (distance < bestDistance) {
                bestDistance = distance;
                best = new EdgeNormal(inward);
            }
        }
        return best;
    }

    private static Point closestValidInteriorProjection(Point point) {
        Point best = null;
        double bestDistanceSquared = Double.POSITIVE_INFINITY;
        for (int i = 0; i < POLYGON.length; i++) {
            Point a = POLYGON[i];
            Point b = POLYGON[(i + 1) % POLYGON.length];
            Point edge = b.subtract(a);
            double lengthSquared = edge.lengthSquared();
            if (lengthSquared <= 1.0e-12) continue;
            double t = dot(point.subtract(a), edge) / lengthSquared;
            t = Math.max(0.0, Math.min(1.0, t));
            Point q = a.add(edge.scale(t));
            double length = Math.sqrt(lengthSquared);
            Point inward = new Point(edge.y / length, -edge.x / length);
            Point candidate = q.add(inward.scale(INWARD_EPSILON_RL));
            if (!containsOrOnBoundary(candidate)) continue;
            double distanceSquared = candidate.subtract(point).lengthSquared();
            if (distanceSquared < bestDistanceSquared) {
                bestDistanceSquared = distanceSquared;
                best = candidate;
            }
        }
        return best;
    }

    private static boolean containsOrOnBoundary(Point point) {
        boolean inside = false;
        for (int i = 0, j = POLYGON.length - 1; i < POLYGON.length; j = i++) {
            Point a = POLYGON[j];
            Point b = POLYGON[i];
            if (distanceToSegment(point, a, b) < 1.0e-5) return true;
            boolean crosses = ((a.y > point.y) != (b.y > point.y)) &&
                    (point.x < (b.x - a.x) * (point.y - a.y) / (b.y - a.y) + a.x);
            if (crosses) inside = !inside;
        }
        return inside;
    }

    private static Point toRl(double worldX, double worldZ) {
        return new Point((worldX - 0.5) * RL_UNITS_PER_BLOCK,
                         (worldZ - 0.5) * RL_UNITS_PER_BLOCK);
    }

    private static double distanceToSegment(Point p, Point a, Point b) {
        Point ab = b.subtract(a);
        double lengthSquared = ab.lengthSquared();
        if (lengthSquared <= 1.0e-12) return Math.sqrt(p.subtract(a).lengthSquared());
        double t = dot(p.subtract(a), ab) / lengthSquared;
        t = Math.max(0.0, Math.min(1.0, t));
        return Math.sqrt(p.subtract(a.add(ab.scale(t))).lengthSquared());
    }

    private static double dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }
    private static double cross(Point a, Point b) { return a.x * b.y - a.y * b.x; }

    private record Point(double x, double y) {
        Point add(Point o) { return new Point(x + o.x, y + o.y); }
        Point subtract(Point o) { return new Point(x - o.x, y - o.y); }
        Point scale(double s) { return new Point(x * s, y * s); }
        double lengthSquared() { return x * x + y * y; }
        double parameterFrom(Point start, Point delta) {
            double len = delta.lengthSquared();
            return len <= 1.0e-12 ? 0.0 : dot(subtract(start), delta) / len;
        }
    }
    private record EdgeHit(double t, Point inward, double normalMotion, boolean diagonal) {}
    private record EdgeNormal(Point inward) {}
}
