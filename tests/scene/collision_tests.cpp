// Collisions through the C API, where they're subtle: corners, edges a mover rides over, moves too
// fast for their frame, movers touching each other, and a long walk over bumpy ground that must
// never sink through it.

#include "fbengine.h"
#include "scene/math.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <random>
#include <utility>
#include <vector>

namespace {

constexpr std::int32_t mover_group = 1;
constexpr std::int32_t level_group = 2;

/// A world of the test's own, freed at its end, where movers slide on the level.
struct test_world_t {
    std::uint64_t handle = fbe_world_create();

    test_world_t() {
        fbe_world_set_collision(handle, mover_group, level_group, FBE_RESPONSE_SLIDE);
    }
    test_world_t(const test_world_t&) = delete;
    test_world_t& operator=(const test_world_t&) = delete;
    test_world_t(test_world_t&&) = delete;
    test_world_t& operator=(test_world_t&&) = delete;

    ~test_world_t() {
        fbe_world_free(handle);
        std::array<std::uint64_t, 16> some{};
        while (fbe_entity_freed(some.data(), some.size()) != 0) {}
    }
};

fbe_vec3_t position(std::uint64_t entity) {
    fbe_vec3_t found{};
    fbe_entity_position(entity, FBE_SPACE_WORLD, &found);
    return found;
}

std::uint64_t mover(std::uint64_t world, float x, float y, float z, float radius) {
    const std::uint64_t made = fbe_entity_create(world, 0, FBE_ENTITY_PIVOT);
    fbe_entity_set_collision_group(made, mover_group);
    fbe_entity_set_collision_radius(made, radius, radius);
    fbe_entity_set_position(made, x, y, z, FBE_SPACE_WORLD);
    fbe_world_collide(world);
    return made;
}

void move(std::uint64_t world, std::uint64_t entity, float x, float y, float z) {
    fbe_entity_translate(entity, x, y, z, FBE_SPACE_WORLD);
    fbe_world_collide(world);
}

/// A level mesh of a geometry, which it lets go of.
std::uint64_t level(std::uint64_t world, std::uint64_t geometry) {
    const std::uint64_t mesh = fbe_entity_create(world, 0, FBE_ENTITY_MESH);
    fbe_mesh_set_geometry(mesh, geometry);
    fbe_geometry_release(geometry);
    fbe_entity_set_collision_group(mesh, level_group);
    return mesh;
}

/// A wall facing +X at x = `x`, or facing -Z at z = `z`, 20 across and high.
std::uint64_t wall_x(std::uint64_t world, float x) {
    const std::uint64_t wall = level(world, fbe_geometry_plane(1));
    const float half = 0.70710678F;
    // The plane faces up; a quarter turn about -Z faces it +X.
    fbe_entity_set_rotation(wall, 0.0F, 0.0F, -half, half, FBE_SPACE_WORLD);
    fbe_entity_set_scale(wall, 10.0F, 1.0F, 10.0F, FBE_SPACE_LOCAL);
    fbe_entity_set_position(wall, x, 0.0F, 0.0F, FBE_SPACE_WORLD);
    return wall;
}

std::uint64_t wall_z(std::uint64_t world, float z) {
    const std::uint64_t wall = level(world, fbe_geometry_plane(1));
    const float half = 0.70710678F;
    // A quarter turn about -X faces it -Z.
    fbe_entity_set_rotation(wall, -half, 0.0F, 0.0F, half, FBE_SPACE_WORLD);
    fbe_entity_set_scale(wall, 10.0F, 1.0F, 10.0F, FBE_SPACE_LOCAL);
    fbe_entity_set_position(wall, 0.0F, 0.0F, z, FBE_SPACE_WORLD);
    return wall;
}

} // namespace

TEST_CASE("a mover pushed into a corner stays in it", "[scene]") {
    const test_world_t world;
    wall_x(world.handle, -2.0F);
    wall_z(world.handle, 2.0F);
    const std::uint64_t made = mover(world.handle, 0.0F, 0.0F, 0.0F, 0.5F);
    for (int frame = 0; frame < 20; ++frame) {
        move(world.handle, made, -0.7F, 0.0F, 0.6F);
    }
    const fbe_vec3_t at = position(made);
    CHECK(std::fabs(at.x - -1.499F) < 0.002F);
    CHECK(std::fabs(at.z - 1.499F) < 0.002F);
    std::array<fbe_collision_t, 8> touched{};
    CHECK(fbe_entity_collisions(made, touched.data(), 8) >= 1);
}

TEST_CASE("a move too fast for its frame still stops at a thin wall", "[scene]") {
    const test_world_t world;
    wall_x(world.handle, -2.0F);
    const std::uint64_t made = mover(world.handle, 5.0F, 0.0F, 0.0F, 0.1F);
    move(world.handle, made, -1000.0F, 0.0F, 0.0F);
    CHECK(std::fabs(position(made).x - -1.899F) < 0.002F);
}

TEST_CASE("a mover rides over an edge lower than its radius", "[scene]") {
    const test_world_t world;
    level(world.handle, fbe_geometry_plane(1));
    fbe_entity_set_scale(fbe_world_find(world.handle, ""), 20.0F, 1.0F, 20.0F, FBE_SPACE_LOCAL);
    // A ledge 0.1 high from x = 1 on.
    const std::uint64_t ledge = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
    fbe_entity_set_collision_group(ledge, level_group);
    fbe_entity_set_collision_shape(ledge, FBE_COLLISION_BOX);
    const fbe_aabb_t box{
        .min = { .x = 1.0F, .y = 0.0F, .z = -5.0F },
        .max = { .x = 9.0F, .y = 0.1F, .z = 5.0F },
    };
    fbe_entity_set_collision_box(ledge, &box);
    const std::uint64_t made = mover(world.handle, 0.0F, 0.301F, 0.0F, 0.3F);
    // Riding up the edge is a rise, which a step height allows.
    fbe_entity_set_step_height(made, 0.15F);
    for (int frame = 0; frame < 40; ++frame) {
        move(world.handle, made, 0.1F, -0.05F, 0.0F);
    }
    const fbe_vec3_t at = position(made);
    CHECK(at.x > 3.0F);
    CHECK(std::fabs(at.y - 0.401F) < 0.003F);
}

TEST_CASE("movers touch each other where their last moves ended", "[scene]") {
    const test_world_t world;
    fbe_world_set_collision(world.handle, mover_group, mover_group, FBE_RESPONSE_STOP);
    const std::uint64_t first = mover(world.handle, 0.0F, 0.0F, 0.0F, 0.5F);
    const std::uint64_t second = mover(world.handle, 3.0F, 0.0F, 0.0F, 0.5F);
    // Both move toward each other at once: each meets the other where it was, so neither
    // passes through, whatever their order.
    fbe_entity_translate(first, 2.5F, 0.0F, 0.0F, FBE_SPACE_WORLD);
    fbe_entity_translate(second, -2.5F, 0.0F, 0.0F, FBE_SPACE_WORLD);
    fbe_world_collide(world.handle);
    CHECK(std::fabs(position(first).x - 1.999F) < 0.002F);
    CHECK(std::fabs(position(second).x - 1.001F) < 0.002F);
    std::array<fbe_collision_t, 4> touched{};
    // Each touched the other as a mover, and was touched by it.
    CHECK(fbe_entity_collisions(first, touched.data(), 4) == 2);
}

TEST_CASE("a long walk over bumpy ground never sinks through it", "[scene]") {
    const test_world_t world;
    // Ground of 3,200 triangles, its heights rough.
    const std::uint64_t geometry = fbe_geometry_create();
    fbe_geometry_add_surface(geometry);
    std::mt19937 random(3); // NOLINT(bugprone-random-generator-seed)
    std::uniform_real_distribution<float> bump(0.0F, 0.3F);
    std::vector<fbe_vertex_t> vertices;
    for (int z = 0; z <= 40; ++z) {
        for (int x = 0; x <= 40; ++x) {
            fbe_vertex_t vertex{};
            const float height = bump(random);
            const float across = static_cast<float>(x) - 20.0F;
            const float along = static_cast<float>(z) - 20.0F;
            vertex.position = { .x = across, .y = height, .z = along };
            vertices.push_back(vertex);
        }
    }
    std::vector<std::uint32_t> indices;
    for (std::uint32_t z = 0; z < 40; ++z) {
        for (std::uint32_t x = 0; x < 40; ++x) {
            const std::uint32_t at = (z * 41) + x;
            indices.insert(indices.end(), { at, at + 41, at + 42, at, at + 42, at + 1 });
        }
    }
    fbe_surface_add_vertices(geometry, 0, vertices.data(),
                             static_cast<std::int32_t>(vertices.size()));
    fbe_surface_add_triangles(geometry, 0, indices.data(),
                              static_cast<std::int32_t>(indices.size()));
    level(world.handle, geometry);
    const std::uint64_t made = mover(world.handle, 0.0F, 1.0F, 0.0F, 0.2F);
    std::uniform_real_distribution<float> step(-0.15F, 0.15F);
    float lowest = 1.0F;
    for (int frame = 0; frame < 3000; ++frame) {
        move(world.handle, made, step(random), -0.1F, step(random));
        const fbe_vec3_t at = position(made);
        if (std::fabs(at.x) < 19.0F && std::fabs(at.z) < 19.0F) {
            lowest = std::fmin(lowest, at.y);
        }
    }
    // The ground is nowhere below 0, so a mover of radius 0.2 never gets below 0.2.
    CHECK(lowest > 0.199F);
}

