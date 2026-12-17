// How a World's moves are run, by the scene's insides: here or on the job system's workers, they
// come out the same; and what a long sweep leaves in a thread's scratch.

#include "fbengine.h"
#include "scene/scene.hpp"

#include <array>
#include <bit>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstdint>
#include <random>
#include <vector>

namespace {

constexpr std::int32_t mover_group = 1;
constexpr std::int32_t level_group = 2;

/// Back to what's worth it at a test's end.
struct path_t {
    explicit path_t(fbe::scene::move_path_t path) {
        fbe::scene::set_move_path(path);
    }
    path_t(const path_t&) = delete;
    path_t& operator=(const path_t&) = delete;
    path_t(path_t&&) = delete;
    path_t& operator=(path_t&&) = delete;
    ~path_t() {
        fbe::scene::set_move_path(fbe::scene::move_path_t::AS_WORTH);
    }
};

void free_world(std::uint64_t world) {
    fbe_world_free(world);
    std::array<std::uint64_t, 64> some{};
    while (fbe_entity_freed(some.data(), some.size()) != 0) {}
}

/// Every bit of where the movers end and what they touched; `mixed`, with some standing still,
/// some stopping, one hidden and shown again, one made partway, and the level changing under them.
std::vector<std::uint32_t> walk(int count, bool mixed = false) {
    const std::uint64_t world = fbe_world_create();
    fbe_world_set_collision(world, mover_group, mover_group, FBE_RESPONSE_SLIDE);
    fbe_world_set_collision(world, mover_group, level_group, FBE_RESPONSE_SLIDE);
    const std::uint64_t floor = fbe_entity_create(world, 0, FBE_ENTITY_PLANE);
    fbe_entity_set_collision_group(floor, level_group);
    // Two terrains and a mesh among them, whose triangles a move's scratch finds, so a scratch that
    // kept what the last move or the last terrain had would show.
    for (const float place : { 0.0F, 16.0F }) {
        const std::uint64_t terrain = fbe_entity_create(world, 0, FBE_ENTITY_TERRAIN);
        fbe_terrain_set_size(terrain, 16);
        fbe_entity_set_collision_group(terrain, level_group);
        fbe_entity_set_position(terrain, place, place / 16.0F, 0.0F, FBE_SPACE_WORLD);
        std::vector<float> heights(std::size_t{ 17 } * 17);
        for (std::size_t i = 0; i < heights.size(); ++i) {
            const float height = (i % 2 == 0) ? 0.3F : 0.1F;
            heights[i] = place > 0.0F ? height * 3.0F : height;
        }
        fbe_terrain_set_heights(terrain, heights.data(), static_cast<std::int32_t>(heights.size()));
    }
    const std::uint64_t mesh = fbe_entity_create(world, 0, FBE_ENTITY_MESH);
    const std::uint64_t sphere = fbe_geometry_sphere(12);
    fbe_mesh_set_geometry(mesh, sphere);
    fbe_geometry_release(sphere);
    fbe_entity_set_collision_group(mesh, level_group);
    fbe_entity_set_collision_shape(mesh, FBE_COLLISION_MESH);
    fbe_entity_set_position(mesh, 6.0F, 1.0F, 3.0F, FBE_SPACE_WORLD);
    std::mt19937 random(5); // NOLINT(bugprone-random-generator-seed)
    std::uniform_real_distribution<float> pace(-0.1F, 0.1F);
    std::vector<std::uint64_t> movers;
    std::vector<std::array<float, 3>> paces;
    for (int i = 0; i < count; ++i) {
        const std::uint64_t mover = fbe_entity_create(world, 0, FBE_ENTITY_PIVOT);
        fbe_entity_set_collision_group(mover, mover_group);
        fbe_entity_set_collision_radius(mover, 0.3F, 0.3F);
        const int across = i % 15;
        const int along = i / 15;
        fbe_entity_set_position(mover, 1.25F * static_cast<float>(across), 1.0F,
                                1.25F * static_cast<float>(along), FBE_SPACE_WORLD);
        movers.push_back(mover);
        const float x = pace(random);
        const float z = pace(random);
        paces.push_back({ x, -0.05F, z });
    }
    if (mixed) {
        for (std::size_t i = 0; i < paces.size(); i += 3) {
            paces[i] = { 0.0F, 0.0F, 0.0F };
        }
    }
    fbe_world_collide(world);
    std::vector<std::uint32_t> bits;
    for (int frame = 0; frame < 60; ++frame) {
        if (mixed && frame == 20) {
            for (std::size_t i = 1; i < paces.size(); i += 3) {
                paces[i] = { 0.0F, 0.0F, 0.0F };
            }
        }
        if (mixed && frame == 25) {
            fbe_entity_translate(mesh, 0.5F, 0.0F, 0.0F, FBE_SPACE_WORLD);
        }
        if (mixed && frame == 30) {
            fbe_entity_set_hidden(movers[4], true);
        }
        if (mixed && frame == 40) {
            fbe_entity_set_hidden(movers[4], false);
        }
        if (mixed && frame == 45) {
            const std::uint64_t late = fbe_entity_create(world, 0, FBE_ENTITY_PIVOT);
            fbe_entity_set_collision_group(late, mover_group);
            fbe_entity_set_collision_radius(late, 0.3F, 0.3F);
            fbe_entity_set_position(late, 1.25F * 3.0F, 1.0F, 0.6F, FBE_SPACE_WORLD);
            movers.push_back(late);
            paces.push_back({ 0.0F, -0.05F, 0.0F });
        }
        for (std::size_t i = 0; i < movers.size(); ++i) {
            fbe_entity_translate(movers[i], paces[i][0], paces[i][1], paces[i][2], FBE_SPACE_WORLD);
        }
        fbe_world_collide(world);
        for (const std::uint64_t mover : movers) {
            fbe_vec3_t at{};
            REQUIRE(fbe_entity_position(mover, FBE_SPACE_WORLD, &at));
            bits.push_back(std::bit_cast<std::uint32_t>(at.x));
            bits.push_back(std::bit_cast<std::uint32_t>(at.y));
            bits.push_back(std::bit_cast<std::uint32_t>(at.z));
            std::array<fbe_collision_t, 16> touched{};
            const std::int32_t contacts =
                fbe_entity_collisions(mover, touched.data(), touched.size());
            bits.push_back(static_cast<std::uint32_t>(contacts));
            for (std::int32_t c = 0; c < contacts && c < 16; ++c) {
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
    free_world(world);
    return bits;
}

} // namespace

TEST_CASE("moves come out the same here and on the workers, positions and contacts", "[scene]") {
    for (const int count : { 16, 17, 63, 64, 200 }) {
        std::vector<std::uint32_t> here;
        std::vector<std::uint32_t> workers;
        std::vector<std::uint32_t> worth;
        {
            const path_t path(fbe::scene::move_path_t::HERE);
            here = walk(count);
        }
        {
            const path_t path(fbe::scene::move_path_t::WORKERS);
            workers = walk(count);
        }
        worth = walk(count);
        CAPTURE(count);
        CHECK(here == workers);
        CHECK(here == worth);
    }
}

TEST_CASE("moves gone by again come out as those worked out, as movers stop, come, and go",
          "[scene]") {
    std::vector<std::uint32_t> kept;
    std::vector<std::uint32_t> worked;
    {
        const path_t path(fbe::scene::move_path_t::HERE);
        kept = walk(45, true);
        fbe::scene::set_collide_keeping(false);
        worked = walk(45, true);
        fbe::scene::set_collide_keeping(true);
    }
    CHECK(kept == worked);
}

TEST_CASE("a still crowd works out no moves at a collide, and one that moves only its own",
          "[scene]") {
    const path_t path(fbe::scene::move_path_t::HERE);
    const std::uint64_t world = fbe_world_create();
    fbe_world_set_collision(world, mover_group, mover_group, FBE_RESPONSE_SLIDE);
    fbe_world_set_collision(world, mover_group, level_group, FBE_RESPONSE_SLIDE);
    const std::uint64_t floor = fbe_entity_create(world, 0, FBE_ENTITY_PLANE);
    fbe_entity_set_collision_group(floor, level_group);
    std::vector<std::uint64_t> crowd;
    for (int i = 0; i < 15; ++i) {
        const std::uint64_t one = fbe_entity_create(world, 0, FBE_ENTITY_PIVOT);
        fbe_entity_set_collision_group(one, mover_group);
        fbe_entity_set_collision_radius(one, 0.3F, 0.3F);
        fbe_entity_set_position(one, 10.0F * static_cast<float>(i), 0.3F, 0.0F, FBE_SPACE_WORLD);
        crowd.push_back(one);
    }
    const auto on_the_floor = [&] {
        for (const std::uint64_t one : crowd) {
            std::array<fbe_collision_t, 4> touched{};
            CHECK(fbe_entity_collisions(one, touched.data(), touched.size()) == 1);
            CHECK(touched[0].entity == floor);
        }
    };
    fbe_world_collide(world);
    CHECK(fbe::scene::moves_run_here() == 15);
    fbe_world_collide(world);
    // Standing where they were, with nothing near them changed, as they were, ground and all.
    CHECK(fbe::scene::moves_run_here() == 0);
    CHECK(fbe::scene::targets_built_again() == 0);
    on_the_floor();
    // One stepping: its move, then its move to where it is with it touched there, then nothing.
    fbe_entity_translate(crowd[7], 0.5F, 0.0F, 0.0F, FBE_SPACE_WORLD);
    fbe_world_collide(world);
    CHECK(fbe::scene::moves_worked_out() == 1);
    CHECK(fbe::scene::targets_built_again() == 0);
    fbe_world_collide(world);
    CHECK(fbe::scene::moves_worked_out() == 1);
    CHECK(fbe::scene::targets_built_again() == 1);
    fbe_world_collide(world);
    CHECK(fbe::scene::moves_worked_out() == 0);
    on_the_floor();
    // Another walking into one that stands still: that one's touched, as well as on the floor.
    fbe_entity_set_position(crowd[3], 40.0F, 0.3F, 0.7F, FBE_SPACE_WORLD);
    fbe_world_collide(world);
    fbe_world_collide(world);
    fbe_entity_translate(crowd[3], 0.0F, 0.0F, -0.2F, FBE_SPACE_WORLD);
    fbe_world_collide(world);
    std::array<fbe_collision_t, 4> touched{};
    REQUIRE(fbe_entity_collisions(crowd[4], touched.data(), touched.size()) == 2);
    // Its own touch comes after the one it's given, as the mover that walked was made first.
    CHECK(touched[0].entity == crowd[3]);
    CHECK(touched[1].entity == floor);
    // The floor going takes it from under them all.
    fbe_entity_free(floor);
    fbe_world_collide(world);
    CHECK(fbe::scene::moves_worked_out() == 15);
    free_world(world);
}

TEST_CASE("a long sweep leaves no more than a cap in a thread's scratch", "[scene]") {
    const path_t path(fbe::scene::move_path_t::HERE);
    const std::uint64_t world = fbe_world_create();
    fbe_world_set_collision(world, mover_group, level_group, FBE_RESPONSE_SLIDE);
    const std::uint64_t terrain = fbe_entity_create(world, 0, FBE_ENTITY_TERRAIN);
    fbe_terrain_set_size(terrain, 512);
    fbe_entity_set_collision_group(terrain, level_group);
    const std::uint64_t mover = fbe_entity_create(world, 0, FBE_ENTITY_PIVOT);
    fbe_entity_set_collision_group(mover, mover_group);
    fbe_entity_set_collision_radius(mover, 0.5F, 0.5F);
    fbe_entity_set_position(mover, 1.0F, 1.0F, 1.0F, FBE_SPACE_WORLD);
    fbe_world_collide(world);
    // From corner to corner, its box over every square of the grid.
    fbe_entity_set_position(mover, 511.0F, 1.0F, 511.0F, FBE_SPACE_WORLD);
    fbe_world_collide(world);
    CHECK(fbe::scene::move_scratch_kept() <= std::size_t{ 1 } << 16U);
    free_world(world);
}

TEST_CASE("cheap moves first don't keep long ones from the workers", "[scene]") {
    const std::uint64_t world = fbe_world_create();
    fbe_world_set_collision(world, mover_group, level_group, FBE_RESPONSE_SLIDE);
    const auto pivot = [&](float x, float y, float z) {
        const std::uint64_t made = fbe_entity_create(world, 0, FBE_ENTITY_PIVOT);
        fbe_entity_set_collision_group(made, mover_group);
        fbe_entity_set_collision_radius(made, 0.5F, 0.5F);
        fbe_entity_set_position(made, x, y, z, FBE_SPACE_WORLD);
        return made;
    };
    // Made first, in an open field, far from it all.
    std::vector<std::uint64_t> cheap;
    cheap.reserve(16);
    for (int i = 0; i < 16; ++i) {
        cheap.push_back(pivot(-1000.0F - (3.0F * static_cast<float>(i)), 1.0F, -1000.0F));
    }
    const std::uint64_t terrain = fbe_entity_create(world, 0, FBE_ENTITY_TERRAIN);
    fbe_terrain_set_size(terrain, 256);
    fbe_entity_set_collision_group(terrain, level_group);
    std::vector<std::uint64_t> heavy;
    heavy.reserve(150);
    for (int i = 0; i < 150; ++i) {
        heavy.push_back(pivot(1.0F, 1.0F, 1.0F));
    }
    fbe_world_collide(world);
    for (const std::uint64_t mover : cheap) {
        fbe_entity_translate(mover, 0.01F, 0.0F, 0.0F, FBE_SPACE_WORLD);
    }
    for (const std::uint64_t mover : heavy) {
        fbe_entity_set_position(mover, 255.0F, 1.0F, 255.0F, FBE_SPACE_WORLD);
    }
    fbe_world_collide(world);
    // A long sweep takes more than waking the workers does, so it's soon past the cheap ones.
    CHECK(fbe::scene::moves_run_here() < 16 + 16);
    free_world(world);
}

TEST_CASE("moves on the workers keep to scratches made before they start", "[scene]") {
    const path_t path(fbe::scene::move_path_t::WORKERS);
    const std::vector<std::uint32_t> first = walk(200);
    const std::size_t count = fbe::scene::move_scratch_count();
    CHECK(count > 1);
    // As many as there were ranges, and no more for another run of them.
    const std::vector<std::uint32_t> second = walk(200);
    CHECK(fbe::scene::move_scratch_count() == count);
    CHECK(first == second);
}

TEST_CASE("a decal leaves a far mesh's tree unmade", "[scene][decal]") {
    const std::uint64_t world = fbe_world_create();
    const std::uint64_t mesh = fbe_entity_create(world, 0, FBE_ENTITY_MESH);
    const std::uint64_t geometry = fbe_geometry_cube();
    REQUIRE(fbe_mesh_set_geometry(mesh, geometry));
    REQUIRE(fbe_entity_set_position(mesh, 1000.0F, 0.0F, 0.0F, FBE_SPACE_WORLD));
    fbe_mat4_t box{};
    box.m[0] = 1.0F;
    box.m[5] = 1.0F;
    box.m[10] = 1.0F;
    box.m[15] = 1.0F;
    const std::uint64_t made = fbe_geometry_decal(world, &box, 0.0F, 1.3F);
    REQUIRE(made != 0);
    const std::uint32_t slot = fbe::scene::geometry_slot(geometry);
    CHECK(fbe::scene::scene().geometries[slot].tree_version == UINT64_MAX);
    // And it's made for what's near, the check that says so.
    REQUIRE(fbe_entity_set_position(mesh, 0.0F, 0.0F, 0.0F, FBE_SPACE_WORLD));
    const std::uint64_t near_one = fbe_geometry_decal(world, &box, 0.0F, 1.3F);
    CHECK(fbe::scene::scene().geometries[slot].tree_version != UINT64_MAX);
    fbe_geometry_release(made);
    fbe_geometry_release(near_one);
    fbe_geometry_release(geometry);
    fbe_world_free(world);
    std::array<std::uint64_t, 4> some{};
    while (fbe_entity_freed(some.data(), some.size()) != 0) {}
}

TEST_CASE("a place among siblings moves nothing", "[scene]") {
    const std::uint64_t world = fbe_world_create();
    const auto pivot = [&](std::uint64_t parent) {
        return fbe_entity_create(world, parent, FBE_ENTITY_PIVOT);
    };
    const std::uint64_t parent = pivot(0);
    const std::array<std::uint64_t, 3> children{ pivot(parent), pivot(parent), pivot(parent) };
    const std::uint64_t under = pivot(children[2]);
    fbe::scene::entities_t& entities = fbe::scene::scene().entities;
    const auto slot = [](std::uint64_t entity) { return fbe::scene::entity_slot(entity); };
    for (const std::uint64_t each : { children[0], children[1], children[2], under }) {
        fbe::scene::update_world(slot(each));
        REQUIRE_FALSE(entities.moved[slot(each)]);
    }
    REQUIRE(fbe_entity_set_sibling_index(children[2], 0));
    CHECK(fbe_entity_child(parent, 0) == children[2]);
    CHECK(fbe_entity_child(parent, 1) == children[0]);
    CHECK(fbe_entity_child(parent, 2) == children[1]);
    for (const std::uint64_t each : { children[0], children[1], children[2], under }) {
        CHECK_FALSE(entities.moved[slot(each)]);
    }
    REQUIRE(fbe_entity_set_sibling_index(children[2], 2));
    CHECK(fbe_entity_child(parent, 2) == children[2]);
    // Where it is already, nothing, and outside what's there, it says so.
    REQUIRE(fbe_entity_set_sibling_index(children[2], 2));
    CHECK(fbe_entity_child(parent, 2) == children[2]);
    CHECK_FALSE(fbe_entity_set_sibling_index(children[2], 3));
    CHECK_FALSE(fbe_entity_set_sibling_index(children[2], -1));
    CHECK(fbe_entity_child(parent, 2) == children[2]);
    // At the top of its World, among its roots.
    const std::uint64_t second = pivot(0);
    REQUIRE(fbe_entity_set_sibling_index(second, 0));
    std::array<std::uint64_t, 2> roots{};
    REQUIRE(fbe_world_roots(world, roots.data(), 2) == 2);
    CHECK(roots[0] == second);
    CHECK(roots[1] == parent);
    free_world(world);
    CHECK_FALSE(fbe_entity_set_sibling_index(second, 0));
}
