// How a World's moves are run, by the scene's insides: here or on the job system's workers, they
// come out the same; and what a long sweep leaves in a thread's scratch.

#include "fbengine.h"
#include "scene/scene.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <utility>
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

namespace {

/// A world of movers and a level they slide on, its moves run here, freed at its end.
struct level_t {
    level_t() {
        fbe_world_set_collision(world, mover_group, level_group, FBE_RESPONSE_SLIDE);
    }
    level_t(const level_t&) = delete;
    level_t& operator=(const level_t&) = delete;
    level_t(level_t&&) = delete;
    level_t& operator=(level_t&&) = delete;
    ~level_t() {
        free_world(world);
    }

    const path_t path{ fbe::scene::move_path_t::HERE };
    const std::uint64_t world = fbe_world_create();

    /// A flat piece `across` wide, `split` squares to a side, its middle at `x`, `y`, `z`, turned
    /// `turn` about -Z, so a quarter turn faces it +X.
    [[nodiscard]] std::uint64_t flat(int split, float x, float y, float z, float turn = 0.0F,
                                     float across = 4.0F) const {
        const std::uint64_t made = fbe_entity_create(world, 0, FBE_ENTITY_MESH);
        const std::uint64_t plane = fbe_geometry_plane(split);
        fbe_mesh_set_geometry(made, plane);
        fbe_geometry_release(plane);
        fbe_entity_set_collision_group(made, level_group);
        fbe_entity_set_scale(made, across * 0.5F, 1.0F, across * 0.5F, FBE_SPACE_LOCAL);
        fbe_entity_set_rotation(made, 0.0F, 0.0F, -std::sin(turn * 0.5F), std::cos(turn * 0.5F),
                                FBE_SPACE_WORLD);
        fbe_entity_set_position(made, x, y, z, FBE_SPACE_WORLD);
        return made;
    }

    /// A block a meter to a side, its middle at `x`, `y`, `z`.
    [[nodiscard]] std::uint64_t block(float x, float y, float z) const {
        const std::uint64_t made = fbe_entity_create(world, 0, FBE_ENTITY_MESH);
        const std::uint64_t cube = fbe_geometry_cube();
        fbe_mesh_set_geometry(made, cube);
        fbe_geometry_release(cube);
        fbe_entity_set_collision_group(made, level_group);
        fbe_entity_set_scale(made, 0.5F, 0.5F, 0.5F, FBE_SPACE_LOCAL);
        fbe_entity_set_position(made, x, y, z, FBE_SPACE_WORLD);
        return made;
    }

    [[nodiscard]] std::uint64_t body() const {
        const std::uint64_t made = fbe_entity_create(world, 0, FBE_ENTITY_PIVOT);
        fbe_entity_set_collision_group(made, mover_group);
        fbe_entity_set_collision_radius(made, 0.3F, 0.3F);
        return made;
    }

    /// Put at a place and collided there, as a script that holds someone does each tick.
    void hold(std::uint64_t body, float x, float y, float z) const {
        fbe_entity_set_position(body, x, y, z, FBE_SPACE_WORLD);
        fbe_entity_reset_collisions(body);
        fbe_world_collide(world);
    }

    /// Moved by `by` from a place, wherever it was: a collide with nothing to slide on takes that
    /// for its start as it is.
    void move(std::uint64_t body, fbe_vec3_t from, fbe_vec3_t by) const {
        constexpr std::int32_t nothing_group = 3;
        fbe_world_set_collision(world, mover_group, nothing_group, FBE_RESPONSE_SLIDE);
        fbe_world_set_collision(world, mover_group, level_group, FBE_RESPONSE_NONE);
        hold(body, from.x, from.y, from.z);
        fbe_world_set_collision(world, mover_group, level_group, FBE_RESPONSE_SLIDE);
        fbe_entity_translate(body, by.x, by.y, by.z, FBE_SPACE_WORLD);
        fbe_world_collide(world);
    }
};

fbe_vec3_t place_of(std::uint64_t entity) {
    fbe_vec3_t at{};
    fbe_entity_position(entity, FBE_SPACE_WORLD, &at);
    return at;
}

constexpr float quarter = 1.5707963F;

} // namespace