namespace {

/// A box from `min` to `max` of the level, in its own space.
std::uint64_t box(std::uint64_t world, fbe_aabb_t extent) {
    const std::uint64_t made = fbe_entity_create(world, 0, FBE_ENTITY_PIVOT);
    fbe_entity_set_collision_group(made, level_group);
    fbe_entity_set_collision_shape(made, FBE_COLLISION_BOX);
    fbe_entity_set_collision_box(made, &extent);
    return made;
}

fbe_aabb_t extent(float x0, float y0, float z0, float x1, float y1, float z1) {
    return { .min = { .x = x0, .y = y0, .z = z0 }, .max = { .x = x1, .y = y1, .z = z1 } };
}

/// How many of eight ways across a mover goes from where it is, a step of 0.3 falling 0.02, put
/// back after each.
int ways_out(std::uint64_t world, std::uint64_t mover) {
    const fbe_vec3_t here = position(mover);
    int ways = 0;
    for (int k = 0; k < 8; ++k) {
        const float angle = static_cast<float>(k) * 0.78539816F;
        fbe_entity_set_position(mover, here.x, here.y, here.z, FBE_SPACE_WORLD);
        fbe_entity_reset_collisions(mover);
        fbe_world_collide(world);
        move(world, mover, std::cos(angle) * 0.3F, -0.02F, std::sin(angle) * 0.3F);
        const fbe_vec3_t now = position(mover);
        ways += std::hypot(now.x - here.x, now.z - here.z) > 0.01F ? 1 : 0;
    }
    fbe_entity_set_position(mover, here.x, here.y, here.z, FBE_SPACE_WORLD);
    fbe_entity_reset_collisions(mover);
    fbe_world_collide(world);
    return ways;
}

fbe::scene::vec3_t vec(fbe_vec3_t v) {
    return { v.x, v.y, v.z };
}

/// The point of a triangle nearest `p`, Ericson's way.
fbe::scene::vec3_t nearest_on(fbe::scene::vec3_t p, fbe::scene::vec3_t a, fbe::scene::vec3_t b,
                              fbe::scene::vec3_t c) {
    using fbe::scene::dot;
    const fbe::scene::vec3_t ab = b - a;
    const fbe::scene::vec3_t ac = c - a;
    const fbe::scene::vec3_t ap = p - a;
    const float d1 = dot(ab, ap);
    const float d2 = dot(ac, ap);
    if (d1 <= 0.0F && d2 <= 0.0F) {
        return a;
    }
    const fbe::scene::vec3_t bp = p - b;
    const float d3 = dot(ab, bp);
    const float d4 = dot(ac, bp);
    if (d3 >= 0.0F && d4 <= d3) {
        return b;
    }
    const float vc = (d1 * d4) - (d3 * d2);
    if (vc <= 0.0F && d1 >= 0.0F && d3 <= 0.0F) {
        return a + ab * (d1 / (d1 - d3));
    }
    const fbe::scene::vec3_t cp = p - c;
    const float d5 = dot(ab, cp);
    const float d6 = dot(ac, cp);
    if (d6 >= 0.0F && d5 <= d6) {
        return c;
    }
    const float vb = (d5 * d2) - (d1 * d6);
    if (vb <= 0.0F && d2 >= 0.0F && d6 <= 0.0F) {
        return a + ac * (d2 / (d2 - d6));
    }
    const float va = (d3 * d6) - (d5 * d4);
    if (va <= 0.0F && (d4 - d3) >= 0.0F && (d5 - d6) >= 0.0F) {
        const fbe::scene::vec3_t bc = c - b;
        const float along = (d4 - d3) / ((d4 - d3) + (d5 - d6));
        return b + bc * along;
    }
    const float denominator = 1.0F / (va + vb + vc);
    return a + ab * (vb * denominator) + ac * (vc * denominator);
}

/// How far an ellipsoid's middle is from a box turned, scaled, and moved by `matrix`, in the
/// ellipsoid's own space, where it's a sphere of its horizontal radius: 0 when it's inside.
float apart(const fbe_mat4_t& matrix, fbe_aabb_t extent, fbe::scene::vec3_t middle, float squash) {
    fbe::scene::mat4_t m;
    std::ranges::copy(matrix.m, m.m.begin());
    std::array<fbe::scene::vec3_t, 8> corners;
    for (unsigned corner = 0; corner < 8; ++corner) {
        const fbe::scene::vec3_t local((corner & 1U) != 0 ? extent.max.x : extent.min.x,
                                       (corner & 2U) != 0 ? extent.max.y : extent.min.y,
                                       (corner & 4U) != 0 ? extent.max.z : extent.min.z);
        fbe::scene::vec3_t at = fbe::scene::transform_point(m, local);
        at.y *= squash;
        corners[corner] = at;
    }
    const fbe::scene::vec3_t p(middle.x, middle.y * squash, middle.z);
    // Inside a parallelepiped is inside all its faces' slabs.
    const fbe::scene::vec3_t origin = corners[0];
    const std::array<fbe::scene::vec3_t, 3> axes{
        corners[1] - origin,
        corners[2] - origin,
        corners[4] - origin,
    };
    bool inside = true;
    for (std::size_t k = 0; k < 3; ++k) {
        const fbe::scene::vec3_t across = fbe::scene::cross(axes[(k + 1) % 3], axes[(k + 2) % 3]);
        const float where = fbe::scene::dot(p - origin, across);
        const float far = fbe::scene::dot(axes[k], across);
        inside = inside && (far > 0.0F ? where > 0.0F && where < far : where < 0.0F && where > far);
    }
    if (inside) {
        return 0.0F;
    }
    constexpr std::array<std::array<unsigned, 3>, 12> faces{
        {
            { 0, 4, 6 },
            { 0, 6, 2 },
            { 1, 3, 7 },
            { 1, 7, 5 },
            { 0, 1, 5 },
            { 0, 5, 4 },
            { 2, 6, 7 },
            { 2, 7, 3 },
            { 0, 2, 3 },
            { 0, 3, 1 },
            { 4, 5, 7 },
            { 4, 7, 6 },
        },
    };
    float least = INFINITY;
    for (const auto& face : faces) {
        const fbe::scene::vec3_t q =
            nearest_on(p, corners[face[0]], corners[face[1]], corners[face[2]]);
        least = std::fmin(least, fbe::scene::length(p - q));
    }
    return least;
}

} // namespace

TEST_CASE("a mover walking among turned boxes and cubes never gets into them", "[scene]") {
    for (const unsigned seed : { 1U, 2U, 3U }) {
        const test_world_t world;
        std::mt19937 random(seed); // NOLINT(bugprone-random-generator-seed)
        std::uniform_real_distribution<float> place(-6.0F, 6.0F);
        std::uniform_real_distribution<float> size(0.3F, 1.5F);
        std::uniform_real_distribution<float> angle(-std::numbers::pi_v<float>,
                                                    std::numbers::pi_v<float>);
        // A floor, then solids, half boxes and half cube meshes, each turned and scaled.
        box(world.handle, extent(-10.0F, -1.0F, -10.0F, 10.0F, 0.0F, 10.0F));
        std::vector<std::pair<std::uint64_t, fbe_aabb_t>> solids;
        for (int i = 0; i < 40; ++i) {
            const bool mesh = i % 2 == 1;
            const std::uint64_t solid =
                mesh ? level(world.handle, fbe_geometry_cube())
                     : box(world.handle, extent(-1.0F, -1.0F, -1.0F, 1.0F, 1.0F, 1.0F));
            const float half = angle(random) / 2.0F;
            fbe_entity_set_rotation(solid, 0.0F, std::sin(half), 0.0F, std::cos(half),
                                    FBE_SPACE_LOCAL);
            const float sx = size(random);
            const float sy = size(random);
            const float sz = size(random);
            fbe_entity_set_scale(solid, sx, sy, sz, FBE_SPACE_LOCAL);
            fbe_entity_set_position(solid, place(random), sy, place(random), FBE_SPACE_LOCAL);
            solids.emplace_back(solid, extent(-1.0F, -1.0F, -1.0F, 1.0F, 1.0F, 1.0F));
        }
        const float horizontal = 0.15F;
        const float vertical = 0.3F;
        const std::uint64_t made = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
        fbe_entity_set_collision_group(made, mover_group);
        fbe_entity_set_collision_radius(made, horizontal, vertical);
        fbe_entity_set_step_height(made, 0.1F);
        fbe_entity_set_position(made, 0.0F, 5.0F, 0.0F, FBE_SPACE_WORLD);
        fbe_world_collide(world.handle);
        std::uniform_real_distribution<float> step(-0.12F, 0.12F);
        float closest = INFINITY;
        for (int frame = 0; frame < 1500; ++frame) {
            move(world.handle, made, step(random), -0.08F, step(random));
            const fbe::scene::vec3_t at = vec(position(made));
            if (std::fabs(at.x) > 9.0F || std::fabs(at.z) > 9.0F) {
                fbe_entity_set_position(made, 0.0F, 5.0F, 0.0F, FBE_SPACE_WORLD);
                fbe_entity_reset_collisions(made);
                fbe_world_collide(world.handle);
                continue;
            }
            for (const auto& [solid, solid_extent] : solids) {
                fbe_mat4_t matrix{};
                fbe_entity_matrix(solid, FBE_SPACE_WORLD, &matrix);
                closest =
                    std::fmin(closest, apart(matrix, solid_extent, at, horizontal / vertical));
            }
        }
        // Never nearer than its radius less the skin, and some rounding.
        CHECK(closest > horizontal - 0.001F - 0.0005F);
    }
}

