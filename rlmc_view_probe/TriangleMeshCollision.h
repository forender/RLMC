#pragma once

// SDK-independent experimental collision primitives. The live C0.6 runtime path consumes
// the canonical triangle list copied from the visible RMG1 cube packet. Its AABB is used
// only for broadphase rejection; sphere and vehicle narrowphase test actual triangles.
// Legacy AABB narrowphase helpers remain solely for historical regression comparisons.
// These are external fallbacks, not Rocket League native colliders/solver.
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace rlmc::triangle_mesh_collision
{
    struct Point3
    {
        float x = 0.0f;
        float y = 0.0f;
        float z = 0.0f;
    };

    struct Aabb
    {
        Point3 minimum{};
        Point3 maximum{};
    };

    struct SweepHit
    {
        float time = 0.0f;
        Point3 center{};
        Point3 normal{}; // Unit outward normal from the static box toward the moving body.
        float penetration = 0.0f;
    };

    struct OrientedBox
    {
        Point3 center{};
        Point3 axes[3]{{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}};
        Point3 halfExtents{59.0f, 42.0f, 18.0f};
    };

    inline bool IsFinite(Point3 p)
    {
        return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
    }

    inline float Dot(Point3 a, Point3 b)
    {
        return a.x * b.x + a.y * b.y + a.z * b.z;
    }

    inline Point3 Add(Point3 a, Point3 b)
    {
        return {a.x + b.x, a.y + b.y, a.z + b.z};
    }

    inline Point3 Subtract(Point3 a, Point3 b)
    {
        return {a.x - b.x, a.y - b.y, a.z - b.z};
    }

    inline Point3 Multiply(Point3 a, float scalar)
    {
        return {a.x * scalar, a.y * scalar, a.z * scalar};
    }

    inline Point3 Cross(Point3 a, Point3 b)
    {
        return {a.y * b.z - a.z * b.y,
                a.z * b.x - a.x * b.z,
                a.x * b.y - a.y * b.x};
    }

    inline float LengthSquared(Point3 p) { return Dot(p, p); }

    // Liquid volumes slow horizontal vehicle travel while preserving vertical jump/fall velocity.
    // Invalid factors are ignored so a malformed tuning value cannot create or reverse energy.
    inline Point3 DampHorizontalVelocity(Point3 velocity, float factor)
    {
        if (!IsFinite(velocity) || !std::isfinite(factor) || factor < 0.0f || factor > 1.0f)
            return velocity;
        return {velocity.x * factor, velocity.y * factor, velocity.z};
    }

    // Liquid drag rapidly reduces horizontal speed, but stops applying once the object is already
    // slow. If one tick would cross the threshold, land exactly on it; later ticks do not add
    // speed back if ordinary Rocket League friction takes the object below the threshold.
    inline Point3 DampHorizontalVelocityAboveThreshold(Point3 velocity, float factor, float minimumSpeed)
    {
        if (!IsFinite(velocity) || !std::isfinite(factor) || factor < 0.0f || factor > 1.0f ||
            !std::isfinite(minimumSpeed) || minimumSpeed < 0.0f)
            return velocity;

        const float horizontalSpeedSquared = velocity.x * velocity.x + velocity.y * velocity.y;
        if (!std::isfinite(horizontalSpeedSquared)) return velocity;
        const float horizontalSpeed = std::sqrt(horizontalSpeedSquared);
        if (horizontalSpeed <= minimumSpeed || horizontalSpeed <= 1.0e-6f) return velocity;

        float effectiveFactor = factor;
        const float dampedSpeed = horizontalSpeed * factor;
        if (dampedSpeed < minimumSpeed && minimumSpeed > 0.0f)
            effectiveFactor = minimumSpeed / horizontalSpeed;
        return {velocity.x * effectiveFactor, velocity.y * effectiveFactor, velocity.z};
    }

    inline bool Normalize(Point3 p, Point3& result)
    {
        const float lengthSquared = LengthSquared(p);
        if (!std::isfinite(lengthSquared) || lengthSquared <= 1.0e-12f)
            return false;
        result = Multiply(p, 1.0f / std::sqrt(lengthSquared));
        return IsFinite(result);
    }

    inline bool IsValidAabb(const Aabb& box)
    {
        return IsFinite(box.minimum) && IsFinite(box.maximum) &&
            box.minimum.x <= box.maximum.x && box.minimum.y <= box.maximum.y &&
            box.minimum.z <= box.maximum.z;
    }

    inline Point3 ClosestPointOnAabb(Point3 p, const Aabb& box)
    {
        return {
            (std::max)(box.minimum.x, (std::min)(box.maximum.x, p.x)),
            (std::max)(box.minimum.y, (std::min)(box.maximum.y, p.y)),
            (std::max)(box.minimum.z, (std::min)(box.maximum.z, p.z))
        };
    }

    inline float DistanceSquaredToAabb(Point3 p, const Aabb& box)
    {
        return LengthSquared(Subtract(p, ClosestPointOnAabb(p, box)));
    }

    inline bool IsStrictlyInside(Point3 p, const Aabb& box)
    {
        return p.x > box.minimum.x && p.x < box.maximum.x &&
            p.y > box.minimum.y && p.y < box.maximum.y &&
            p.z > box.minimum.z && p.z < box.maximum.z;
    }


    // Legacy sphere/AABB overlap helper retained for C0.1/C0.2 math regression tests only.
    // The runtime uses ComputeSphereTriangleMeshOverlap below.
    inline bool ComputeSphereAabbOverlap(Point3 center, Point3 previousCenter, bool hasPrevious,
                                         const Aabb& box, float radius, SweepHit& contact)
    {
        if (!IsFinite(center) || !IsValidAabb(box) || !std::isfinite(radius) || radius < 0.0f ||
            (hasPrevious && !IsFinite(previousCenter)))
            return false;

        const Point3 closest = ClosestPointOnAabb(center, box);
        const Point3 offset = Subtract(center, closest);
        const float distanceSquared = LengthSquared(offset);
        const float radiusSquared = radius * radius;
        if (!std::isfinite(distanceSquared) || distanceSquared > radiusSquared + 1.0e-3f)
            return false;

        Point3 normal{};
        float penetration = 0.0f;
        const float distance = std::sqrt((std::max)(0.0f, distanceSquared));
        if (distance > 1.0e-4f)
        {
            normal = Multiply(offset, 1.0f / distance);
            penetration = radius - distance;
            if (penetration <= 1.0e-3f)
                return false;
        }
        else
        {
            // The center is inside/on the AABB, so closestPoint==center. Prefer the
            // side through which the previous sample entered; this keeps a falling
            // sphere on the top face instead of choosing an arbitrary side face.
            struct EscapeFace { Point3 normal; float distance; bool preferred; };
            const Point3 boxCenter = Multiply(Add(box.minimum, box.maximum), 0.5f);
            const EscapeFace faces[6] = {
                {{-1.0f, 0.0f, 0.0f}, center.x - box.minimum.x,
                    hasPrevious && ((previousCenter.x < box.minimum.x && center.x >= box.minimum.x) ||
                                    (previousCenter.x < boxCenter.x && center.x > boxCenter.x))},
                {{ 1.0f, 0.0f, 0.0f}, box.maximum.x - center.x,
                    hasPrevious && ((previousCenter.x > box.maximum.x && center.x <= box.maximum.x) ||
                                    (previousCenter.x > boxCenter.x && center.x < boxCenter.x))},
                {{0.0f, -1.0f, 0.0f}, center.y - box.minimum.y,
                    hasPrevious && ((previousCenter.y < box.minimum.y && center.y >= box.minimum.y) ||
                                    (previousCenter.y < boxCenter.y && center.y > boxCenter.y))},
                {{0.0f,  1.0f, 0.0f}, box.maximum.y - center.y,
                    hasPrevious && ((previousCenter.y > box.maximum.y && center.y <= box.maximum.y) ||
                                    (previousCenter.y > boxCenter.y && center.y < boxCenter.y))},
                {{0.0f, 0.0f, -1.0f}, center.z - box.minimum.z,
                    hasPrevious && ((previousCenter.z < box.minimum.z && center.z >= box.minimum.z) ||
                                    (previousCenter.z < boxCenter.z && center.z > boxCenter.z))},
                {{0.0f, 0.0f,  1.0f}, box.maximum.z - center.z,
                    hasPrevious && ((previousCenter.z > box.maximum.z && center.z <= box.maximum.z) ||
                                    (previousCenter.z > boxCenter.z && center.z < boxCenter.z))}
            };
            int best = -1;
            float bestDistance = (std::numeric_limits<float>::max)();
            bool bestPreferred = false;
            for (int i = 0; i < 6; ++i)
            {
                const float faceDistance = (std::max)(0.0f, faces[i].distance);
                if ((faces[i].preferred && !bestPreferred) ||
                    (faces[i].preferred == bestPreferred && faceDistance < bestDistance))
                {
                    best = i;
                    bestDistance = faceDistance;
                    bestPreferred = faces[i].preferred;
                }
            }
            if (best < 0)
                return false;
            normal = faces[best].normal;
            penetration = radius + bestDistance;
        }

        if (!IsFinite(normal) || !std::isfinite(penetration) || penetration <= 1.0e-3f)
            return false;
        contact.time = 1.0f;
        contact.center = center;
        contact.normal = normal;
        contact.penetration = penetration;
        return true;
    }

    // Legacy exact swept sphere/AABB helper, retained for historical regression tests;
    // the runtime path uses SweepSphereAgainstTriangleMesh.
    inline bool SweepSphereAgainstAabb(Point3 from, Point3 to, const Aabb& box,
                                       float radius, SweepHit& hit)
    {
        if (!IsFinite(from) || !IsFinite(to) || !IsValidAabb(box) ||
            !std::isfinite(radius) || radius < 0.0f)
            return false;

        constexpr float kDistanceEpsilon = 1.0e-3f;
        const float radiusSquared = radius * radius;
        if (DistanceSquaredToAabb(from, box) < radiusSquared - kDistanceEpsilon)
            return false;

        const Point3 delta = Subtract(to, from);
        if (LengthSquared(delta) <= 1.0e-12f)
            return false;

        // Segment endpoints plus up to six times where a coordinate crosses a box plane.
        std::array<float, 8> breaks{};
        std::size_t breakCount = 0;
        breaks[breakCount++] = 0.0f;
        breaks[breakCount++] = 1.0f;
        const float origins[3] = {from.x, from.y, from.z};
        const float directions[3] = {delta.x, delta.y, delta.z};
        const float mins[3] = {box.minimum.x, box.minimum.y, box.minimum.z};
        const float maxs[3] = {box.maximum.x, box.maximum.y, box.maximum.z};
        for (int axis = 0; axis < 3; ++axis)
        {
            if (std::fabs(directions[axis]) <= 1.0e-8f)
                continue;
            const float tMin = (mins[axis] - origins[axis]) / directions[axis];
            const float tMax = (maxs[axis] - origins[axis]) / directions[axis];
            if (tMin > 0.0f && tMin < 1.0f) breaks[breakCount++] = tMin;
            if (tMax > 0.0f && tMax < 1.0f) breaks[breakCount++] = tMax;
        }
        std::sort(breaks.begin(), breaks.begin() + breakCount);

        constexpr float kTimeEpsilon = 1.0e-5f;
        for (std::size_t interval = 0; interval + 1 < breakCount; ++interval)
        {
            const float begin = breaks[interval];
            const float end = breaks[interval + 1];
            if (end < begin || end - begin <= 1.0e-8f)
                continue;
            const float middle = 0.5f * (begin + end);
            const float middlePoint[3] = {
                origins[0] + directions[0] * middle,
                origins[1] + directions[1] * middle,
                origins[2] + directions[2] * middle
            };

            // distance^2(t) = A*t^2 + B*t + C for the current closest AABB feature.
            float a = 0.0f, b = 0.0f, c = -radiusSquared;
            for (int axis = 0; axis < 3; ++axis)
            {
                float feature = 0.0f;
                bool outside = false;
                if (middlePoint[axis] < mins[axis]) { feature = mins[axis]; outside = true; }
                else if (middlePoint[axis] > maxs[axis]) { feature = maxs[axis]; outside = true; }
                if (!outside)
                    continue;
                const float offset = origins[axis] - feature;
                a += directions[axis] * directions[axis];
                b += 2.0f * directions[axis] * offset;
                c += offset * offset;
            }
            if (a <= 1.0e-12f)
                continue;
            float discriminant = b * b - 4.0f * a * c;
            if (discriminant < -kDistanceEpsilon)
                continue;
            discriminant = (std::max)(0.0f, discriminant);
            const float root = std::sqrt(discriminant);
            const float roots[2] = {(-b - root) / (2.0f * a), (-b + root) / (2.0f * a)};
            for (float candidate : roots)
            {
                if (candidate < begin - kTimeEpsilon || candidate > end + kTimeEpsilon ||
                    candidate < -kTimeEpsilon || candidate > 1.0f + kTimeEpsilon)
                    continue;
                candidate = (std::max)(0.0f, (std::min)(1.0f, candidate));
                // Only accept an entering root. A tangent root produces no impulse unless
                // numerical noise also says the body is approaching along the normal.
                const float derivative = 2.0f * a * candidate + b;
                if (derivative > 1.0e-3f)
                    continue;

                const Point3 center = Add(from, Multiply(delta, candidate));
                const Point3 closest = ClosestPointOnAabb(center, box);
                Point3 normal{};
                if (!Normalize(Subtract(center, closest), normal))
                    continue;
                hit.time = candidate;
                hit.center = center;
                hit.normal = normal;
                hit.penetration = 0.0f;
                return true;
            }
        }
        return false;
    }


    // Canonical collision primitive for the visible Minecraft collision mesh. Runtime collision
    // triangles are copied from the exact non-indexed vertex triplets in RMG1 Packet;
    // the AABB is retained only for broadphase rejection.
    struct Triangle
    {
        Point3 a{};
        Point3 b{};
        Point3 c{};
        // Every triangle stays in the closed baked block mesh for inside tests. Only exposed
        // triangles participate in contact response; faces shared by adjacent solid blocks are hidden.
        bool contactEnabled = true;
    };

    inline bool TriangleNormal(const Triangle& tri, Point3& normal)
    {
        return Normalize(Cross(Subtract(tri.b, tri.a), Subtract(tri.c, tri.a)), normal);
    }

    // Per-block RLMV collision meshes are frequently open surfaces because Minecraft omits
    // quads hidden by adjacent blocks. Point-in-polyhedron recovery is only valid when the
    // mesh is actually watertight. Cache this result once when a block enters the collision
    // cache instead of running an O(n^2) topology check in every physics tick.
    inline bool IsClosedTriangleMesh(const Triangle* triangles, std::size_t triangleCount,
                                     float vertexTolerance = 0.01f)
    {
        if (triangles == nullptr || triangleCount < 4 || triangleCount > 64 ||
            !std::isfinite(vertexTolerance) || vertexTolerance <= 0.0f) return false;
        struct Edge { Point3 a; Point3 b; };
        std::array<Edge, 192> edges{};
        std::size_t edgeCount = 0;
        const float toleranceSquared = vertexTolerance * vertexTolerance;
        for (std::size_t i = 0; i < triangleCount; ++i)
        {
            const Triangle& tri = triangles[i];
            Point3 normal{};
            if (!IsFinite(tri.a) || !IsFinite(tri.b) || !IsFinite(tri.c) || !TriangleNormal(tri, normal))
                return false;
            const Point3 vertices[3] = {tri.a, tri.b, tri.c};
            for (int e = 0; e < 3; ++e)
            {
                const Point3 a = vertices[e];
                const Point3 b = vertices[(e + 1) % 3];
                if (LengthSquared(Subtract(a, b)) <= toleranceSquared) return false;
                edges[edgeCount++] = {a, b};
            }
        }
        const auto samePoint = [toleranceSquared](Point3 a, Point3 b)
        {
            return LengthSquared(Subtract(a, b)) <= toleranceSquared;
        };
        for (std::size_t i = 0; i < edgeCount; ++i)
        {
            unsigned matches = 0;
            for (std::size_t j = 0; j < edgeCount; ++j)
            {
                if (samePoint(edges[i].a, edges[j].a) && samePoint(edges[i].b, edges[j].b)) ++matches;
                else if (samePoint(edges[i].a, edges[j].b) && samePoint(edges[i].b, edges[j].a)) ++matches;
                if (matches > 2) return false;
            }
            // Include the edge itself plus exactly one matching edge from its neighbor.
            if (matches != 2) return false;
        }
        return true;
    }

    inline Point3 ClosestPointOnTriangle(Point3 p, const Triangle& tri)
    {
        const Point3 ab = Subtract(tri.b, tri.a);
        const Point3 ac = Subtract(tri.c, tri.a);
        const Point3 ap = Subtract(p, tri.a);
        const float d1 = Dot(ab, ap);
        const float d2 = Dot(ac, ap);
        if (d1 <= 0.0f && d2 <= 0.0f) return tri.a;

        const Point3 bp = Subtract(p, tri.b);
        const float d3 = Dot(ab, bp);
        const float d4 = Dot(ac, bp);
        if (d3 >= 0.0f && d4 <= d3) return tri.b;

        const float vc = d1 * d4 - d3 * d2;
        if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
            return Add(tri.a, Multiply(ab, d1 / (d1 - d3)));

        const Point3 cp = Subtract(p, tri.c);
        const float d5 = Dot(ab, cp);
        const float d6 = Dot(ac, cp);
        if (d6 >= 0.0f && d5 <= d6) return tri.c;

        const float vb = d5 * d2 - d1 * d6;
        if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
            return Add(tri.a, Multiply(ac, d2 / (d2 - d6)));

        const float va = d3 * d6 - d5 * d4;
        if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
            return Add(tri.b, Multiply(Subtract(tri.c, tri.b), (d4 - d3) / ((d4 - d3) + (d5 - d6))));

        const float denominator = va + vb + vc;
        if (std::fabs(denominator) <= 1.0e-12f) return tri.a;
        const float inverse = 1.0f / denominator;
        return Add(tri.a, Add(Multiply(ab, vb * inverse), Multiply(ac, vc * inverse)));
    }

    inline bool PointInTriangle(Point3 p, const Triangle& tri, float edgeTolerance = 1.0e-4f)
    {
        const Point3 v0 = Subtract(tri.b, tri.a);
        const Point3 v1 = Subtract(tri.c, tri.a);
        const Point3 v2 = Subtract(p, tri.a);
        const float d00 = Dot(v0, v0);
        const float d01 = Dot(v0, v1);
        const float d11 = Dot(v1, v1);
        const float d20 = Dot(v2, v0);
        const float d21 = Dot(v2, v1);
        const float denominator = d00 * d11 - d01 * d01;
        if (!std::isfinite(denominator) || std::fabs(denominator) <= 1.0e-12f) return false;
        const float v = (d11 * d20 - d01 * d21) / denominator;
        const float w = (d00 * d21 - d01 * d20) / denominator;
        const float u = 1.0f - v - w;
        return u >= -edgeTolerance && v >= -edgeTolerance && w >= -edgeTolerance;
    }

    inline bool PointInsideTriangleMesh(Point3 point, const Triangle* triangles, std::size_t triangleCount,
                                        bool meshIsClosed = true)
    {
        if (!meshIsClosed || !IsFinite(point) || triangles == nullptr || triangleCount < 4 || triangleCount > 64)
            return false;
        // Non-axis-aligned ray avoids coinciding with the mesh's axis-aligned faces/diagonals.
        Point3 ray{};
        if (!Normalize({1.0f, 0.37139067f, 0.529108f}, ray)) return false;
        std::array<float, 64> intersections{};
        std::size_t intersectionCount = 0;
        constexpr float epsilon = 1.0e-5f;
        for (std::size_t i = 0; i < triangleCount; ++i)
        {
            const Triangle& tri = triangles[i];
            const Point3 edge1 = Subtract(tri.b, tri.a);
            const Point3 edge2 = Subtract(tri.c, tri.a);
            const Point3 h = Cross(ray, edge2);
            const float determinant = Dot(edge1, h);
            if (std::fabs(determinant) <= epsilon) continue;
            const float inverse = 1.0f / determinant;
            const Point3 s = Subtract(point, tri.a);
            const float u = inverse * Dot(s, h);
            if (u < -epsilon || u > 1.0f + epsilon) continue;
            const Point3 q = Cross(s, edge1);
            const float v = inverse * Dot(ray, q);
            if (v < -epsilon || u + v > 1.0f + epsilon) continue;
            const float t = inverse * Dot(edge2, q);
            if (t <= epsilon || !std::isfinite(t) || intersectionCount >= intersections.size()) continue;
            intersections[intersectionCount++] = t;
        }
        if (intersectionCount == 0) return false;
        std::sort(intersections.begin(), intersections.begin() + intersectionCount);
        std::size_t uniqueHits = 0;
        float previousT = -(std::numeric_limits<float>::max)();
        for (std::size_t i = 0; i < intersectionCount; ++i)
        {
            if (uniqueHits == 0 || std::fabs(intersections[i] - previousT) > 1.0e-3f)
            {
                ++uniqueHits;
                previousT = intersections[i];
            }
        }
        return (uniqueHits & 1u) != 0u;
    }

    inline bool SegmentBoundsMayIntersect(Point3 from, Point3 to, const Aabb& bounds, Point3 margin)
    {
        if (!IsFinite(from) || !IsFinite(to) || !IsFinite(margin) || !IsValidAabb(bounds) ||
            margin.x < 0.0f || margin.y < 0.0f || margin.z < 0.0f) return false;
        const Point3 low{(std::min)(from.x, to.x), (std::min)(from.y, to.y), (std::min)(from.z, to.z)};
        const Point3 high{(std::max)(from.x, to.x), (std::max)(from.y, to.y), (std::max)(from.z, to.z)};
        return high.x >= bounds.minimum.x - margin.x && low.x <= bounds.maximum.x + margin.x &&
               high.y >= bounds.minimum.y - margin.y && low.y <= bounds.maximum.y + margin.y &&
               high.z >= bounds.minimum.z - margin.z && low.z <= bounds.maximum.z + margin.z;
    }

    inline bool ComputeSphereTriangleMeshOverlap(Point3 center, Point3 previousCenter, bool hasPrevious,
                                                  const Triangle* triangles, std::size_t triangleCount,
                                                  const Aabb& broadphaseBounds, float radius, SweepHit& contact,
                                                  bool meshIsClosed = true)
    {
        if (!IsFinite(center) || (hasPrevious && !IsFinite(previousCenter)) || triangles == nullptr ||
            triangleCount == 0 || !IsValidAabb(broadphaseBounds) || !std::isfinite(radius) || radius < 0.0f)
            return false;
        if (!SegmentBoundsMayIntersect(center, center, broadphaseBounds, {radius, radius, radius}))
            return false;

        float closestDistanceSquared = (std::numeric_limits<float>::max)();
        Point3 closestPoint{};
        Point3 closestNormal{};
        std::size_t closestTriangle = 0;
        for (std::size_t i = 0; i < triangleCount; ++i)
        {
            if (!triangles[i].contactEnabled) continue;
            Point3 faceNormal{};
            if (!TriangleNormal(triangles[i], faceNormal)) continue;
            const Point3 candidate = ClosestPointOnTriangle(center, triangles[i]);
            const float distanceSquared = LengthSquared(Subtract(center, candidate));
            if (std::isfinite(distanceSquared) && distanceSquared < closestDistanceSquared)
            {
                closestDistanceSquared = distanceSquared;
                closestPoint = candidate;
                closestNormal = faceNormal;
                closestTriangle = i;
            }
        }
        if (closestDistanceSquared == (std::numeric_limits<float>::max)()) return false;

        const bool inside = PointInsideTriangleMesh(center, triangles, triangleCount, meshIsClosed);
        const float distance = std::sqrt((std::max)(0.0f, closestDistanceSquared));
        Point3 normal{};
        float penetration = 0.0f;
        if (inside)
        {
            // For a point embedded in a closed mesh, push toward the nearest surface and
            // completely clear the solid volume; surface-only overlap tests cannot do this.
            if (!Normalize(Subtract(closestPoint, center), normal))
                normal = closestNormal;
            penetration = distance + radius;
        }
        else
        {
            if (distance > radius + 0.05f) return false;
            if (distance > 1.0e-4f)
                normal = Multiply(Subtract(center, closestPoint), 1.0f / distance);
            else
            {
                normal = closestNormal;
                if (hasPrevious)
                {
                    const float previousSide = Dot(Subtract(previousCenter, triangles[closestTriangle].a), closestNormal);
                    if (previousSide < 0.0f) normal = Multiply(normal, -1.0f);
                    else if (std::fabs(previousSide) <= 1.0e-4f &&
                             Dot(Subtract(center, previousCenter), normal) < 0.0f)
                        normal = Multiply(normal, -1.0f);
                }
                else if (Dot(Subtract(center, Multiply(Add(broadphaseBounds.minimum, broadphaseBounds.maximum), 0.5f)), normal) < 0.0f)
                    normal = Multiply(normal, -1.0f);
            }
            penetration = (std::max)(0.0f, radius - distance);
        }
        if (!IsFinite(normal) || !std::isfinite(penetration) || LengthSquared(normal) < 0.5f) return false;
        contact.time = 1.0f;
        contact.center = center;
        contact.normal = normal;
        contact.penetration = penetration;
        return true;
    }

    inline bool SweepSphereAgainstTriangle(Point3 from, Point3 to, const Triangle& tri,
                                           float radius, SweepHit& hit)
    {
        if (!tri.contactEnabled || !IsFinite(from) || !IsFinite(to) || !std::isfinite(radius) || radius < 0.0f) return false;
        Point3 faceNormal{};
        if (!TriangleNormal(tri, faceNormal)) return false;
        const Point3 delta = Subtract(to, from);
        if (LengthSquared(delta) <= 1.0e-12f) return false;
        float bestTime = (std::numeric_limits<float>::max)();
        Point3 bestNormal{};
        const auto consider = [&](float t, Point3 normal)
        {
            if (t < -1.0e-5f || t > 1.0f + 1.0e-5f || !IsFinite(normal)) return;
            t = (std::max)(0.0f, (std::min)(1.0f, t));
            Point3 unit{};
            if (!Normalize(normal, unit) || Dot(delta, unit) >= -1.0e-4f) return;
            if (t < bestTime) { bestTime = t; bestNormal = unit; }
        };

        // Face candidates: the sphere center reaches either offset triangle plane, and its
        // projected contact point must lie inside the real triangle.
        const float startDistance = Dot(Subtract(from, tri.a), faceNormal);
        const float endDistance = Dot(Subtract(to, tri.a), faceNormal);
        for (float side : {1.0f, -1.0f})
        {
            const float d0 = startDistance * side;
            const float d1 = endDistance * side;
            if (d0 + 1.0e-4f < radius || d1 > radius || d1 >= d0 - 1.0e-6f) continue;
            const float t = (d0 - radius) / (d0 - d1);
            if (t < -1.0e-5f || t > 1.0f + 1.0e-5f) continue;
            const Point3 center = Add(from, Multiply(delta, t));
            const Point3 projected = Subtract(center, Multiply(faceNormal, side * radius));
            if (PointInTriangle(projected, tri)) consider(t, Multiply(faceNormal, side));
        }

        // Edge cylinders (capsules' cylindrical middle): solve squared distance to the
        // infinite edge line, then constrain the projected coordinate to the finite edge.
        const Point3 vertices[3] = {tri.a, tri.b, tri.c};
        for (int edgeIndex = 0; edgeIndex < 3; ++edgeIndex)
        {
            const Point3 a = vertices[edgeIndex];
            const Point3 edge = Subtract(vertices[(edgeIndex + 1) % 3], a);
            const float edgeLengthSquared = LengthSquared(edge);
            if (edgeLengthSquared <= 1.0e-12f) continue;
            const Point3 startOffset = Subtract(from, a);
            const Point3 startPerpendicular = Subtract(startOffset, Multiply(edge, Dot(startOffset, edge) / edgeLengthSquared));
            const Point3 deltaPerpendicular = Subtract(delta, Multiply(edge, Dot(delta, edge) / edgeLengthSquared));
            const float qa = LengthSquared(deltaPerpendicular);
            const float qb = 2.0f * Dot(startPerpendicular, deltaPerpendicular);
            const float qc = LengthSquared(startPerpendicular) - radius * radius;
            if (qa <= 1.0e-12f) continue;
            const float discriminant = qb * qb - 4.0f * qa * qc;
            if (discriminant < 0.0f) continue;
            const float root = std::sqrt((std::max)(0.0f, discriminant));
            const float roots[2] = {(-qb - root) / (2.0f * qa), (-qb + root) / (2.0f * qa)};
            for (float t : roots)
            {
                if (t < -1.0e-5f || t > 1.0f + 1.0e-5f) continue;
                const Point3 center = Add(from, Multiply(delta, t));
                const float u = Dot(Subtract(center, a), edge) / edgeLengthSquared;
                if (u < -1.0e-4f || u > 1.0f + 1.0e-4f) continue;
                const Point3 edgePoint = Add(a, Multiply(edge, (std::max)(0.0f, (std::min)(1.0f, u))));
                consider(t, Subtract(center, edgePoint));
            }
        }

        // Vertex spheres complete the Minkowski boundary at all mesh corners.
        for (Point3 vertex : vertices)
        {
            const Point3 m = Subtract(from, vertex);
            const float qa = LengthSquared(delta);
            const float qb = 2.0f * Dot(m, delta);
            const float qc = LengthSquared(m) - radius * radius;
            const float discriminant = qb * qb - 4.0f * qa * qc;
            if (qa <= 1.0e-12f || discriminant < 0.0f) continue;
            const float root = std::sqrt((std::max)(0.0f, discriminant));
            const float roots[2] = {(-qb - root) / (2.0f * qa), (-qb + root) / (2.0f * qa)};
            for (float t : roots)
            {
                if (t < -1.0e-5f || t > 1.0f + 1.0e-5f) continue;
                const Point3 center = Add(from, Multiply(delta, t));
                consider(t, Subtract(center, vertex));
            }
        }

        if (!std::isfinite(bestTime)) return false;
        hit.time = bestTime;
        hit.center = Add(from, Multiply(delta, bestTime));
        hit.normal = bestNormal;
        hit.penetration = 0.0f;
        return true;
    }

    inline bool SweepSphereAgainstTriangleMesh(Point3 from, Point3 to, const Triangle* triangles,
                                               std::size_t triangleCount, const Aabb& broadphaseBounds,
                                               float radius, SweepHit& hit, bool meshIsClosed = true)
    {
        if (triangles == nullptr || triangleCount == 0 || !std::isfinite(radius) || radius < 0.0f ||
            !SegmentBoundsMayIntersect(from, to, broadphaseBounds, {radius, radius, radius})) return false;
        SweepHit startOverlap{};
        if (ComputeSphereTriangleMeshOverlap(from, from, false, triangles, triangleCount,
                                             broadphaseBounds, radius, startOverlap, meshIsClosed) &&
            startOverlap.penetration > 0.05f &&
            Dot(Subtract(to, from), startOverlap.normal) < -1.0e-4f)
        {
            // A previous physics sample may have ended slightly inside a mesh. Do not discard
            // the whole CCD sweep: resolve the existing penetration at t=0 before it can tunnel
            // through the far side on a high-speed segment.
            hit.time = 0.0f;
            hit.center = from;
            hit.normal = startOverlap.normal;
            hit.penetration = startOverlap.penetration;
            return IsFinite(hit.center) && IsFinite(hit.normal) && std::isfinite(hit.penetration);
        }
        bool found = false;
        float earliest = (std::numeric_limits<float>::max)();
        Point3 combinedNormal{};
        Point3 fallbackNormal{};
        float strongestApproach = -1.0f;
        for (std::size_t i = 0; i < triangleCount; ++i)
        {
            SweepHit candidate{};
            if (!SweepSphereAgainstTriangle(from, to, triangles[i], radius, candidate)) continue;
            const float approach = -Dot(Subtract(to, from), candidate.normal);
            if (candidate.time < earliest - 1.0e-4f)
            {
                found = true;
                earliest = candidate.time;
                combinedNormal = candidate.normal;
                fallbackNormal = candidate.normal;
                strongestApproach = approach;
            }
            else if (std::fabs(candidate.time - earliest) <= 1.0e-4f)
            {
                combinedNormal = Add(combinedNormal, candidate.normal);
                if (approach > strongestApproach)
                {
                    strongestApproach = approach;
                    fallbackNormal = candidate.normal;
                }
            }
        }
        if (!found) return false;
        Point3 normal{};
        // At mesh corners, adjacent triangles can provide opposite or nearly cancelling
        // normals because their face winding differs. Prefer the combined edge/corner normal,
        // but retain the strongest incoming face as a stable fallback instead of dropping CCD.
        if (!Normalize(combinedNormal, normal)) normal = fallbackNormal;
        if (!IsFinite(normal) || LengthSquared(normal) < 0.5f) return false;
        if (Dot(Subtract(to, from), normal) >= -1.0e-4f)
        {
            normal = fallbackNormal;
            if (Dot(Subtract(to, from), normal) >= -1.0e-4f) return false;
        }
        hit.time = earliest;
        hit.center = Add(from, Multiply(Subtract(to, from), earliest));
        hit.normal = normal;
        hit.penetration = 0.0f;
        return true;
    }

    inline bool ReflectVelocity(Point3 velocity, Point3 outwardNormal,
                                float restitution, float minimumApproachSpeed,
                                Point3& reflected)
    {
        if (!IsFinite(velocity) || !IsFinite(outwardNormal) ||
            !std::isfinite(restitution) || restitution < 0.0f || restitution > 1.0f ||
            !std::isfinite(minimumApproachSpeed) || minimumApproachSpeed < 0.0f)
            return false;

        const float normalSpeed = Dot(velocity, outwardNormal);
        if (!std::isfinite(normalSpeed) || normalSpeed >= -minimumApproachSpeed)
            return false;

        reflected = Subtract(velocity, Multiply(outwardNormal, (1.0f + restitution) * normalSpeed));
        return IsFinite(reflected);
    }


    // Stable one-sided contact response: bounce only on a meaningful impact; for slow
    // inward motion (gravity/resting contact), remove only the inward normal component.
    // This prevents repeated tiny penetrations from accumulating until the body tunnels.
    inline bool ResolveVelocityAgainstNormal(Point3 velocity, Point3 outwardNormal,
                                             float restitution, float minimumApproachSpeed,
                                             Point3& resolved, bool& bounced)
    {
        if (!IsFinite(velocity) || !IsFinite(outwardNormal) ||
            !std::isfinite(restitution) || restitution < 0.0f || restitution > 1.0f ||
            !std::isfinite(minimumApproachSpeed) || minimumApproachSpeed < 0.0f ||
            std::fabs(LengthSquared(outwardNormal) - 1.0f) > 0.02f)
            return false;

        const float normalSpeed = Dot(velocity, outwardNormal);
        if (!std::isfinite(normalSpeed))
            return false;
        bounced = false;
        if (normalSpeed >= 0.0f)
        {
            resolved = velocity;
            return true;
        }
        if (-normalSpeed > minimumApproachSpeed && restitution > 0.0f)
        {
            bounced = ReflectVelocity(velocity, outwardNormal, restitution, minimumApproachSpeed, resolved);
            return bounced;
        }
        resolved = Subtract(velocity, Multiply(outwardNormal, normalSpeed));
        return IsFinite(resolved);
    }

    // Unreal/UE-style rotator (pitch, yaw, roll) axes expressed in Rocket League world axes.
    inline bool AxesFromRotatorRadians(float pitch, float yaw, float roll, Point3 axes[3])
    {
        if (!std::isfinite(pitch) || !std::isfinite(yaw) || !std::isfinite(roll))
            return false;
        const float sp = std::sin(pitch), cp = std::cos(pitch);
        const float sy = std::sin(yaw), cy = std::cos(yaw);
        const float sr = std::sin(roll), cr = std::cos(roll);
        axes[0] = {cp * cy, cp * sy, sp};
        axes[1] = {sr * sp * cy - cr * sy, sr * sp * sy + cr * cy, -sr * cp};
        axes[2] = {-(cr * sp * cy + sr * sy), cy * sr - cr * sp * sy, cr * cp};
        Point3 normalized{};
        for (int i = 0; i < 3; ++i)
        {
            if (!Normalize(axes[i], normalized)) return false;
            axes[i] = normalized;
        }
        return true;
    }

    inline bool OverlapObbAabb(const OrientedBox& obb, const Aabb& box,
                               Point3 motion, Point3& outwardNormal, float& penetration)
    {
        if (!IsFinite(obb.center) || !IsFinite(obb.halfExtents) || !IsFinite(motion) || !IsValidAabb(box) ||
            obb.halfExtents.x < 0.0f || obb.halfExtents.y < 0.0f || obb.halfExtents.z < 0.0f)
            return false;
        for (int i = 0; i < 3; ++i)
            if (!IsFinite(obb.axes[i]) || std::fabs(LengthSquared(obb.axes[i]) - 1.0f) > 0.01f)
                return false;

        const Point3 boxCenter = Multiply(Add(box.minimum, box.maximum), 0.5f);
        const Point3 boxExtent = Multiply(Subtract(box.maximum, box.minimum), 0.5f);
        const Point3 centerDelta = Subtract(obb.center, boxCenter);
        const Point3 boxAxes[3] = {{1.0f,0.0f,0.0f}, {0.0f,1.0f,0.0f}, {0.0f,0.0f,1.0f}};
        const Point3 crossAxes[9] = {
            Cross(obb.axes[0], boxAxes[0]), Cross(obb.axes[0], boxAxes[1]), Cross(obb.axes[0], boxAxes[2]),
            Cross(obb.axes[1], boxAxes[0]), Cross(obb.axes[1], boxAxes[1]), Cross(obb.axes[1], boxAxes[2]),
            Cross(obb.axes[2], boxAxes[0]), Cross(obb.axes[2], boxAxes[1]), Cross(obb.axes[2], boxAxes[2])
        };
        Point3 tests[15];
        for (int i = 0; i < 3; ++i) tests[i] = boxAxes[i];
        for (int i = 0; i < 3; ++i) tests[3 + i] = obb.axes[i];
        for (int i = 0; i < 9; ++i) tests[6 + i] = crossAxes[i];

        float minimumOverlap = (std::numeric_limits<float>::max)();
        Point3 bestNormal{};
        bool bestAxisPreferred = false;
        for (Point3 candidateAxis : tests)
        {
            Point3 axis{};
            if (!Normalize(candidateAxis, axis))
                continue; // Parallel box axes yield a zero cross product.
            const float obbRadius =
                obb.halfExtents.x * std::fabs(Dot(obb.axes[0], axis)) +
                obb.halfExtents.y * std::fabs(Dot(obb.axes[1], axis)) +
                obb.halfExtents.z * std::fabs(Dot(obb.axes[2], axis));
            const float aabbRadius = boxExtent.x * std::fabs(axis.x) +
                boxExtent.y * std::fabs(axis.y) + boxExtent.z * std::fabs(axis.z);
            const float signedDistance = Dot(centerDelta, axis);
            const float range = obbRadius + aabbRadius;
            const float overlap = range - std::fabs(signedDistance);
            if (overlap < -1.0e-4f)
                return false;
            // If this sample has already crossed the center plane, keep the normal
            // pointing back toward the side the box came from. Otherwise a car that
            // penetrates deeply from above could be pushed downward through the cube.
            const float previousDistance = Dot(Subtract(centerDelta, motion), axis);
            float sign = signedDistance >= 0.0f ? 1.0f : -1.0f;
            const bool previousSidePreferred = previousDistance > range + 1.0e-4f ||
                previousDistance < -range - 1.0e-4f || previousDistance * signedDistance < -1.0e-4f;
            if (previousDistance > range + 1.0e-4f)
                sign = 1.0f;
            else if (previousDistance < -range - 1.0e-4f)
                sign = -1.0f;
            else if (previousDistance * signedDistance < -1.0e-4f)
                sign = previousDistance > 0.0f ? 1.0f : -1.0f;
            else if (std::fabs(signedDistance) <= 1.0e-4f && Dot(motion, axis) > 0.0f)
                sign = -1.0f;
            const float directionalOverlap = range - signedDistance * sign;
            if ((previousSidePreferred && !bestAxisPreferred) ||
                (previousSidePreferred == bestAxisPreferred && directionalOverlap < minimumOverlap))
            {
                minimumOverlap = (std::max)(0.0f, directionalOverlap);
                bestNormal = Multiply(axis, sign);
                bestAxisPreferred = previousSidePreferred;
            }
        }
        if (LengthSquared(bestNormal) < 0.5f)
            return false;
        outwardNormal = bestNormal;
        penetration = minimumOverlap;
        return true;
    }

    // Legacy continuous SAT sweep of a translating OBB against an AABB; retained for
    // regression tests. The Stage C0.6 runtime calls SweepObbAgainstTriangleMesh instead.
    inline bool SweepObbAgainstAabb(Point3 from, Point3 to, const Point3 axes[3],
                                    Point3 halfExtents, const Aabb& box, SweepHit& hit)
    {
        if (!IsFinite(from) || !IsFinite(to) || !IsFinite(halfExtents) || !IsValidAabb(box) ||
            halfExtents.x < 0.0f || halfExtents.y < 0.0f || halfExtents.z < 0.0f)
            return false;
        OrientedBox obb{};
        obb.center = from;
        obb.halfExtents = halfExtents;
        for (int i = 0; i < 3; ++i)
        {
            obb.axes[i] = axes[i];
            if (!IsFinite(axes[i]) || std::fabs(LengthSquared(axes[i]) - 1.0f) > 0.01f)
                return false;
        }

        Point3 startNormal{};
        float startPenetration = 0.0f;
        const Point3 delta = Subtract(to, from);
        if (OverlapObbAabb(obb, box, delta, startNormal, startPenetration))
            return false;
        if (LengthSquared(delta) <= 1.0e-12f)
            return false;

        const Point3 boxCenter = Multiply(Add(box.minimum, box.maximum), 0.5f);
        const Point3 boxExtent = Multiply(Subtract(box.maximum, box.minimum), 0.5f);
        const Point3 centerDelta = Subtract(from, boxCenter);
        const Point3 boxAxes[3] = {{1.0f,0.0f,0.0f}, {0.0f,1.0f,0.0f}, {0.0f,0.0f,1.0f}};
        const Point3 crossAxes[9] = {
            Cross(obb.axes[0], boxAxes[0]), Cross(obb.axes[0], boxAxes[1]), Cross(obb.axes[0], boxAxes[2]),
            Cross(obb.axes[1], boxAxes[0]), Cross(obb.axes[1], boxAxes[1]), Cross(obb.axes[1], boxAxes[2]),
            Cross(obb.axes[2], boxAxes[0]), Cross(obb.axes[2], boxAxes[1]), Cross(obb.axes[2], boxAxes[2])
        };
        Point3 tests[15];
        for (int i = 0; i < 3; ++i) tests[i] = boxAxes[i];
        for (int i = 0; i < 3; ++i) tests[3 + i] = obb.axes[i];
        for (int i = 0; i < 9; ++i) tests[6 + i] = crossAxes[i];

        constexpr float kParallelEpsilon = 1.0e-7f;
        constexpr float kTimeEpsilon = 1.0e-5f;
        float enterTime = -(std::numeric_limits<float>::max)();
        float exitTime = (std::numeric_limits<float>::max)();
        Point3 normalSum{};
        Point3 latestNormal{};
        for (Point3 candidateAxis : tests)
        {
            Point3 axis{};
            if (!Normalize(candidateAxis, axis))
                continue;
            const float obbRadius =
                obb.halfExtents.x * std::fabs(Dot(obb.axes[0], axis)) +
                obb.halfExtents.y * std::fabs(Dot(obb.axes[1], axis)) +
                obb.halfExtents.z * std::fabs(Dot(obb.axes[2], axis));
            const float aabbRadius = boxExtent.x * std::fabs(axis.x) +
                boxExtent.y * std::fabs(axis.y) + boxExtent.z * std::fabs(axis.z);
            const float range = obbRadius + aabbRadius;
            const float originDistance = Dot(centerDelta, axis);
            const float axisSpeed = Dot(delta, axis);

            if (std::fabs(axisSpeed) <= kParallelEpsilon)
            {
                if (std::fabs(originDistance) > range + 1.0e-4f)
                    return false;
                continue;
            }

            float tNear = (-range - originDistance) / axisSpeed;
            float tFar = (range - originDistance) / axisSpeed;
            if (tNear > tFar) std::swap(tNear, tFar);
            if (tNear > enterTime + kTimeEpsilon)
            {
                enterTime = tNear;
                const float atEntry = originDistance + axisSpeed * tNear;
                const float sign = atEntry >= 0.0f ? 1.0f : -1.0f;
                latestNormal = Multiply(axis, sign);
                normalSum = latestNormal;
            }
            else if (std::fabs(tNear - enterTime) <= kTimeEpsilon && tNear >= -kTimeEpsilon)
            {
                const float atEntry = originDistance + axisSpeed * tNear;
                const float sign = atEntry >= 0.0f ? 1.0f : -1.0f;
                normalSum = Add(normalSum, Multiply(axis, sign));
            }
            exitTime = (std::min)(exitTime, tFar);
            if (enterTime > exitTime + kTimeEpsilon)
                return false;
        }

        if (!std::isfinite(enterTime) || enterTime < -kTimeEpsilon || enterTime > 1.0f + kTimeEpsilon ||
            exitTime < -kTimeEpsilon || enterTime > exitTime + kTimeEpsilon)
            return false;
        enterTime = (std::max)(0.0f, (std::min)(1.0f, enterTime));
        Point3 normal{};
        if (!Normalize(normalSum, normal) && !Normalize(latestNormal, normal))
            return false;

        hit.time = enterTime;
        hit.center = Add(from, Multiply(delta, enterTime));
        hit.normal = normal;
        hit.penetration = 0.0f;
        return IsFinite(hit.center) && IsFinite(hit.normal);
    }
    inline void BuildObbTriangleAxes(const Point3 boxAxes[3], const Triangle& tri, Point3 axes[13])
    {
        const Point3 edges[3] = {Subtract(tri.b, tri.a), Subtract(tri.c, tri.b), Subtract(tri.a, tri.c)};
        axes[0] = boxAxes[0]; axes[1] = boxAxes[1]; axes[2] = boxAxes[2];
        Point3 normal{};
        if (!TriangleNormal(tri, normal)) normal = {};
        axes[3] = normal;
        std::size_t index = 4;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                axes[index++] = Cross(boxAxes[i], edges[j]);
    }

    inline float ObbSupportRadius(Point3 halfExtents, const Point3 axes[3], Point3 axis)
    {
        return halfExtents.x * std::fabs(Dot(axes[0], axis)) +
               halfExtents.y * std::fabs(Dot(axes[1], axis)) +
               halfExtents.z * std::fabs(Dot(axes[2], axis));
    }

    inline bool OverlapObbTriangle(const OrientedBox& obb, Point3 motion, const Triangle& tri,
                                   Point3& outwardNormal, float& penetration)
    {
        if (!IsFinite(obb.center) || !IsFinite(obb.halfExtents) || !IsFinite(motion) ||
            obb.halfExtents.x < 0.0f || obb.halfExtents.y < 0.0f || obb.halfExtents.z < 0.0f)
            return false;
        Point3 axes[13]{};
        BuildObbTriangleAxes(obb.axes, tri, axes);
        float minimumPush = (std::numeric_limits<float>::max)();
        Point3 bestNormal{};
        Point3 normalSum{};
        for (Point3 candidate : axes)
        {
            Point3 axis{};
            if (!Normalize(candidate, axis)) continue;
            const float p0 = Dot(tri.a, axis);
            const float p1 = Dot(tri.b, axis);
            const float p2 = Dot(tri.c, axis);
            const float triMin = (std::min)(p0, (std::min)(p1, p2));
            const float triMax = (std::max)(p0, (std::max)(p1, p2));
            const float centerProjection = Dot(obb.center, axis);
            const float radius = ObbSupportRadius(obb.halfExtents, obb.axes, axis);
            const float boxMin = centerProjection - radius;
            const float boxMax = centerProjection + radius;
            if (boxMax < triMin - 1.0e-4f || triMax < boxMin - 1.0e-4f) return false;
            // Minimum translation along this SAT axis to move the box clear of the triangle.
            const float pushPositive = (std::max)(0.0f, triMax - boxMin);
            const float pushNegative = (std::max)(0.0f, boxMax - triMin);
            const Point3 axisNormal = pushPositive <= pushNegative ? axis : Multiply(axis, -1.0f);
            const float push = (std::min)(pushPositive, pushNegative);
            if (push < minimumPush - 1.0e-3f)
            {
                minimumPush = push;
                bestNormal = axisNormal;
                normalSum = axisNormal;
            }
            else if (std::fabs(push - minimumPush) <= 1.0e-3f)
                normalSum = Add(normalSum, axisNormal);
        }

        if (!std::isfinite(minimumPush)) return false;

        // A rendered triangle is a two-sided surface, not a closed solid. The shortest SAT
        // translation may therefore point through the side the body entered from (especially
        // when the center crosses the triangle plane). Preserve the previous sample's side and
        // resolve along the actual triangle plane. This keeps support normals stable at seams,
        // where render-mesh triangles can have culled neighboring faces and are not a closed box.
        Point3 faceNormal{};
        if (TriangleNormal(tri, faceNormal))
        {
            const Point3 previousCenter = Subtract(obb.center, motion);
            const float previousSignedDistance = Dot(Subtract(previousCenter, tri.a), faceNormal);
            const float currentSignedDistance = Dot(Subtract(obb.center, tri.a), faceNormal);
            float side = 0.0f;
            if (std::fabs(previousSignedDistance) > 1.0e-3f)
                side = previousSignedDistance > 0.0f ? 1.0f : -1.0f;
            else if (std::fabs(currentSignedDistance) > 1.0e-3f)
                side = currentSignedDistance > 0.0f ? 1.0f : -1.0f;
            else
            {
                const float normalMotion = Dot(motion, faceNormal);
                if (normalMotion < -1.0e-4f) side = 1.0f;
                else if (normalMotion > 1.0e-4f) side = -1.0f;
                else side = Dot(bestNormal, faceNormal) >= 0.0f ? 1.0f : -1.0f;
            }
            const Point3 stableNormal = Multiply(faceNormal, side);
            const float supportRadius = ObbSupportRadius(obb.halfExtents, obb.axes, faceNormal);
            const float facePenetration = supportRadius - currentSignedDistance * side;
            if (std::isfinite(facePenetration) && facePenetration >= -1.0e-3f &&
                IsFinite(stableNormal) && LengthSquared(stableNormal) > 0.5f)
            {
                outwardNormal = stableNormal;
                penetration = (std::max)(0.0f, facePenetration);
                return true;
            }
        }

        Point3 resolved{};
        if (!Normalize(normalSum, resolved) && !Normalize(bestNormal, resolved)) return false;
        outwardNormal = resolved;
        penetration = minimumPush;
        return IsFinite(outwardNormal) && std::isfinite(penetration);
    }

    inline bool OverlapObbTriangleMesh(const OrientedBox& obb, Point3 motion,
                                       const Triangle* triangles, std::size_t triangleCount,
                                       const Aabb& broadphaseBounds, Point3& outwardNormal,
                                       float& penetration, bool meshIsClosed = true)
    {
        if (triangles == nullptr || triangleCount == 0 || !IsFinite(obb.center) || !IsFinite(motion) ||
            !IsValidAabb(broadphaseBounds)) return false;
        for (int i = 0; i < 3; ++i)
            if (!IsFinite(obb.axes[i]) || std::fabs(LengthSquared(obb.axes[i]) - 1.0f) > 0.01f)
                return false;
        const Point3 worldMargin{
            ObbSupportRadius(obb.halfExtents, obb.axes, {1.0f, 0.0f, 0.0f}),
            ObbSupportRadius(obb.halfExtents, obb.axes, {0.0f, 1.0f, 0.0f}),
            ObbSupportRadius(obb.halfExtents, obb.axes, {0.0f, 0.0f, 1.0f})};
        if (!SegmentBoundsMayIntersect(obb.center, obb.center, broadphaseBounds, worldMargin)) return false;

        // If the body center is inside the closed solid, resolve to the nearest exterior
        // before per-triangle surface SAT. Otherwise a shallow top-surface overlap could
        // select the shorter downward push and move the whole body deeper into the solid.
        if (meshIsClosed && PointInsideTriangleMesh(obb.center, triangles, triangleCount, true))
        {
            const Point3 previousCenter = Subtract(obb.center, motion);
            const bool previousCenterWasOutside = !PointInsideTriangleMesh(previousCenter, triangles, triangleCount, true);
            float closestDistanceSquared = (std::numeric_limits<float>::max)();
            Point3 closestPoint{};
            Point3 closestFaceNormal{};
            const Triangle* closestTriangle = nullptr;
            bool hasExteriorSurface = false;
            for (std::size_t i = 0; i < triangleCount; ++i)
            {
                if (!triangles[i].contactEnabled) continue;
                hasExteriorSurface = true;
                const Point3 candidate = ClosestPointOnTriangle(obb.center, triangles[i]);
                const float distanceSquared = LengthSquared(Subtract(candidate, obb.center));
                if (distanceSquared < closestDistanceSquared)
                {
                    closestDistanceSquared = distanceSquared;
                    closestPoint = candidate;
                    closestTriangle = &triangles[i];
                    TriangleNormal(triangles[i], closestFaceNormal);
                }
            }
            if (!hasExteriorSurface || closestDistanceSquared == (std::numeric_limits<float>::max)() ||
                closestTriangle == nullptr) return false;
            const float distance = std::sqrt((std::max)(0.0f, closestDistanceSquared));

            // If this sample entered the closed mesh since the previous one, recover toward the
            // entry side rather than whichever surface happens to be geometrically nearest now.
            // This specifically prevents a downward crossing from ejecting through the bottom.
            if (previousCenterWasOutside && IsFinite(closestFaceNormal) && LengthSquared(closestFaceNormal) > 0.5f)
            {
                const Point3 previousClosest = ClosestPointOnTriangle(previousCenter, *closestTriangle);
                const float previousSide = Dot(Subtract(previousCenter, previousClosest), closestFaceNormal);
                float side = 0.0f;
                if (std::fabs(previousSide) > 1.0e-3f) side = previousSide > 0.0f ? 1.0f : -1.0f;
                else
                {
                    const float motionAlongFace = Dot(motion, closestFaceNormal);
                    side = motionAlongFace < 0.0f ? 1.0f : -1.0f;
                }
                const Point3 entryNormal = Multiply(closestFaceNormal, side);
                const float support = ObbSupportRadius(obb.halfExtents, obb.axes, entryNormal);
                const float currentSideDistance = Dot(Subtract(obb.center, previousClosest), entryNormal);
                const float entryPenetration = support - currentSideDistance;
                if (std::isfinite(entryPenetration) && entryPenetration > 0.0f)
                {
                    outwardNormal = entryNormal;
                    penetration = entryPenetration;
                    return IsFinite(outwardNormal) && std::isfinite(penetration);
                }
            }

            // If both samples are already embedded, use the nearest real mesh surface as a
            // bounded recovery path. This remains a triangle query; the AABB is broadphase only.
            Point3 normal{};
            if (!Normalize(Subtract(closestPoint, obb.center), normal)) normal = closestFaceNormal;
            outwardNormal = normal;
            penetration = distance + ObbSupportRadius(obb.halfExtents, obb.axes, normal);
            return IsFinite(normal) && std::isfinite(penetration) && penetration > 0.0f;
        }

        bool found = false;
        float bestPenetration = (std::numeric_limits<float>::max)();
        Point3 bestNormal{};
        Point3 normalSum{};
        for (std::size_t i = 0; i < triangleCount; ++i)
        {
            if (!triangles[i].contactEnabled) continue;
            Point3 candidateNormal{};
            float candidatePenetration = 0.0f;
            if (!OverlapObbTriangle(obb, motion, triangles[i], candidateNormal, candidatePenetration)) continue;

            // When a vehicle has arrived from above and its bottom is contacting the top of a
            // block, keep the top support face as the primary constraint. Without this preference,
            // the minimum-penetration triangle at a block seam can alternate between side faces,
            // allowing gravity to move the car below the visible collider.
            const Point3 previousCenter = Subtract(obb.center, motion);
            const float verticalSupport = ObbSupportRadius(obb.halfExtents, obb.axes, {0.0f, 0.0f, 1.0f});
            const bool bodyVerticallyOverlapsTop =
                obb.center.z + verticalSupport >= broadphaseBounds.maximum.z - 0.5f &&
                obb.center.z - verticalSupport <= broadphaseBounds.maximum.z + 0.5f;
            // Keep the top as a persistent support constraint while the OBB is still straddling
            // the top plane and the previous sample was above/near it. The former check required
            // the previous center to be above (top + full half-height), so after one bad side-normal
            // correction the next tick stopped preferring the top and gravity pulled the car below.
            const bool approachedFromAboveOrNearTop =
                previousCenter.z >= broadphaseBounds.maximum.z - verticalSupport - 4.0f;
            const bool notMovingUpThroughFromBelow = motion.z <= 2.0f;
            const bool preferTopSupport = bodyVerticallyOverlapsTop &&
                notMovingUpThroughFromBelow &&
                (approachedFromAboveOrNearTop || obb.center.z >= broadphaseBounds.maximum.z - verticalSupport - 2.0f);
            const bool candidateIsTopSupport = preferTopSupport && candidateNormal.z > 0.70f;
            const bool bestIsTopSupport = preferTopSupport && bestNormal.z > 0.70f;

            if (candidateIsTopSupport && !bestIsTopSupport)
            {
                found = true;
                bestPenetration = candidatePenetration;
                bestNormal = candidateNormal;
                normalSum = candidateNormal;
            }
            else if (candidateIsTopSupport && bestIsTopSupport)
            {
                if (candidatePenetration > bestPenetration) bestPenetration = candidatePenetration;
                normalSum = Add(normalSum, candidateNormal);
            }
            else if (!bestIsTopSupport && (!found || candidatePenetration < bestPenetration - 1.0e-3f))
            {
                found = true;
                bestPenetration = candidatePenetration;
                bestNormal = candidateNormal;
                normalSum = candidateNormal;
            }
            else if (!bestIsTopSupport && std::fabs(candidatePenetration - bestPenetration) <= 1.0e-3f)
                normalSum = Add(normalSum, candidateNormal);
        }
        if (found)
        {
            Point3 normal{};
            if (!Normalize(normalSum, normal) && !Normalize(bestNormal, normal)) return false;
            outwardNormal = normal;
            penetration = bestPenetration;
            return true;
        }

        return false;
    }

    inline bool SweepObbAgainstTriangle(Point3 from, Point3 to, const Point3 boxAxes[3],
                                        Point3 halfExtents, const Triangle& tri, SweepHit& hit)
    {
        if (!tri.contactEnabled || !IsFinite(from) || !IsFinite(to) || !IsFinite(halfExtents) ||
            halfExtents.x < 0.0f || halfExtents.y < 0.0f || halfExtents.z < 0.0f) return false;
        const Point3 motion = Subtract(to, from);
        if (LengthSquared(motion) <= 1.0e-12f) return false;
        Point3 tests[13]{};
        BuildObbTriangleAxes(boxAxes, tri, tests);
        float enterTime = -(std::numeric_limits<float>::max)();
        float exitTime = (std::numeric_limits<float>::max)();
        Point3 normalSum{};
        Point3 latestNormal{};
        bool haveEntryNormal = false;
        constexpr float timeEpsilon = 1.0e-5f;
        for (Point3 candidate : tests)
        {
            Point3 axis{};
            if (!Normalize(candidate, axis)) continue;
            const float a = Dot(tri.a, axis), b = Dot(tri.b, axis), c = Dot(tri.c, axis);
            const float triMin = (std::min)(a, (std::min)(b, c));
            const float triMax = (std::max)(a, (std::max)(b, c));
            const float startProjection = Dot(from, axis);
            const float radius = ObbSupportRadius(halfExtents, boxAxes, axis);
            const float speed = Dot(motion, axis);
            if (std::fabs(speed) <= 1.0e-7f)
            {
                if (startProjection + radius < triMin - 1.0e-4f ||
                    startProjection - radius > triMax + 1.0e-4f) return false;
                continue;
            }
            const float tA = (triMin - radius - startProjection) / speed;
            const float tB = (triMax + radius - startProjection) / speed;
            const float tNear = (std::min)(tA, tB);
            const float tFar = (std::max)(tA, tB);
            const Point3 enteringNormal = tA <= tB ? Multiply(axis, -1.0f) : axis;
            if (tNear > enterTime + timeEpsilon)
            {
                enterTime = tNear;
                latestNormal = enteringNormal;
                normalSum = enteringNormal;
                haveEntryNormal = true;
            }
            else if (std::fabs(tNear - enterTime) <= timeEpsilon && tNear >= -timeEpsilon)
                normalSum = Add(normalSum, enteringNormal);
            exitTime = (std::min)(exitTime, tFar);
            if (enterTime > exitTime + timeEpsilon) return false;
        }
        if (!haveEntryNormal || !std::isfinite(enterTime) || enterTime < -timeEpsilon ||
            enterTime > 1.0f + timeEpsilon || exitTime < -timeEpsilon || enterTime > exitTime + timeEpsilon)
            return false;
        enterTime = (std::max)(0.0f, (std::min)(1.0f, enterTime));
        Point3 normal{};
        if (!Normalize(normalSum, normal) && !Normalize(latestNormal, normal)) return false;
        if (Dot(motion, normal) >= -1.0e-4f) return false;
        hit.time = enterTime;
        hit.center = Add(from, Multiply(motion, enterTime));
        hit.normal = normal;
        hit.penetration = 0.0f;
        return IsFinite(hit.center) && IsFinite(hit.normal);
    }

    inline bool SweepObbAgainstTriangleMesh(Point3 from, Point3 to, const Point3 boxAxes[3],
                                            Point3 halfExtents, const Triangle* triangles,
                                            std::size_t triangleCount, const Aabb& broadphaseBounds, SweepHit& hit,
                                            bool meshIsClosed = true)
    {
        if (triangles == nullptr || triangleCount == 0 || !IsFinite(from) || !IsFinite(to) ||
            !IsFinite(halfExtents) || !IsValidAabb(broadphaseBounds)) return false;
        const Point3 margin{
            ObbSupportRadius(halfExtents, boxAxes, {1.0f, 0.0f, 0.0f}),
            ObbSupportRadius(halfExtents, boxAxes, {0.0f, 1.0f, 0.0f}),
            ObbSupportRadius(halfExtents, boxAxes, {0.0f, 0.0f, 1.0f})};
        if (!SegmentBoundsMayIntersect(from, to, broadphaseBounds, margin)) return false;
        OrientedBox startBox{};
        startBox.center = from;
        startBox.halfExtents = halfExtents;
        for (int i = 0; i < 3; ++i) startBox.axes[i] = boxAxes[i];
        Point3 overlapNormal{};
        float overlapDepth = 0.0f;
        const Point3 sweepMotion = Subtract(to, from);
        if (OverlapObbTriangleMesh(startBox, sweepMotion, triangles, triangleCount,
                                   broadphaseBounds, overlapNormal, overlapDepth, meshIsClosed) && overlapDepth > 0.05f)
        {
            // Do not drop the entire sweep when a stale/high-speed starting sample already
            // intersects the mesh. Pass the real segment displacement so the overlap solver can
            // infer the entry side from an extrapolated previous sample (from - sweepMotion).
            // Passing zero here made the normal ambiguous at seams and could select a side normal
            // pointing with motion, which pushed the car farther into the block and under its top.
            // Return a t=0 recovery contact; the caller applies the minimum-translation correction.
            hit.time = 0.0f;
            hit.center = from;
            hit.normal = overlapNormal;
            hit.penetration = overlapDepth;
            return IsFinite(hit.center) && IsFinite(hit.normal) && std::isfinite(hit.penetration);
        }

        bool found = false;
        float earliest = (std::numeric_limits<float>::max)();
        Point3 combinedNormal{};
        Point3 fallbackNormal{};
        float strongestApproach = -1.0f;
        for (std::size_t i = 0; i < triangleCount; ++i)
        {
            SweepHit candidate{};
            if (!SweepObbAgainstTriangle(from, to, boxAxes, halfExtents, triangles[i], candidate)) continue;
            const float approach = -Dot(Subtract(to, from), candidate.normal);
            if (candidate.time < earliest - 1.0e-4f)
            {
                found = true;
                earliest = candidate.time;
                combinedNormal = candidate.normal;
                fallbackNormal = candidate.normal;
                strongestApproach = approach;
            }
            else if (std::fabs(candidate.time - earliest) <= 1.0e-4f)
            {
                combinedNormal = Add(combinedNormal, candidate.normal);
                if (approach > strongestApproach)
                {
                    strongestApproach = approach;
                    fallbackNormal = candidate.normal;
                }
            }
        }
        if (!found) return false;
        Point3 normal{};
        // Keep a deterministic incoming-face fallback when seam/corner triangle normals cancel.
        if (!Normalize(combinedNormal, normal)) normal = fallbackNormal;
        if (!IsFinite(normal) || LengthSquared(normal) < 0.5f) return false;
        if (Dot(Subtract(to, from), normal) >= -1.0e-4f)
        {
            normal = fallbackNormal;
            if (Dot(Subtract(to, from), normal) >= -1.0e-4f) return false;
        }
        hit.time = earliest;
        hit.center = Add(from, Multiply(Subtract(to, from), earliest));
        hit.normal = normal;
        hit.penetration = 0.0f;
        return true;
    }

}