// A body held in a floor and a wall is pushed out of both each tick, going by the push it had
// before while nothing's changed that the push could have touched, further than its move alone.
TEST_CASE("a body held in two surfaces is worked out once, till something its push nears changes",
          "[scene]") {
    const level_t level;
    static_cast<void>(level.flat(1, 0.0F, 0.0F, 0.0F));
    static_cast<void>(level.flat(1, 0.0F, 0.0F, 0.0F, quarter));
    const std::uint64_t block = level.block(3.0F, 0.0F, 0.0F);
    const std::uint64_t body = level.body();
    const auto hold = [&] {
        level.hold(body, 0.15F, 0.15F, 0.0F);
        return fbe::scene::moves_worked_out();
    };
    CHECK(hold() == 1);
    CHECK(fbe::scene::moves_begun_in_two() == 1);
    const fbe_vec3_t free = place_of(body);
    CHECK(free.x > 0.3F);
    CHECK(free.y > 0.3F);
    for (int tick = 0; tick < 4; ++tick) {
        CHECK(hold() == 0);
        CHECK(place_of(body).x == free.x);
        CHECK(place_of(body).y == free.y);
    }
    // Further off than any push of it goes, then where it's pushed to: past what a body standing
    // there gathers, 0.302 from its middle, but not past what it's pushed through.
    fbe_entity_set_position(block, 2.5F, 0.0F, 0.0F, FBE_SPACE_WORLD);
    CHECK(hold() == 0);
    fbe_entity_set_position(block, 1.03F, 0.0F, 0.0F, FBE_SPACE_WORLD);
    CHECK(hold() == 1);
    const fbe_vec3_t squeezed = place_of(body);
    CHECK(squeezed.x < free.x - 0.01F);
    CHECK(hold() == 0);
    CHECK(place_of(body).x == squeezed.x);
    // And gone again.
    fbe_entity_free(block);
    CHECK(hold() == 1);
    CHECK(place_of(body).x == free.x);
}