TEST_CASE("a mover starting over an edge or a corner doesn't go into it", "[scene]") {
    // A box filling x < 0 and z < 0, and a mover of radius 1 over its upright edge, moving in.
    const test_world_t edged;
    box(edged.handle, extent(-5.0F, -50.0F, -5.0F, 0.0F, 50.0F, 0.0F));
    const std::uint64_t first = mover(edged.handle, 0.5F, 0.0F, 0.5F, 1.0F);
    // How far its middle is from the box, across.
    const auto from_box = [first] {
        const fbe_vec3_t at = position(first);
        const float x = std::fmax(std::fmax(-5.0F - at.x, at.x), 0.0F);
        const float z = std::fmax(std::fmax(-5.0F - at.z, at.z), 0.0F);
        return std::sqrt((x * x) + (z * z));
    };
    // Pushed out of the edge, then never nearer it than its radius less the skin, going on round.
    move(edged.handle, first, -3.0F, 0.0F, -2.0F);
    CHECK(from_box() > 1.0F - 0.0011F);
    for (int i = 0; i < 10; ++i) {
        move(edged.handle, first, -1.0F, 0.0F, 0.0F);
        CHECK(from_box() > 1.0F - 0.0011F);
    }

    // A cube from -2 to 2, and a mover of radius 1 a little off its corner, moving in.
    const test_world_t cornered;
    const std::uint64_t cube = level(cornered.handle, fbe_geometry_cube());
    fbe_entity_set_scale(cube, 2.0F, 2.0F, 2.0F, FBE_SPACE_LOCAL);
    const std::uint64_t second = mover(cornered.handle, 2.4F, 2.4F, 2.4F, 1.0F);
    move(cornered.handle, second, -2.0F, -2.5F, -1.5F);
    const fbe_vec3_t then = position(second);
    CHECK_FALSE((std::fabs(then.x) < 2.0F && std::fabs(then.y) < 2.0F && std::fabs(then.z) < 2.0F));
}

TEST_CASE("a step up is no higher than the step height", "[scene]") {
    for (const float high : { 0.2F, 0.4F }) {
        const test_world_t world;
        box(world.handle, extent(-10.0F, -1.0F, -10.0F, 10.0F, 0.0F, 10.0F));
        box(world.handle, extent(1.0F, 0.0F, -5.0F, 5.0F, high, 5.0F));
        const std::uint64_t made = mover(world.handle, 0.74F, 0.251F, 0.0F, 0.25F);
        fbe_entity_set_step_height(made, 0.3F);
        move(world.handle, made, 1.0F, -0.01F, 0.0F);
        const fbe_vec3_t at = position(made);
        if (high < 0.3F) {
            CHECK(std::fabs(at.y - (high + 0.251F)) < 0.003F);
            CHECK(at.x > 1.5F);
        } else {
            // Too high: it stays on the floor at the ledge.
            CHECK(std::fabs(at.y - 0.251F) < 0.003F);
            CHECK(at.x < 0.751F);
        }
    }
}

TEST_CASE("a slide never throws a tall mover up over a low edge", "[scene]") {
    for (const std::int32_t response : { FBE_RESPONSE_SLIDE, FBE_RESPONSE_SLIDE_HORIZONTAL }) {
        for (const float step : { 0.0F, 0.25F }) {
            const test_world_t world;
            fbe_world_set_collision(world.handle, mover_group, level_group, response);
            box(world.handle, extent(-10.0F, -1.0F, -10.0F, 10.0F, 0.0F, 10.0F));
            box(world.handle, extent(1.0F, 0.0F, -5.0F, 5.0F, 0.2F, 5.0F));
            const std::uint64_t made = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
            fbe_entity_set_collision_group(made, mover_group);
            fbe_entity_set_collision_radius(made, 0.3F, 0.9F);
            fbe_entity_set_step_height(made, step);
            fbe_entity_set_position(made, 0.69F, 0.901F, 0.0F, FBE_SPACE_WORLD);
            fbe_world_collide(world.handle);
            // One move into the edge rises no more than the step height.
            move(world.handle, made, 1.0F, -0.01F, 0.0F);
            CHECK(position(made).y <= 0.901F + step + 0.002F);
            // Walking on, falling where it isn't held up, it never rises above resting on top.
            float fall = 0.0F;
            float highest = 0.0F;
            for (int frame = 0; frame < 60; ++frame) {
                fall = std::min(fall + 0.01F, 0.5F);
                move(world.handle, made, 0.1F, -fall, 0.0F);
                std::array<fbe_collision_t, 16> touched{};
                const std::int32_t count = fbe_entity_collisions(made, touched.data(), 16);
                for (std::int32_t i = 0; i < std::min(count, 16); ++i) {
                    if (touched[static_cast<std::size_t>(i)].normal.y > 0.7F) {
                        fall = 0.0F;
                    }
                }
                highest = std::max(highest, position(made).y);
            }
            CHECK(highest <= (step > 0.0F ? 1.101F : 0.901F) + 0.003F);
        }
    }
}

TEST_CASE("a mover squeezed between closing walls stays between them", "[scene]") {
    const test_world_t world;
    // Walls facing each other across x, closing a little each frame.
    const std::uint64_t left = box(world.handle, extent(-5.0F, -5.0F, -5.0F, 0.0F, 5.0F, 5.0F));
    const std::uint64_t right = box(world.handle, extent(0.0F, -5.0F, -5.0F, 5.0F, 5.0F, 5.0F));
    const std::uint64_t made = mover(world.handle, 0.0F, 0.0F, 0.0F, 0.5F);
    for (int frame = 0; frame <= 40; ++frame) {
        const float gap = 1.2F - (static_cast<float>(frame) * 0.025F);
        fbe_entity_set_position(left, -gap / 2.0F, 0.0F, 0.0F, FBE_SPACE_WORLD);
        fbe_entity_set_position(right, gap / 2.0F, 0.0F, 0.0F, FBE_SPACE_WORLD);
        move(world.handle, made, 0.02F, 0.0F, 0.05F);
        const fbe_vec3_t at = position(made);
        CHECK(at.x > -gap / 2.0F);
        CHECK(at.x < gap / 2.0F);
    }
}

TEST_CASE("a mover squeezed by one closing wall against a still one stays between them",
          "[scene]") {
    // Walls 1 thick in x as boxes or cube meshes, the still one's inner face at -1, the other's
    // closing from 1 to -0.7, a gap of 0.3, below the mover's radius of 0.4.
    struct case_t {
        bool meshes;
        float walk;
        float vertical;
    };
    for (const case_t& c : {
             case_t{ .meshes = false, .walk = 0.02F, .vertical = 0.0F },
             case_t{ .meshes = false, .walk = -0.02F, .vertical = 0.0F },
             case_t{ .meshes = true, .walk = 0.02F, .vertical = 0.0F },
             case_t{ .meshes = true, .walk = 0.02F, .vertical = 0.8F },
         }) {
        const test_world_t world;
        const auto wall = [&] {
            if (!c.meshes) {
                return box(world.handle, extent(-0.5F, -5.0F, -5.0F, 0.5F, 5.0F, 5.0F));
            }
            const std::uint64_t made = level(world.handle, fbe_geometry_cube());
            fbe_entity_set_scale(made, 0.5F, 5.0F, 5.0F, FBE_SPACE_LOCAL);
            return made;
        };
        const bool falls = c.vertical > 0.0F;
        if (falls) {
            const std::uint64_t floor = level(world.handle, fbe_geometry_plane(4));
            fbe_entity_set_scale(floor, 20.0F, 1.0F, 20.0F, FBE_SPACE_LOCAL);
        }
        const std::uint64_t still = wall();
        const std::uint64_t door = wall();
        fbe_entity_set_position(still, -1.5F, 0.0F, 0.0F, FBE_SPACE_WORLD);
        const std::uint64_t made = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
        fbe_entity_set_collision_group(made, mover_group);
        fbe_entity_set_collision_radius(made, 0.4F, falls ? c.vertical : 0.4F);
        fbe_entity_set_step_height(made, falls ? 0.1F : 0.0F);
        fbe_entity_set_position(made, 0.0F, falls ? c.vertical + 0.01F : 0.0F, 0.0F,
                                FBE_SPACE_WORLD);
        float face = 1.0F;
        fbe_entity_set_position(door, face + 0.5F, 0.0F, 0.0F, FBE_SPACE_WORLD);
        fbe_world_collide(world.handle);
        for (int frame = 0; frame < 80; ++frame) {
            face = std::fmax(face - 0.05F, -0.7F);
            fbe_entity_set_position(door, face + 0.5F, 0.0F, 0.0F, FBE_SPACE_WORLD);
            move(world.handle, made, c.walk, falls ? -0.05F : 0.0F, 0.0F);
            const fbe_vec3_t at = position(made);
            CHECK(at.x > -1.0F);
            CHECK(at.x < face);
            CHECK(at.y >= (falls ? 0.0F : -0.001F));
        }
        // Squeezed below its diameter, it's in the middle of the gap.
        CHECK(std::fabs(position(made).x - -0.85F) < 0.002F);
    }
}

TEST_CASE("a mover a little into a floor and a wall at once walks out of both", "[scene]") {
    // Where one in either alone goes, in 60 moves of 0.03 along x, away from the wall, falling
    // 0.01.
    const auto walked = [](float x, float y) {
        const test_world_t world;
        const std::uint64_t floor = level(world.handle, fbe_geometry_plane(1));
        fbe_entity_set_scale(floor, 10.0F, 1.0F, 10.0F, FBE_SPACE_LOCAL);
        const std::uint64_t wall = level(world.handle, fbe_geometry_cube());
        fbe_entity_set_scale(wall, 1.0F, 5.0F, 10.0F, FBE_SPACE_LOCAL);
        fbe_entity_set_position(wall, -1.0F, 0.0F, 0.0F, FBE_SPACE_WORLD);
        const std::uint64_t made = mover(world.handle, x, y, 0.0F, 0.3F);
        for (int tick = 0; tick < 60; ++tick) {
            move(world.handle, made, 0.03F, -0.01F, 0.0F);
        }
        return position(made);
    };
    const fbe_vec3_t in_wall = walked(0.295F, 0.305F);
    const fbe_vec3_t in_floor = walked(0.305F, 0.295F);
    const fbe_vec3_t in_both = walked(0.295F, 0.295F);
    CHECK(in_wall.x > 2.0F);
    CHECK(in_floor.x > 2.0F);
    CHECK(std::fabs(in_both.x - in_wall.x) < 0.02F);
    CHECK(std::fabs(in_both.y - in_wall.y) < 0.001F);
}

namespace {

/// A wall whose face passes through the origin, facing `angle` about y from +X, 12 long, 10 high,
/// and `thick` thick: a box, or a cube mesh.
std::uint64_t wall_facing(std::uint64_t world, float angle, float thick, bool mesh) {
    std::uint64_t made = 0;
    const fbe::scene::vec3_t normal(std::cos(angle), 0.0F, std::sin(angle));
    if (mesh) {
        made = level(world, fbe_geometry_cube());
        fbe_entity_set_scale(made, thick * 0.5F, 5.0F, 6.0F, FBE_SPACE_LOCAL);
        fbe_entity_set_position(made, -normal.x * thick * 0.5F, 0.0F, -normal.z * thick * 0.5F,
                                FBE_SPACE_WORLD);
    } else {
        made = box(world, extent(-thick, -5.0F, -6.0F, 0.0F, 5.0F, 6.0F));
    }
    // About y, a turn takes +X toward -Z.
    fbe_entity_set_rotation(made, 0.0F, std::sin(-angle * 0.5F), 0.0F, std::cos(-angle * 0.5F),
                            FBE_SPACE_WORLD);
    return made;
}

/// Where a middle is `first` from a wall facing `one` and `second` from one facing `other`.
fbe::scene::vec3_t in_corner(float one, float other, float first, float second) {
    const float across = std::sin(other - one);
    return { ((first * std::sin(other)) - (second * std::sin(one))) / across, 0.0F,
             ((second * std::cos(one)) - (first * std::cos(other))) / across };
}

} // namespace

TEST_CASE("a mover a little into two walls of a corner and its floor walks out of them",
          "[scene]") {
    std::mt19937 random(11); // NOLINT(bugprone-random-generator-seed)
    std::uniform_real_distribution<float> any(0.0F, 1.0F);
    const float pi = std::numbers::pi_v<float>;
    int stuck = 0;
    int through = 0;
    int still_in = 0;
    for (int round = 0; round < 300; ++round) {
        const test_world_t world;
        const bool mesh = round % 2 == 0;
        // A corner from 65 degrees to 170 across, turned any way; a square one, not turned, first.
        const float corner = round < 2 ? pi * 0.5F : pi * (0.36F + (0.58F * any(random)));
        const float one = round < 2 ? 0.0F : 2.0F * pi * any(random);
        const float other = one + pi - corner;
        wall_facing(world.handle, one, 0.05F, mesh);
        wall_facing(world.handle, other, 0.05F, mesh);
        const std::uint64_t floor = level(world.handle, fbe_geometry_plane(4));
        fbe_entity_set_scale(floor, 20.0F, 1.0F, 20.0F, FBE_SPACE_LOCAL);
        // Up to 0.01 into each, as tall as a person every third.
        const float tall = round % 3 == 0 ? 0.9F : 0.3F;
        const auto depth = [&] { return 0.0005F + (0.0095F * any(random)); };
        const fbe::scene::vec3_t start = in_corner(one, other, 0.3F - depth(), 0.3F - depth());
        const std::uint64_t made = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
        fbe_entity_set_collision_group(made, mover_group);
        fbe_entity_set_collision_radius(made, 0.3F, tall);
        fbe_entity_set_position(made, start.x, tall - depth(), start.z, FBE_SPACE_WORLD);
        fbe_entity_reset_collisions(made);
        fbe_world_collide(world.handle);
        // Out along the corner's middle, or along one wall, out of the corner.
        const float middle = (one + other) * 0.5F;
        const float way = round % 5 < 3 ? middle : one + (0.5F * pi);
        const auto from = [&](float facing) {
            const fbe_vec3_t at = position(made);
            return (at.x * std::cos(facing)) + (at.z * std::sin(facing));
        };
        for (int tick = 0; tick < 60; ++tick) {
            move(world.handle, made, std::cos(way) * 0.03F, -0.01F, std::sin(way) * 0.03F);
            through += from(one) <= 0.0F || from(other) <= 0.0F || position(made).y <= 0.0F ? 1 : 0;
        }
        const fbe_vec3_t at = position(made);
        stuck += std::hypot(at.x - start.x, at.z - start.z) < 1.5F ? 1 : 0;
        still_in += from(one) < 0.2999F || from(other) < 0.2999F || at.y < tall - 0.0001F ? 1 : 0;
    }
    CHECK(stuck == 0);
    CHECK(through == 0);
    CHECK(still_in == 0);
}

TEST_CASE("a mover a little into a floor and a post's edge, or a ball, walks out of both",
          "[scene]") {
    for (const bool ball : { false, true }) {
        const test_world_t world;
        const std::uint64_t floor = level(world.handle, fbe_geometry_plane(1));
        fbe_entity_set_scale(floor, 10.0F, 1.0F, 10.0F, FBE_SPACE_LOCAL);
        if (ball) {
            // As high as the mover's middle, so its side is upright there.
            const std::uint64_t made = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
            fbe_entity_set_collision_group(made, level_group);
            fbe_entity_set_collision_radius(made, 0.5F, 0.5F);
            fbe_entity_set_position(made, -0.5F, 0.295F, 0.0F, FBE_SPACE_WORLD);
        } else {
            const std::uint64_t post =
                box(world.handle, extent(-0.5F, -5.0F, -0.5F, 0.5F, 5.0F, 0.5F));
            // An eighth turn, its edge at the origin.
            fbe_entity_set_rotation(post, 0.0F, 0.38268343F, 0.0F, 0.92387953F, FBE_SPACE_WORLD);
            fbe_entity_set_position(post, -0.70710678F, 0.0F, 0.0F, FBE_SPACE_WORLD);
        }
        const std::uint64_t made = mover(world.handle, 0.295F, 0.295F, 0.0F, 0.3F);
        for (int tick = 0; tick < 60; ++tick) {
            move(world.handle, made, 0.03F, -0.01F, 0.0F);
        }
        CAPTURE(ball);
        CHECK(position(made).x > 2.0F);
        CHECK(position(made).y > 0.2999F);
    }
}