// A game can collide twice a tick, so a body a script holds has two moves that take turns: put
// back and gone to the held place from where it was pushed, and standing there. Each is worked out
// once, and kept through the other's turn.
TEST_CASE("a body's two moves that take turns are each worked out once, till what's near changes",
          "[scene]") {
    const level_t level;
    static_cast<void>(level.flat(1, 0.0F, 0.0F, 0.0F));
    static_cast<void>(level.flat(1, 0.0F, 0.0F, 0.0F, quarter));
    const std::uint64_t block = level.block(3.0F, 0.0F, 0.0F);
    const std::uint64_t body = level.body();
    fbe_world_set_collision(level.world, mover_group, mover_group, FBE_RESPONSE_SLIDE);
    // To the held place from where it is, and put there.
    const auto gone = [&] {
        fbe_entity_set_position(body, 0.15F, 0.15F, 0.0F, FBE_SPACE_WORLD);
        fbe_world_collide(level.world);
        return fbe::scene::moves_worked_out();
    };
    const auto put = [&] {
        level.hold(body, 0.15F, 0.15F, 0.0F);
        return fbe::scene::moves_worked_out();
    };
    const auto settled = [&] {
        for (int tick = 0; tick < 3; ++tick) {
            static_cast<void>(put());
            static_cast<void>(gone());
        }
        CHECK(put() == 0);
        const fbe_vec3_t at = place_of(body);
        CHECK(gone() == 0);
        return at;
    };
    CHECK(put() == 1);
    CHECK(gone() == 1);
    for (int tick = 0; tick < 4; ++tick) {
        CHECK(put() == 0);
        CHECK(gone() == 0);
    }
    const fbe_vec3_t free = settled();
    const auto block_at = [&](float x) {
        fbe_entity_set_position(block, x, 0.0F, 0.0F, FBE_SPACE_WORLD);
    };
    SECTION("something moved into it on the other's turn") {
        CHECK(put() == 0);
        block_at(1.03F);
        static_cast<void>(gone());
        CHECK(put() == 1);
        CHECK(place_of(body).x < free.x - 0.01F);
    }
    SECTION("something that comes on the other's turn and goes before its own") {
        CHECK(put() == 0);
        block_at(1.03F);
        static_cast<void>(gone());
        block_at(3.0F);
        CHECK(put() == 1);
        CHECK(place_of(body).x == free.x);
    }
    SECTION("something made on the other's turn, and freed") {
        CHECK(put() == 0);
        const std::uint64_t more = level.block(1.03F, 0.0F, 0.0F);
        static_cast<void>(gone());
        SECTION("after it") {
            CHECK(put() == 1);
            CHECK(place_of(body).x < free.x - 0.01F);
        }
        fbe_entity_free(more);
        CHECK(put() == 1);
        CHECK(place_of(body).x == free.x);
    }
    SECTION("something near gone on the other's turn, and back") {
        block_at(1.03F);
        const fbe_vec3_t squeezed = settled();
        CHECK(squeezed.x < free.x - 0.01F);
        CHECK(put() == 0);
        block_at(3.0F);
        static_cast<void>(gone());
        block_at(1.03F);
        CHECK(put() == 1);
        CHECK(place_of(body).x == squeezed.x);
    }
    SECTION("the rules on the other's turn, and back") {
        CHECK(put() == 0);
        fbe_world_set_collision(level.world, mover_group, level_group, FBE_RESPONSE_STOP);
        CHECK(gone() == 1);
        fbe_world_set_collision(level.world, mover_group, level_group, FBE_RESPONSE_SLIDE);
        CHECK(put() == 1);
        CHECK(place_of(body).x == free.x);
    }
    SECTION("the skin on the other's turn, and back") {
        const float skin = fbe_world_collision_skin(level.world);
        CHECK(put() == 0);
        fbe_world_set_collision_skin(level.world, skin * 2.0F);
        CHECK(gone() == 1);
        fbe_world_set_collision_skin(level.world, skin);
        CHECK(put() == 1);
    }
    SECTION("a collide it wasn't in") {
        CHECK(put() == 0);
        fbe_entity_set_hidden(body, true);
        block_at(1.03F);
        fbe_world_collide(level.world);
        fbe_entity_set_hidden(body, false);
        CHECK(put() == 1);
        CHECK(place_of(body).x < free.x - 0.01F);
    }
    SECTION("its radius on the other's turn, and back") {
        CHECK(put() == 0);
        fbe_entity_set_collision_radius(body, 0.25F, 0.25F);
        CHECK(gone() == 1);
        fbe_entity_set_collision_radius(body, 0.3F, 0.3F);
        CHECK(put() == 0);
        CHECK(place_of(body).x == free.x);
    }
    SECTION("only something further off") {
        CHECK(put() == 0);
        block_at(2.5F);
        CHECK(gone() == 0);
        block_at(3.0F);
        CHECK(put() == 0);
    }
}