TEST_CASE("a mover left standing in two walls and a floor comes out of them all", "[scene]") {
    for (const float corner : { 0.36F, 0.5F, 0.8F }) {
        const test_world_t world;
        const float pi = std::numbers::pi_v<float>;
        const float other = pi - (pi * corner);
        wall_facing(world.handle, 0.0F, 1.0F, false);
        wall_facing(world.handle, other, 1.0F, false);
        const std::uint64_t floor = level(world.handle, fbe_geometry_plane(1));
        fbe_entity_set_scale(floor, 20.0F, 1.0F, 20.0F, FBE_SPACE_LOCAL);
        const fbe::scene::vec3_t start = in_corner(0.0F, other, 0.296F, 0.293F);
        const std::uint64_t made = mover(world.handle, start.x, 0.295F, start.z, 0.3F);
        for (int tick = 0; tick < 8; ++tick) {
            fbe_world_collide(world.handle);
        }
        const fbe_vec3_t at = position(made);
        CAPTURE(corner);
        CHECK(at.x >= 0.2999F);
        CHECK((at.x * std::cos(other)) + (at.z * std::sin(other)) >= 0.2999F);
        CHECK(at.y >= 0.2999F);
        CHECK(std::hypot(at.x - start.x, at.y - 0.295F, at.z - start.z) < 0.05F);
        // And from there along either wall.
        for (int tick = 0; tick < 60; ++tick) {
            move(world.handle, made, 0.0F, -0.01F, other > 0.0F ? 0.03F : -0.03F);
        }
        CHECK(std::fabs(position(made).z - at.z) > 1.5F);
    }
}

// Barely in both of a corner a little wider than square, standing, the push out of the first wall
// goes free of the second, so it's only as it's pushed out of that that its move is seen to have
// begun in two, and what's near is gathered again: the second's still the one it's pushed out of,
// whatever the wider gather finds first.
TEST_CASE("a mover barely in two walls is pushed out of each, whatever's further off", "[scene]") {
    const test_world_t world;
    // Made before the walls, so it's gathered before them, and past what a mover standing gathers.
    // Its eight triangles put a wall's top where the second wall's face was.
    const std::uint64_t further = level(world.handle, fbe_geometry_plane(2));
    fbe_entity_set_scale(further, 0.05F, 1.0F, 0.05F, FBE_SPACE_LOCAL);
    const float pi = std::numbers::pi_v<float>;
    for (const float corner : { 0.52F, 0.56F, 0.6F }) {
        const float other = pi - (pi * corner);
        const std::uint64_t one_wall = wall_facing(world.handle, 0.0F, 1.0F, false);
        const std::uint64_t other_wall = wall_facing(world.handle, other, 1.0F, false);
        const fbe::scene::vec3_t start = in_corner(0.0F, other, 0.2985F, 0.2986F);
        fbe_entity_set_position(further, start.x, -0.6F, start.z, FBE_SPACE_WORLD);
        const std::uint64_t made = mover(world.handle, start.x, 0.0F, start.z, 0.3F);
        const fbe_vec3_t at = position(made);
        CAPTURE(corner, start.x, start.z, at.x, at.y, at.z);
        CHECK(at.x >= 0.2999F);
        CHECK((at.x * std::cos(other)) + (at.z * std::sin(other)) >= 0.2999F);
        CHECK(std::hypot(at.x - start.x, at.y, at.z - start.z) < 0.01F);
        fbe_entity_free(made);
        fbe_entity_free(one_wall);
        fbe_entity_free(other_wall);
    }
}

TEST_CASE("a mover squeezed between two walls and in the floor ends mid gap, on the floor",
          "[scene]") {
    // Walls 0.5 apart, and a mover 0.6 across put 0.02 off the middle and 0.005 into the floor,
    // walking along them or into one.
    for (const fbe::scene::vec3_t& walk : {
             fbe::scene::vec3_t(0.0F, -0.01F, 0.03F),
             fbe::scene::vec3_t(0.01F, -0.01F, 0.0F),
             fbe::scene::vec3_t(-0.01F, -0.01F, 0.02F),
             fbe::scene::vec3_t(0.0F, 0.0F, 0.0F),
         }) {
        const test_world_t world;
        box(world.handle, extent(-1.25F, -5.0F, -9.0F, -0.25F, 5.0F, 9.0F));
        box(world.handle, extent(0.25F, -5.0F, -9.0F, 1.25F, 5.0F, 9.0F));
        const std::uint64_t floor = level(world.handle, fbe_geometry_plane(1));
        fbe_entity_set_scale(floor, 20.0F, 1.0F, 20.0F, FBE_SPACE_LOCAL);
        const std::uint64_t made = mover(world.handle, 0.02F, 0.295F, 0.0F, 0.3F);
        for (int tick = 0; tick < 30; ++tick) {
            move(world.handle, made, walk.x, walk.y, walk.z);
            CHECK(std::fabs(position(made).x) < 0.25F);
            CHECK(position(made).y > 0.29F);
        }
        // Standing, it's pushed out of the walls, its deepest; falling, out of the floor too.
        move(world.handle, made, 0.0F, -0.01F, 0.0F);
        const fbe_vec3_t at = position(made);
        CAPTURE(walk.x, walk.z);
        CHECK(std::fabs(at.x) < 0.002F);
        CHECK(at.y > 0.2999F);
        CHECK(at.y < 0.305F);
    }
}

TEST_CASE("a mover pushed out of a corner isn't pushed through a wall beside it", "[scene]") {
    // In a floor and a wall, with a third wall, 0.02 thin, from just past touching it to well in
    // it, across the way out of the wall.
    for (const float beside : { 0.62F, 0.604F, 0.6F, 0.58F, 0.5F, 0.4F, 0.3F }) {
        const test_world_t world;
        box(world.handle, extent(-1.0F, -5.0F, -5.0F, 0.0F, 5.0F, 5.0F));
        box(world.handle, extent(beside, -5.0F, -5.0F, beside + 0.02F, 5.0F, 5.0F));
        const std::uint64_t floor = level(world.handle, fbe_geometry_plane(1));
        fbe_entity_set_scale(floor, 20.0F, 1.0F, 20.0F, FBE_SPACE_LOCAL);
        const std::uint64_t made =
            mover(world.handle, std::fmin(0.295F, beside * 0.45F), 0.295F, 0.0F, 0.3F);
        CAPTURE(beside);
        for (int tick = 0; tick < 40; ++tick) {
            move(world.handle, made, 0.03F, -0.01F, 0.002F);
            REQUIRE(position(made).x > 0.0F);
            REQUIRE(position(made).x < beside);
            REQUIRE(position(made).y > 0.29F);
        }
        if (beside < 0.6F) {
            CHECK(std::fabs(position(made).x - (beside * 0.5F)) < 0.002F);
        }
        CHECK(position(made).y > 0.2999F);
    }
}

TEST_CASE("a mover over a refitted mesh ends where one over a fresh copy of it does", "[scene]") {
    std::mt19937 random(4); // NOLINT(bugprone-random-generator-seed)
    std::uniform_real_distribution<float> nudge(-0.3F, 0.3F);
    std::uniform_real_distribution<float> place(-6.0F, 6.0F);
    const test_world_t refitted;
    // A sphere and a copy of it a little aside, overlapping, in two surfaces.
    const std::uint64_t geometry = fbe_geometry_sphere(24);
    fbe_geometry_add_surface(geometry);
    const fbe_mat4_t aside{ .m = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0.5F, 0.5F, 0, 1 } };
    fbe_geometry_add(geometry, geometry, &aside);
    const std::uint64_t mesh = fbe_entity_create(refitted.handle, 0, FBE_ENTITY_MESH);
    fbe_mesh_set_geometry(mesh, geometry);
    fbe_entity_set_collision_group(mesh, level_group);
    fbe_entity_set_scale(mesh, 3.0F, 3.0F, 3.0F, FBE_SPACE_LOCAL);
    const std::int32_t surfaces = fbe_geometry_surface_count(geometry);
    for (int round = 0; round < 40; ++round) {
        // Every vertex moved, flipped now and then, or transformed: refits, not builds.
        for (std::int32_t surface = 0; surface < surfaces; ++surface) {
            const std::int32_t count = fbe_surface_vertex_count(geometry, surface);
            std::vector<fbe_vertex_t> vertices(static_cast<std::size_t>(count));
            fbe_surface_vertices(geometry, surface, 0, vertices.data(), count);
            for (fbe_vertex_t& vertex : vertices) {
                vertex.position.x += nudge(random);
                vertex.position.y += nudge(random);
                vertex.position.z += nudge(random);
            }
            fbe_surface_set_vertices(geometry, surface, 0, vertices.data(), count);
        }
        if (round % 7 == 3) {
            fbe_geometry_flip(geometry);
        }
        if (round % 5 == 2) {
            const fbe_mat4_t skew{
                .m = { 1.1F, 0.2F, 0, 0, 0, 0.9F, 0, 0, 0.1F, 0, 1.05F, 0, 0.2F, 0, -0.1F, 1 },
            };
            fbe_geometry_transform(geometry, &skew);
        }
        // The same mesh on a fresh copy, whose tree is built, in a World of its own.
        const test_world_t fresh;
        const std::uint64_t other = level(fresh.handle, fbe_geometry_clone(geometry));
        fbe_entity_set_scale(other, 3.0F, 3.0F, 3.0F, FBE_SPACE_LOCAL);
        const float x = place(random);
        const float z = place(random);
        const std::uint64_t one = mover(refitted.handle, x, 8.0F, z, 0.3F);
        const std::uint64_t two = mover(fresh.handle, x, 8.0F, z, 0.3F);
        for (int i = 0; i < 30; ++i) {
            const float dx = nudge(random);
            const float dz = nudge(random);
            move(refitted.handle, one, dx, -0.4F, dz);
            move(fresh.handle, two, dx, -0.4F, dz);
            const fbe_vec3_t a = position(one);
            const fbe_vec3_t b = position(two);
            REQUIRE((a.x == b.x && a.y == b.y && a.z == b.z));
        }
        fbe_entity_free(one);
    }
    fbe_geometry_release(geometry);
}

TEST_CASE("a long walk among turned solids never gets 0.001 into them, nor stuck", "[scene]") {
    // The review's long walk at the worst three of 200 seeds of 20,000 frames, just past what were
    // their worst frames: 40 solids, boxes and cube meshes, turned every way, and a 0.3 by 0.6
    // mover falling and walking among them. Pushed off along a face's normal, it went 0.009 into
    // a box along a crease into a narrowing wedge (98, 190), or into an edge it was leaving (85);
    // backing off the way it came, the 200's worst is 0.00004. And at 30, a mover just its radius
    // from a box's edge froze there for good, every way.
    for (const auto& [seed, frames] : {
             std::pair{ 98U, 3850 },
             std::pair{ 190U, 14250 },
             std::pair{ 85U, 19350 },
             std::pair{ 30U, 2550 },
         }) {
        std::mt19937 random(seed); // NOLINT(bugprone-random-generator-seed)
        const test_world_t world;
        const std::uint64_t floor = level(world.handle, fbe_geometry_plane(1));
        fbe_entity_set_scale(floor, 30.0F, 1.0F, 30.0F, FBE_SPACE_LOCAL);
        std::uniform_real_distribution<float> place(-12.0F, 12.0F);
        std::uniform_real_distribution<float> unit(-1.0F, 1.0F);
        std::uniform_real_distribution<float> size(0.3F, 2.0F);
        std::vector<std::uint64_t> solids;
        for (int i = 0; i < 40; ++i) {
            const std::uint64_t solid =
                i % 2 == 0 ? box(world.handle, extent(-1.0F, -1.0F, -1.0F, 1.0F, 1.0F, 1.0F))
                           : level(world.handle, fbe_geometry_cube());
            const float sx = size(random);
            const float sy = size(random);
            const float sz = size(random);
            fbe_entity_set_scale(solid, sx, sy, sz, FBE_SPACE_LOCAL);
            const float qx = unit(random);
            const float qy = unit(random);
            const float qz = unit(random);
            const float qw = unit(random);
            fbe_entity_set_rotation(solid, qx, qy, qz, qw, FBE_SPACE_WORLD);
            const float px = place(random);
            const float py = size(random) - 0.5F;
            const float pz = place(random);
            fbe_entity_set_position(solid, px, py, pz, FBE_SPACE_WORLD);
            solids.push_back(solid);
        }
        const auto inside_any = [&](fbe_vec3_t p) {
            return std::ranges::any_of(solids, [&](std::uint64_t solid) {
                fbe_vec3_t local{};
                fbe_entity_transform(0, solid, FBE_TRANSFORM_POINT, p.x, p.y, p.z, &local);
                return std::fabs(local.x) < 1.0F && std::fabs(local.y) < 1.0F &&
                       std::fabs(local.z) < 1.0F;
            });
        };
        const auto clear = [&](fbe_vec3_t p) {
            return std::ranges::all_of(solids, [&](std::uint64_t solid) {
                fbe_mat4_t matrix{};
                fbe_entity_matrix(solid, FBE_SPACE_WORLD, &matrix);
                return apart(matrix, extent(-1.0F, -1.0F, -1.0F, 1.0F, 1.0F, 1.0F), vec(p), 0.5F) >
                       0.3F;
            });
        };
        fbe_vec3_t start{};
        do {
            const float sx = place(random);
            const float sz = place(random);
            start = { .x = sx, .y = 3.0F, .z = sz };
        } while (inside_any(start) || !clear(start));
        const std::uint64_t made = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
        fbe_entity_set_collision_group(made, mover_group);
        fbe_entity_set_collision_radius(made, 0.3F, 0.6F);
        fbe_entity_set_position(made, start.x, start.y, start.z, FBE_SPACE_WORLD);
        fbe_world_collide(world.handle);
        fbe_entity_set_step_height(made, 0.2F);
        std::uniform_real_distribution<float> speed(0.0F, 0.6F);
        float fall = 0.0F;
        float dx = 0.0F;
        float dz = 0.0F;
        float worst = 0.0F;
        fbe_vec3_t last = position(made);
        int still = 0;
        for (int frame = 0; frame < frames; ++frame) {
            if (frame % 30 == 0) {
                const float pace = speed(random);
                // The review's walk's own constant, so its seeds walk as they did.
                const float angle = unit(random) * 3.14159F; // NOLINT(modernize-use-std-numbers)
                dx = std::cos(angle) * pace;
                dz = std::sin(angle) * pace;
            }
            fall = std::min(fall + 0.02F, 0.5F);
            move(world.handle, made, dx, -fall, dz);
            std::array<fbe_collision_t, 32> touched{};
            const std::int32_t count = fbe_entity_collisions(made, touched.data(), 32);
            for (std::int32_t i = 0; i < std::min(count, 32); ++i) {
                if (touched[static_cast<std::size_t>(i)].normal.y > 0.7F) {
                    fall = 0.0F;
                }
            }
            const fbe::scene::vec3_t at = vec(position(made));
            for (const std::uint64_t solid : solids) {
                fbe_mat4_t matrix{};
                fbe_entity_matrix(solid, FBE_SPACE_WORLD, &matrix);
                worst = std::fmax(
                    worst,
                    0.3F - apart(matrix, extent(-1.0F, -1.0F, -1.0F, 1.0F, 1.0F, 1.0F), at, 0.5F));
            }
            if (std::fabs(at.x) > 14.0F || std::fabs(at.z) > 14.0F) {
                fbe_entity_set_position(made, start.x, 3.0F, start.z, FBE_SPACE_WORLD);
                fbe_entity_reset_collisions(made);
                fbe_world_collide(world.handle);
            }
            // Not moving at all for 60 frames as it walks, as in a dead end: there's a way out.
            const fbe_vec3_t now = position(made);
            const float moved = std::hypot(now.x - last.x, now.y - last.y, now.z - last.z);
            still = moved < 1e-7F && std::hypot(dx, dz) > 0.05F ? still + 1 : 0;
            if (still == 60) {
                CAPTURE(seed, frame);
                CHECK(ways_out(world.handle, made) > 0);
            }
            last = position(made);
        }
        CAPTURE(seed);
        CHECK(worst < 0.001F);
    }
}

TEST_CASE("a step as high as the step height is climbed", "[scene]") {
    for (const float high : { 0.295F, 0.299F, 0.3F }) {
        const test_world_t world;
        box(world.handle, extent(-10.0F, -1.0F, -10.0F, 10.0F, 0.0F, 10.0F));
        box(world.handle, extent(1.0F, 0.0F, -5.0F, 5.0F, high, 5.0F));
        const std::uint64_t made = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
        fbe_entity_set_collision_group(made, mover_group);
        fbe_entity_set_collision_radius(made, 0.3F, 0.9F);
        fbe_entity_set_step_height(made, 0.3F);
        fbe_entity_set_position(made, 0.69F, 0.901F, 0.0F, FBE_SPACE_WORLD);
        fbe_world_collide(world.handle);
        move(world.handle, made, 1.0F, -0.01F, 0.0F);
        const fbe_vec3_t at = position(made);
        CAPTURE(high, at.x, at.y);
        CHECK(at.x > 1.5F);
        CHECK(std::fabs(at.y - (high + 0.901F)) < 0.003F);
    }
}