// Held in corners at random depths, as things drift about them: each is where it would be had
// every move been worked out.
TEST_CASE("bodies held in two surfaces are kept where they'd be worked out to be", "[scene]") {
    const auto run = [](bool keeping, bool twice, bool among) {
        fbe::scene::set_collide_keeping(keeping);
        const level_t level;
        if (among) {
            fbe_world_set_collision(level.world, mover_group, mover_group, FBE_RESPONSE_SLIDE);
        }
        std::minstd_rand random(3); // NOLINT(bugprone-random-generator-seed)
        const auto between = [&random](float low, float high) {
            return low + ((high - low) * static_cast<float>(random() % 10000) / 10000.0F);
        };
        static_cast<void>(level.flat(40, 0.0F, 0.0F, 0.0F));
        static_cast<void>(level.flat(40, 0.0F, 0.0F, 0.0F, quarter));
        std::vector<std::uint64_t> bodies;
        std::vector<fbe_vec3_t> held;
        std::vector<std::uint64_t> blocks;
        for (int i = 0; i < 24; ++i) {
            bodies.push_back(level.body());
            fbe_entity_set_step_height(bodies.back(), i % 2 == 0 ? 0.0F : 0.3F);
            held.push_back({
                .x = between(0.02F, 0.31F),
                .y = between(0.02F, 0.31F),
                .z = (static_cast<float>(i) * 0.15F) - 1.8F,
            });
            blocks.push_back(
                level.block(between(0.7F, 1.6F), between(-0.6F, 1.6F), between(-1.9F, 1.9F)));
        }
        std::vector<std::uint32_t> bits;
        std::size_t worked = 0;
        const auto drift = [&](std::size_t which) {
            fbe_entity_translate(blocks[which % blocks.size()], between(-0.2F, 0.2F),
                                 between(-0.2F, 0.2F), between(-0.2F, 0.2F), FBE_SPACE_WORLD);
        };
        const auto collide = [&](bool put) {
            for (std::size_t i = 0; i < bodies.size(); ++i) {
                fbe_entity_set_position(bodies[i], held[i].x, held[i].y, held[i].z,
                                        FBE_SPACE_WORLD);
                if (put) {
                    fbe_entity_reset_collisions(bodies[i]);
                }
            }
            fbe_world_collide(level.world);
            worked += fbe::scene::moves_worked_out();
            for (const std::uint64_t body : bodies) {
                const fbe_vec3_t at = place_of(body);
                bits.push_back(std::bit_cast<std::uint32_t>(at.x));
                bits.push_back(std::bit_cast<std::uint32_t>(at.y));
                bits.push_back(std::bit_cast<std::uint32_t>(at.z));
                std::array<fbe_collision_t, 8> touched{};
                const std::int32_t count =
                    fbe_entity_collisions(body, touched.data(), touched.size());
                bits.push_back(static_cast<std::uint32_t>(count));
                for (std::int32_t i = 0; i < std::min(count, 8); ++i) {
                    const fbe_collision_t& touch = touched[static_cast<std::size_t>(i)];
                    bits.push_back(std::bit_cast<std::uint32_t>(touch.point.x));
                    bits.push_back(std::bit_cast<std::uint32_t>(touch.normal.y));
                }
            }
        };
        for (std::size_t tick = 0; tick < 160; ++tick) {
            if (tick % 8 == 0) {
                drift(tick / 8);
            }
            // One that's there on one turn and not the other, for a while.
            const bool comes = twice && tick % 32 < 3;
            const std::uint64_t block = blocks[(tick / 32) % blocks.size()];
            if (comes) {
                fbe_entity_translate(block, 0.0F, 0.0F, 0.6F, FBE_SPACE_WORLD);
            }
            collide(true);
            if (comes) {
                fbe_entity_translate(block, 0.0F, 0.0F, -0.6F, FBE_SPACE_WORLD);
            }
            if (twice) {
                if (tick % 8 == 4) {
                    drift(tick / 8);
                }
                collide(false);
            }
        }
        fbe::scene::set_collide_keeping(true);
        return std::pair(bits, worked);
    };
    for (const bool twice : { false, true }) {
        for (const bool among : { false, true }) {
            CAPTURE(twice, among);
            const auto kept = run(true, twice, among);
            const auto worked = run(false, twice, among);
            CHECK(kept.first == worked.first);
            // Not for want of keeping any: but bodies that collide twice a tick, pushed out and
            // put back, are each a change to those beside them each time.
            if (!twice || !among) {
                CHECK(kept.second < worked.second / 2);
            }
        }
    }
}