TEST_CASE("a mover just its radius from a box's edge goes away from it", "[scene]") {
    // From the long walk's seed 30: its distance from the edge's line came out exactly its
    // radius, so a root at time 0 held it there whichever way it went.
    const test_world_t world;
    const std::uint64_t floor = level(world.handle, fbe_geometry_plane(1));
    fbe_entity_set_scale(floor, 30.0F, 1.0F, 30.0F, FBE_SPACE_LOCAL);
    const std::uint64_t solid = box(world.handle, extent(-1.0F, -1.0F, -1.0F, 1.0F, 1.0F, 1.0F));
    fbe_entity_set_scale(solid, 0x1.6eb39ep-1F, 0x1.b2b2ap-2F, 0x1.7c8c44p+0F, FBE_SPACE_LOCAL);
    fbe_entity_set_rotation(solid, -0x1.e8801ap-3F, -0x1.6390e6p-1F, -0x1.86f8p-2F, -0x1.1f61aap-1F,
                            FBE_SPACE_WORLD);
    fbe_entity_set_position(solid, 0x1.93817p+2F, 0x1.be1328p-2F, 0x1.8c78dp+2F, FBE_SPACE_WORLD);
    const std::uint64_t made = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
    fbe_entity_set_collision_group(made, mover_group);
    fbe_entity_set_collision_radius(made, 0.3F, 0.6F);
    fbe_entity_set_step_height(made, 0.2F);
    fbe_entity_set_position(made, 0x1.5f80c4p+2F, 0x1.343958p-1F, 0x1.4bb43p+2F, FBE_SPACE_WORLD);
    fbe_world_collide(world.handle);
    // Every way it goes, if only a little toward the box.
    CHECK(ways_out(world.handle, made) == 8);
}

TEST_CASE("many movers come out the same in two worlds alike, none in a wall", "[scene]") {
    // Enough to go to the workers: two worlds alike, the second's entities in the first's freed
    // slots, every mover walking into the others and the walls of a box, come out bit for bit the
    // same, however the workers took the moves; and none has its middle in a wall or the floor,
    // however they crowd.
    const auto walk = [](std::vector<fbe_vec3_t>& ends) {
        const test_world_t world;
        fbe_world_set_collision(world.handle, mover_group, mover_group, FBE_RESPONSE_SLIDE);
        box(world.handle, extent(-12.0F, -1.0F, -12.0F, 12.0F, 0.0F, 12.0F));
        // A wall each side, 11 to 12 out, each box from its least corner to its greatest.
        for (const auto& [low, high] : { std::pair{ -12.0F, -11.0F }, std::pair{ 11.0F, 12.0F } }) {
            box(world.handle, extent(low, 0.0F, -12.0F, high, 3.0F, 12.0F));
            box(world.handle, extent(-12.0F, 0.0F, low, 12.0F, 3.0F, high));
        }
        std::mt19937 random(21); // NOLINT(bugprone-random-generator-seed)
        // On a grid, apart, and slower than half their radius a frame, so none closes on another
        // faster than its radius, which squeezes one into a wall.
        std::uniform_real_distribution<float> pace(-0.1F, 0.1F);
        std::vector<std::uint64_t> movers;
        std::vector<fbe_vec3_t> paces;
        for (int i = 0; i < 200; ++i) {
            const int across = i % 15;
            const int along = i / 15;
            const auto column = static_cast<float>(across);
            const auto row = static_cast<float>(along);
            movers.push_back(
                mover(world.handle, -9.0F + (1.25F * column), 1.0F, -9.0F + (1.25F * row), 0.3F));
            const float x = pace(random);
            const float z = pace(random);
            paces.push_back({ .x = x, .y = -0.05F, .z = z });
        }
        for (int frame = 0; frame < 120; ++frame) {
            for (std::size_t i = 0; i < movers.size(); ++i) {
                fbe_entity_translate(movers[i], paces[i].x, paces[i].y, paces[i].z,
                                     FBE_SPACE_WORLD);
            }
            fbe_world_collide(world.handle);
        }
        ends.clear();
        for (const std::uint64_t made : movers) {
            ends.push_back(position(made));
        }
    };
    std::vector<fbe_vec3_t> first;
    std::vector<fbe_vec3_t> second;
    walk(first);
    walk(second);
    REQUIRE(first.size() == second.size());
    int differ = 0;
    int out = 0;
    const auto same = [](fbe_vec3_t a, fbe_vec3_t b) {
        return std::bit_cast<std::uint32_t>(a.x) == std::bit_cast<std::uint32_t>(b.x) &&
               std::bit_cast<std::uint32_t>(a.y) == std::bit_cast<std::uint32_t>(b.y) &&
               std::bit_cast<std::uint32_t>(a.z) == std::bit_cast<std::uint32_t>(b.z);
    };
    for (std::size_t i = 0; i < first.size(); ++i) {
        differ += same(first[i], second[i]) ? 0 : 1;
        const bool inside =
            std::fabs(first[i].x) < 11.0F && std::fabs(first[i].z) < 11.0F && first[i].y > 0.0F;
        out += inside ? 0 : 1;
    }
    CHECK(differ == 0);
    CHECK(out == 0);
}

TEST_CASE("one more mover far away changes nothing for the others", "[scene]") {
    // 63 against the same with a 64th that goes nowhere near them: however many there are, and so
    // whatever runs them, their ends and contacts are the same, bit for bit.
    const auto walk = [](bool one_more) {
        const test_world_t world;
        fbe_world_set_collision(world.handle, mover_group, mover_group, FBE_RESPONSE_SLIDE);
        box(world.handle, extent(-12.0F, -1.0F, -12.0F, 12.0F, 0.0F, 12.0F));
        std::mt19937 random(9); // NOLINT(bugprone-random-generator-seed)
        std::uniform_real_distribution<float> pace(-0.1F, 0.1F);
        std::vector<std::uint64_t> movers;
        std::vector<fbe_vec3_t> paces;
        for (int i = 0; i < 63; ++i) {
            const int across = i % 15;
            const int along = i / 15;
            movers.push_back(mover(world.handle, -9.0F + (1.25F * static_cast<float>(across)), 1.0F,
                                   -9.0F + (1.25F * static_cast<float>(along)), 0.3F));
            const float x = pace(random);
            const float z = pace(random);
            paces.push_back({ .x = x, .y = -0.05F, .z = z });
        }
        const std::uint64_t far = one_more ? mover(world.handle, 900.0F, 1.0F, 900.0F, 0.3F) : 0;
        std::vector<std::uint32_t> bits;
        for (int frame = 0; frame < 60; ++frame) {
            for (std::size_t i = 0; i < movers.size(); ++i) {
                fbe_entity_translate(movers[i], paces[i].x, paces[i].y, paces[i].z,
                                     FBE_SPACE_WORLD);
            }
            if (far != 0) {
                fbe_entity_translate(far, 0.1F, 0.0F, 0.0F, FBE_SPACE_WORLD);
            }
            fbe_world_collide(world.handle);
            for (const std::uint64_t made : movers) {
                const fbe_vec3_t at = position(made);
                bits.push_back(std::bit_cast<std::uint32_t>(at.x));
                bits.push_back(std::bit_cast<std::uint32_t>(at.y));
                bits.push_back(std::bit_cast<std::uint32_t>(at.z));
                std::array<fbe_collision_t, 16> touched{};
                const std::int32_t count =
                    fbe_entity_collisions(made, touched.data(), touched.size());
                bits.push_back(static_cast<std::uint32_t>(count));
                for (std::int32_t c = 0; c < count && c < 16; ++c) {
                    const fbe_collision_t& one = touched[static_cast<std::size_t>(c)];
                    bits.push_back(std::bit_cast<std::uint32_t>(one.point.x));
                    bits.push_back(std::bit_cast<std::uint32_t>(one.point.y));
                    bits.push_back(std::bit_cast<std::uint32_t>(one.point.z));
                    bits.push_back(std::bit_cast<std::uint32_t>(one.normal.x));
                    bits.push_back(std::bit_cast<std::uint32_t>(one.normal.y));
                    bits.push_back(std::bit_cast<std::uint32_t>(one.normal.z));
                    bits.push_back(std::bit_cast<std::uint32_t>(one.time));
                }
            }
        }
        return bits;
    };
    CHECK(walk(false) == walk(true));
}