// One flat floor's triangles are one surface, however small they are; what's in the floor and a
// wall, or in a corner of three, is in more than one, however small theirs are.
TEST_CASE("a flat floor is one surface however it's split, and a floor and a wall are two",
          "[scene]") {
    // How many squares to a side, and how wide: a centimeter to a square at the finest.
    constexpr std::array<std::pair<int, float>, 5> floors{
        { { 1, 4.0F }, { 7, 4.0F }, { 40, 4.0F }, { 100, 4.0F }, { 100, 1.0F } },
    };
    for (const auto& [split, across] : floors) {
        for (const float far : { 0.0F, 100.0F }) {
            for (const float tilt : { 0.0F, 0.1F }) {
                CAPTURE(split, across, far, tilt);
                const level_t level;
                const std::uint64_t body = level.body();
                // How many of the body's moves were found to begin in two: put so far along the
                // floor and up from it and going down, or standing.
                const auto begun = [&](float along, float up, float z, float down) {
                    const float up_x = std::sin(tilt);
                    const float up_y = std::cos(tilt);
                    level.move(body,
                               {
                                   .x = far + (along * up_y) + (up * up_x),
                                   .y = (up * up_y) - (along * up_x),
                                   .z = far + z,
                               },
                               { .x = -down * up_x, .y = -down * up_y, .z = 0.0F });
                    CHECK(fbe::scene::moves_worked_out() == 1);
                    return fbe::scene::moves_begun_in_two();
                };
                static_cast<void>(level.flat(split, far, 0.0F, far, tilt, across));
                for (int i = 0; i < 12; ++i) {
                    const auto step = static_cast<float>(i);
                    CAPTURE(i);
                    const float in = 0.295F - (step * 0.01F);
                    CHECK(begun(0.31F + (step * 0.0137F), in, step * 0.0091F, 0.0F) == 0);
                    // Its middle past the floor's edge, over nothing.
                    CHECK(begun((across * 0.5F) + (step * 0.005F), in, step * 0.0091F, 0.01F) == 0);
                }
                const std::uint64_t wall =
                    level.flat(split, far, 0.0F, far, tilt + quarter, across);
                CHECK(begun(0.295F, 0.295F, 0.013F, 0.0F) == 1);
                CHECK(begun(0.2F, 0.25F, 0.3F, 0.0F) == 1);
                // In a third, facing up its Z, with both, and then with the floor.
                const std::uint64_t third = level.flat(split, far, 0.0F, far, tilt, across);
                fbe_entity_turn(third, std::sin(quarter * 0.5F), 0.0F, 0.0F,
                                std::cos(quarter * 0.5F), FBE_SPACE_LOCAL);
                CHECK(begun(0.295F, 0.295F, 0.295F, 0.0F) == 1);
                fbe_entity_free(wall);
                CHECK(begun(0.41F, 0.295F, 0.295F, 0.0F) == 1);
                fbe_entity_free(third);
                CHECK(begun(0.41F, 0.295F, 0.295F, 0.0F) == 0);
            }
        }
    }
}

// The body sinks between two slabs of one height, held by the edge of each: those are two, though
// they're in one plane, as nothing of the one reaches the other.
TEST_CASE("two slabs with a gap between are two surfaces to what's in the gap", "[scene]") {
    for (const int split : { 1, 40 }) {
        const level_t level;
        static_cast<void>(level.flat(split, -2.2F, 0.0F, 0.0F));
        static_cast<void>(level.flat(split, 2.2F, 0.0F, 0.0F));
        const std::uint64_t body = level.body();
        CAPTURE(split);
        // Going down, as standing it's in the face of neither.
        level.move(body, { .x = 0.0F, .y = 0.2F, .z = 0.013F },
                   { .x = 0.0F, .y = -0.02F, .z = 0.0F });
        CHECK(fbe::scene::moves_begun_in_two() == 1);
        // Over the one, it's only in that.
        level.hold(body, 0.5F, 0.25F, 0.013F);
        CHECK(fbe::scene::moves_begun_in_two() == 0);
    }
}

// What a move gathers is most of what it costs on a floor of small triangles: a body a little in
// that alone gathers what one resting on it does, and one a little in a wall too not much more.
TEST_CASE("a body a little in a floor of small triangles gathers about what one resting on it does",
          "[scene]") {
    const level_t level;
    static_cast<void>(level.flat(100, 0.0F, 0.0F, 0.0F));
    static_cast<void>(level.flat(1, 0.0F, 0.0F, 0.0F, quarter));
    const std::uint64_t body = level.body();
    const auto gathered = [&](float x, float y, float going) {
        level.move(body, { .x = x, .y = y, .z = 0.0F },
                   { .x = going, .y = going * -0.3F, .z = going });
        CHECK(fbe::scene::moves_worked_out() == 1);
        return fbe::scene::triangles_gathered();
    };
    const std::size_t resting = gathered(0.5F, 0.301F, 0.0F);
    CHECK(gathered(0.5F, 0.295F, 0.0F) == resting);
    CHECK(gathered(0.295F, 0.295F, 0.0F) <= (resting * 5) / 2);
    // And walking, which is worked out every tick.
    const std::size_t walking = gathered(0.5F, 0.301F, 0.03F);
    CHECK(gathered(0.5F, 0.295F, 0.03F) == walking);
    CHECK(gathered(0.295F, 0.295F, 0.03F) <= (walking * 5) / 2);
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