TEST_CASE("a mover and its child, both blocked, end alike whichever was made first", "[scene]") {
    const auto run = [](bool parent_first) {
        const test_world_t world;
        fbe_world_set_collision(world.handle, 1, 2, FBE_RESPONSE_SLIDE);
        const auto wall = [&](float x0, float z0) {
            const std::uint64_t made = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
            fbe_entity_set_collision_group(made, 2);
            fbe_entity_set_collision_shape(made, FBE_COLLISION_BOX);
            const fbe_vec3_t low{ .x = x0, .y = -5.0F, .z = z0 };
            const fbe_vec3_t high{ .x = x0 + 2.0F, .y = 5.0F, .z = z0 + 2.0F };
            const fbe_aabb_t extent{ .min = low, .max = high };
            fbe_entity_set_collision_box(made, &extent);
        };
        wall(10.0F, -1.0F);
        wall(12.0F, 1.0F);
        const auto pivot = [&](float x, float z) {
            const std::uint64_t made = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
            fbe_entity_set_collision_group(made, 1);
            fbe_entity_set_collision_radius(made, 0.5F, 0.5F);
            fbe_entity_set_position(made, x, 0.0F, z, FBE_SPACE_WORLD);
            return made;
        };
        std::uint64_t parent = 0;
        std::uint64_t child = 0;
        if (parent_first) {
            parent = pivot(9.0F, 0.0F);
            child = pivot(11.0F, 2.0F);
        } else {
            child = pivot(11.0F, 2.0F);
            parent = pivot(9.0F, 0.0F);
        }
        fbe_entity_set_parent(child, parent, true);
        fbe_world_collide(world.handle);
        for (int frame = 0; frame < 3; ++frame) {
            fbe_entity_translate(parent, 0.8F, 0.0F, 0.0F, FBE_SPACE_WORLD);
            fbe_entity_translate(child, 0.3F, 0.0F, 0.0F, FBE_SPACE_WORLD);
            fbe_world_collide(world.handle);
        }
        return std::pair{ position(parent), position(child) };
    };
    const auto [first_parent, first_child] = run(true);
    const auto [second_parent, second_child] = run(false);
    CHECK(first_parent.x == second_parent.x);
    CHECK(first_child.x == second_child.x);
    CHECK(first_parent.x < 9.6F);
    CHECK(first_child.x < 11.6F);
}

TEST_CASE("a copied tree's movers touch ties as its original's do", "[scene]") {
    const auto rules = [](std::uint64_t world) {
        fbe_world_set_collision(world, 1, 2, FBE_RESPONSE_SLIDE);
        fbe_world_set_collision(world, 1, 3, FBE_RESPONSE_STOP);
    };
    const auto floor = [](std::uint64_t world, std::int32_t group) {
        const std::uint64_t made = fbe_entity_create(world, 0, FBE_ENTITY_PIVOT);
        fbe_entity_set_collision_group(made, group);
        fbe_entity_set_collision_shape(made, FBE_COLLISION_BOX);
        const fbe_vec3_t low{ .x = -50.0F, .y = -1.0F, .z = -50.0F };
        const fbe_vec3_t high{ .x = 50.0F, .y = 0.0F, .z = 50.0F };
        const fbe_aabb_t extent{ .min = low, .max = high };
        fbe_entity_set_collision_box(made, &extent);
        return made;
    };
    const auto walk = [](std::uint64_t world) {
        const std::uint64_t made = fbe_entity_create(world, 0, FBE_ENTITY_PIVOT);
        fbe_entity_set_collision_group(made, 1);
        fbe_entity_set_collision_radius(made, 0.5F, 0.5F);
        fbe_entity_set_position(made, 0.0F, 1.0F, 0.0F, FBE_SPACE_WORLD);
        fbe_world_collide(world);
        fbe_entity_translate(made, 2.0F, -1.0F, 0.0F, FBE_SPACE_WORLD);
        fbe_world_collide(world);
        return position(made);
    };
    // The floor it stops at made first, but second among the pivot's children.
    const test_world_t world;
    rules(world.handle);
    const std::uint64_t stops = floor(world.handle, 3);
    const std::uint64_t slides = floor(world.handle, 2);
    const std::uint64_t pivot = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
    fbe_entity_set_parent(slides, pivot, true);
    fbe_entity_set_parent(stops, pivot, true);
    const test_world_t other;
    rules(other.handle);
    REQUIRE(fbe_entity_copy(pivot, other.handle, 0) != 0);
    const fbe_vec3_t original = walk(world.handle);
    const fbe_vec3_t copied = walk(other.handle);
    CHECK(original.x == copied.x);
    CHECK(original.y == copied.y);
}

TEST_CASE("a free child under a blocked parent goes back with it, whichever was made first",
          "[scene]") {
    const auto run = [](bool parent_first) {
        const test_world_t world;
        fbe_world_set_collision(world.handle, 1, 2, FBE_RESPONSE_SLIDE);
        const std::uint64_t wall = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
        fbe_entity_set_collision_group(wall, 2);
        fbe_entity_set_collision_shape(wall, FBE_COLLISION_BOX);
        const fbe_vec3_t low{ .x = 10.0F, .y = -5.0F, .z = -1.0F };
        const fbe_vec3_t high{ .x = 12.0F, .y = 5.0F, .z = 1.0F };
        const fbe_aabb_t extent{ .min = low, .max = high };
        fbe_entity_set_collision_box(wall, &extent);
        const auto pivot = [&](float x, float z) {
            const std::uint64_t made = fbe_entity_create(world.handle, 0, FBE_ENTITY_PIVOT);
            fbe_entity_set_collision_group(made, 1);
            fbe_entity_set_collision_radius(made, 0.5F, 0.5F);
            fbe_entity_set_position(made, x, 0.0F, z, FBE_SPACE_WORLD);
            return made;
        };
        // Its child's off to the side, with nothing in its way.
        const std::uint64_t first = pivot(9.0F, parent_first ? 0.0F : 5.0F);
        const std::uint64_t second = pivot(9.0F, parent_first ? 5.0F : 0.0F);
        const std::uint64_t parent = parent_first ? first : second;
        const std::uint64_t child = parent_first ? second : first;
        fbe_entity_set_parent(child, parent, true);
        fbe_world_collide(world.handle);
        fbe_entity_translate(parent, 0.8F, 0.0F, 0.0F, FBE_SPACE_WORLD);
        fbe_world_collide(world.handle);
        return std::pair{ position(parent), position(child) };
    };
    const auto [first_parent, first_child] = run(true);
    const auto [second_parent, second_child] = run(false);
    CHECK(first_parent.x == second_parent.x);
    CHECK(first_child.x == second_child.x);
    CHECK(first_parent.x < 9.6F);
    CHECK(first_child.x == first_parent.x);
}

// A mover resting on ground touches it at every collide, standing still or walking along it, not
// only when it moved into it, so a game's "is it on a floor" is the same every tick; one just off
// the ground, by more than the skin, touches nothing.
TEST_CASE("a mover resting on ground touches it at every collide", "[scene]") {
    const test_world_t world;
    const std::uint64_t floor = level(world.handle, fbe_geometry_plane(1));
    fbe_entity_set_scale(floor, 20.0F, 1.0F, 20.0F, FBE_SPACE_LOCAL);
    const std::uint64_t made = mover(world.handle, 0.0F, 0.6F, 0.0F, 0.5F);
    const auto touched_floor = [&] {
        std::array<fbe_collision_t, 8> touched{};
        const std::int32_t count = fbe_entity_collisions(made, touched.data(), 8);
        REQUIRE(count >= 0);
        return std::ranges::any_of(touched.begin(), touched.begin() + count,
                                   [&](const fbe_collision_t& one) {
                                       return one.entity == floor && one.normal.y > 0.99F;
                                   });
    };
    move(world.handle, made, 0.0F, -0.2F, 0.0F);
    CHECK(touched_floor());
    const float landed = position(made).y;
    CHECK(std::fabs(landed - 0.501F) < 0.001F);
    for (int tick = 0; tick < 4; ++tick) {
        CAPTURE(tick);
        move(world.handle, made, 0.0F, 0.0F, 0.0F);
        CHECK(touched_floor());
        move(world.handle, made, 0.1F, 0.0F, 0.0F);
        CHECK(touched_floor());
        CHECK(position(made).y == landed);
    }
    std::array<fbe_collision_t, 8> touched{};
    const std::int32_t count = fbe_entity_collisions(made, touched.data(), 8);
    REQUIRE(count >= 1);
    CHECK(touched.at(0).point.y == 0.0F);
    // Touched where it is: the move's end.
    CHECK(touched.at(0).time == 1.0F);
    SECTION("but not off the ground by more than the skin") {
        move(world.handle, made, 0.0F, 0.01F, 0.0F);
        CHECK(!touched_floor());
        CHECK(fbe_entity_collisions(made, nullptr, 0) == 0);
    }
    SECTION("nor where the World doesn't collide them") {
        fbe_world_set_collision(world.handle, mover_group, level_group, FBE_RESPONSE_NONE);
        move(world.handle, made, 0.0F, 0.0F, 0.0F);
        CHECK(!touched_floor());
    }
}
