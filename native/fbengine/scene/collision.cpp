// Collisions: moving entities swept as ellipsoids against meshes' triangles, boxes, and
// ellipsoids, with stop and slide responses and stepping up, by collision groups.
//
// Each move is worked out in the mover's own space, where its ellipsoid is a sphere: y scaled by
// its horizontal radius over its vertical. The targets are snapshot first, so every move reads
// the same targets and writes only its own result, and the moves run side by side on the job
// system's workers.

#include "core/engine.hpp"
#include "fbengine.h"
#include "jobs/jobs.hpp"
#include "scene/math.hpp"
#include "scene/scene.hpp"
#include "scene/sweep.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

namespace fbe::scene {

namespace {

constexpr float tiny = 1e-6F;
/// A ground plane's shape, and a terrain's, as targets have them.
constexpr std::int32_t plane_shape = -1;
constexpr std::int32_t terrain_shape = -2;
constexpr std::int32_t most_iterations = 64;
constexpr float most_skin = 0.1F;

/// What a mover can touch, by the snapshot: where it is and what shape it's touched as.
struct target_t {
    std::uint32_t entity = none;
    std::int32_t group = 0;
    std::int32_t shape = FBE_COLLISION_ELLIPSOID;
    mat4_t matrix;
    /// Its matrix's inverse, worked out once for every move, and whether there's one.
    mat4_t into;
    bool invertible = false;
    bool mirrored = false;
    vec3_t min;
    vec3_t max;
    vec3_t center;
    float horizontal = 1.0F;
    float vertical = 1.0F;
    std::uint32_t geometry = none;
};

/// A mover's move, as the snapshot has it.
struct mover_t {
    std::uint32_t entity = none;
    std::int32_t group = 0;
    vec3_t from;
    vec3_t to;
    float horizontal = 1.0F;
    float vertical = 1.0F;
    float step = 0.0F;
    /// The least a normal faces up, its y in the world, on ground: its max slope's cosine.
    float ground = 0.70710678F;
    /// How many parents it has.
    std::uint32_t depth = 0;
};

std::uint32_t depth_of(std::uint32_t entity) {
    const entities_t& entities = scene().entities;
    std::uint32_t depth = 0;
    for (std::uint32_t at = entities.parent[entity]; at != none; at = entities.parent[at]) {
        ++depth;
    }
    return depth;
}

/// Where a move ended, and what it touched, with the targets' entities.
struct result_t {
    vec3_t end;
    std::vector<contact_t> contacts;
    std::vector<std::uint32_t> touched;
    /// The box it gathered what's in: past it, nothing it came of.
    vec3_t low;
    vec3_t high;
    /// Whether it began in two surfaces at once, and how many triangles it gathered, each time it
    /// did.
    bool began_in_two = false;
    std::size_t gathered = 0;
};

bool same(vec3_t a, vec3_t b) {
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

/// What every move reads: the world's rules and targets.
struct snapshot_t {
    const world_t* world = nullptr;
    std::span<const target_t> targets;
};

/// What a target was built from at a collide, and what it was, by its entity's slot, so the next
/// collide of its World builds it again only if one of those changed: the entity, its kind,
/// matrix, collider, where it's touched, and its geometry or terrain and their version.
struct kept_target_t {
    std::uint64_t world = 0;
    std::uint64_t call = 0;
    std::uint64_t made = 0;
    std::int32_t kind = 0;
    mat4_t matrix;
    std::int32_t group = 0;
    std::int32_t shape = 0;
    float horizontal = 0.0F;
    float vertical = 0.0F;
    vec3_t box_min;
    vec3_t box_max;
    vec3_t center;
    std::uint64_t shaped_by = 0;
    std::uint64_t version = 0;
    /// The collide it was last built at.
    std::uint64_t built = 0;
    target_t target;
};

/// A move a mover made: how it went, where it ended and what it touched, and the collide it was
/// last gone by at.
struct kept_move_t {
    bool made = false;
    std::uint64_t call = 0;
    mover_t mover;
    result_t result;
};

/// A mover's last two moves, by its entity's slot, and the collide it was last in. Two, as a game
/// that collides twice a tick has a body it holds make two that take turns.
struct kept_moves_t {
    std::uint64_t world = 0;
    std::uint64_t call = 0;
    std::uint64_t made = 0;
    std::array<kept_move_t, 2> moves;
    /// Which it made last.
    std::size_t last = 0;

    [[nodiscard]] const result_t& result() const {
        return moves[last].result;
    }
};

/// The box of a target that changed, came, or went, where it was or where it is.
struct change_t {
    std::uint32_t entity = 0;
    std::int32_t group = 0;
    vec3_t min;
    vec3_t max;
    /// The furthest along X any up to it in order reaches, once they're in order.
    float furthest = 0.0F;
};

/// What changed at a collide, put in order along X once enough moves have asked after it that
/// looking at only those near each is worth it.
struct changes_t {
    std::vector<change_t> boxes;
    std::size_t asked = 0;
};

/// What a World's last collide had: its targets in the order moves read them, each's place there
/// by its entity's slot, and the rules its moves went by, so the next can tell what changed.
struct world_kept_t {
    std::uint64_t world = 0;
    std::uint64_t call = 0;
    std::vector<target_t> targets;
    std::vector<std::uint32_t> order;
    std::vector<std::pair<std::uint32_t, std::int32_t>> collisions;
    std::int32_t iterations = 0;
    float skin = 0.0F;
    /// What had changed at it, and whether it went by the rules of the one before: a move from
    /// that one is as good now only by both.
    changes_t changed;
    bool as_before = false;
};

/// What collides keep, by World and entity slot. Never freed, as the scratches aren't; only the
/// main thread has it, but for the moves' results, each written by its own move.
struct kept_t {
    std::vector<world_kept_t> worlds;
    std::vector<kept_target_t> targets;
    std::vector<kept_moves_t> moves;
};

kept_t& kept() {
    static kept_t& made = *new kept_t();
    return made;
}

/// Whether a mover that would move as its last move did goes by that move again, not working it
/// out, when nothing it could touch changed; and how many moves the last collide worked out and
/// targets it built again.
bool keeping_moves = true;
std::size_t moves_worked = 0;
std::size_t targets_built = 0;
std::size_t gathered_by_moves = 0;
std::size_t begun_in_two = 0;

std::uint32_t pair_of(std::int32_t source, std::int32_t target) {
    return (static_cast<std::uint32_t>(source) << 16U) | static_cast<std::uint32_t>(target);
}

std::int32_t response_of(const world_t& world, std::int32_t source, std::int32_t target) {
    const std::uint32_t pair = pair_of(source, target);
    const auto found = std::ranges::find_if(
        world.collisions, [pair](const auto& rule) { return rule.first == pair; });
    return found != world.collisions.end() ? found->second : FBE_RESPONSE_NONE;
}

bool valid_group(std::int32_t group) {
    if (group < 0 || group >= FBE_COLLISION_GROUPS) {
        return fail(
            std::format("a collision group is 0 to {}, not {}", FBE_COLLISION_GROUPS - 1, group));
    }
    return true;
}

vec3_t least(vec3_t a, vec3_t b) {
    return { std::fmin(a.x, b.x), std::fmin(a.y, b.y), std::fmin(a.z, b.z) };
}

vec3_t greatest(vec3_t a, vec3_t b) {
    return { std::fmax(a.x, b.x), std::fmax(a.y, b.y), std::fmax(a.z, b.z) };
}

/// What a mover can touch in its move, in its sphere space.
struct nearby_t {
    std::vector<triangle_t> triangles;
    std::vector<ellipsoid_t> ellipsoids;
    /// What finding them uses, kept with them so a move's gather doesn't allocate again.
    std::vector<std::uint32_t> indices;
    std::vector<std::array<vec3_t, 3>> under;
    std::vector<std::uint32_t> stack;
    /// The box they're what's in, in the world.
    vec3_t low;
    vec3_t high;
    /// Whether the move began in two surfaces at once, once that's been looked at.
    bool looked = false;
    bool in_two = false;
    /// How many triangles the move's gathered, each time it did.
    std::size_t gathered = 0;
};

/// The most of anything a thread's scratch keeps past a move, so one long sweep over a big terrain
/// doesn't hold its memory on every worker from then on.
constexpr std::size_t kept_past_a_move = std::size_t{ 1 } << 16U;

/// How moves are run: by what's worth it, or, for tests, one way; and how many the last World's
/// moves ran here.
move_path_t move_path = move_path_t::AS_WORTH;
std::size_t moves_here = 0;

/// What moves keep between them, so gathering doesn't allocate again, the first for those run here
/// and one for each range on the workers, made here before they start. Never freed, since a job
/// reads it, and not thread_local, as jobs.hpp says.
std::vector<nearby_t>& move_scratches() {
    static std::vector<nearby_t>& made = *new std::vector<nearby_t>(1);
    return made;
}

/// Runs `work` for each move and a scratch of its own: here, a look at the clock every few, until
/// more time's gone than waking the job system's workers costs, then the rest on them, a few to a
/// job, waiting for them all. An open field's move takes half a microsecond, a crowded room's two,
/// and a long one over a terrain many, and they can come in any order, so neither how many there
/// are nor how the first went says which is worth it. Each reads the snapshot, the trees, world
/// matrices, and terrains' ranges worked out before it, and the scene's arrays those are found
/// through, which nothing changes while the main thread waits here, and writes only its own result
/// and its scratch, so the moves come out the same whatever runs them in whatever order.
template <typename Work>
void for_each_move(std::size_t count, Work&& work) {
    constexpr std::size_t grain = 16;
    constexpr std::size_t moves_a_look = 4;
    constexpr double waking_seconds = 0.0001;
    std::vector<nearby_t>& scratches = move_scratches();
    std::size_t first = 0;
    if (move_path != move_path_t::WORKERS) {
        const auto started = std::chrono::steady_clock::now();
        while (first < count) {
            work(first, scratches[0]);
            ++first;
            if (move_path == move_path_t::AS_WORTH && first % moves_a_look == 0) {
                const std::chrono::duration<double> taken =
                    std::chrono::steady_clock::now() - started;
                if (taken.count() > waking_seconds) {
                    break;
                }
            }
        }
    }
    moves_here = first;
    const std::size_t rest = count - first;
    if (rest == 0) {
        return;
    }
    jobs_t& engine = jobs();
    const std::size_t most = std::size_t{ 4 } * (static_cast<std::size_t>(engine.workers()) + 1);
    const std::size_t ranges = std::clamp<std::size_t>(rest / grain, 1, most);
    if (scratches.size() < ranges + 1) {
        scratches.resize(ranges + 1);
    }
    engine.wait(engine.run_for(ranges, 1, [&](std::size_t begin, std::size_t end) {
        for (std::size_t range = begin; range < end; ++range) {
            const std::size_t last = first + ((range + 1) * rest / ranges);
            for (std::size_t i = first + (range * rest / ranges); i < last; ++i) {
                work(i, scratches[range + 1]);
            }
        }
    }));
}

template <typename Item>
void keep_some(std::vector<Item>& scratch) {
    if (scratch.capacity() > kept_past_a_move) {
        std::vector<Item>().swap(scratch);
    }
}

/// Adds a world triangle, squashed into sphere space, turning it if its target mirrors.
void add_triangle(nearby_t& nearby, std::array<vec3_t, 3> corners, float squash,
                  std::uint32_t target, bool mirrored, triangle_origin_t origin, bool from_mesh) {
    for (vec3_t& corner : corners) {
        corner.y *= squash;
    }
    triangle_t triangle;
    if (!make_triangle(corners, mirrored, triangle)) {
        return;
    }
    triangle.target = target;
    triangle.origin = origin;
    triangle.from_mesh = from_mesh;
    nearby.triangles.push_back(triangle);
}

/// How far past its move a mover gathers: its radius and twice the skin, for the ground it rests
/// on.
float reach_of(const snapshot_t& snapshot, const mover_t& mover) {
    return length(mover.to - mover.from) + std::fmax(mover.horizontal, mover.vertical) +
           (2.0F * snapshot.world->collision_skin);
}

/// The box a mover gathers what's in, in the world: only a target whose box meets it can touch it.
void window_of(const mover_t& mover, float reach, vec3_t& low, vec3_t& high) {
    const vec3_t lift(0.0F, mover.step, 0.0F);
    low = least(mover.from, mover.to) - vec3_t(reach, reach, reach);
    high = greatest(mover.from, mover.to) + vec3_t(reach, reach, reach) + lift;
}

/// Everything a mover could touch in `nearby`'s box, in `nearby`, what it had cleared.
void gather(const snapshot_t& snapshot, const mover_t& mover, nearby_t& nearby) {
    nearby.triangles.clear();
    nearby.ellipsoids.clear();
    const float squash = mover.horizontal / mover.vertical;
    const vec3_t low = nearby.low;
    const vec3_t high = nearby.high;
    for (std::uint32_t t = 0; t < snapshot.targets.size(); ++t) {
        const target_t& target = snapshot.targets[t];
        // Out of reach first, which most are: it's cheaper than finding the pair's response.
        if (target.max.x < low.x || target.min.x > high.x || target.max.y < low.y ||
            target.min.y > high.y || target.max.z < low.z || target.min.z > high.z ||
            target.entity == mover.entity ||
            response_of(*snapshot.world, mover.group, target.group) == FBE_RESPONSE_NONE) {
            continue;
        }
        if (target.shape == FBE_COLLISION_ELLIPSOID) {
            const vec3_t center(target.center.x, target.center.y * squash, target.center.z);
            nearby.ellipsoids.push_back({
                .center = center,
                .radii = vec3_t(target.horizontal + mover.horizontal,
                                (target.vertical * squash) + mover.horizontal,
                                target.horizontal + mover.horizontal),
                .target = t,
            });
        } else if (target.shape == terrain_shape) {
            // Its squares under the move's box, found in its own space.
            if (!target.invertible) {
                continue;
            }
            const mat4_t& into = target.into;
            vec3_t local_min = transform_point(into, low);
            vec3_t local_max = local_min;
            for (unsigned corner = 1; corner < 8; ++corner) {
                const vec3_t p = transform_point(into, box_corner(low, high, corner));
                local_min = least(local_min, p);
                local_max = greatest(local_max, p);
            }
            nearby.under.clear();
            const terrain_t& terrain = scene().terrains[scene().entities.component[target.entity]];
            terrain_under(terrain, local_min, local_max, nearby.under);
            for (const auto& corners : nearby.under) {
                add_triangle(nearby,
                             {
                                 transform_point(target.matrix, corners[0]),
                                 transform_point(target.matrix, corners[1]),
                                 transform_point(target.matrix, corners[2]),
                             },
                             squash, t, target.mirrored, triangle_origin_t(), false);
            }
        } else if (target.shape == plane_shape) {
            std::array<std::array<vec3_t, 3>, 2> under;
            if (plane_under(target.matrix, low, high, under)) {
                for (const auto& corners : under) {
                    add_triangle(nearby, corners, squash, t, target.mirrored, triangle_origin_t(),
                                 false);
                }
            }
        } else if (target.shape == FBE_COLLISION_BOX) {
            const collider_t& collider = scene().entities.colliders[target.entity];
            for (const auto& corners : box_triangles) {
                const vec3_t a = transform_point(
                    target.matrix, box_corner(collider.box_min, collider.box_max, corners[0]));
                const vec3_t b = transform_point(
                    target.matrix, box_corner(collider.box_min, collider.box_max, corners[1]));
                const vec3_t c = transform_point(
                    target.matrix, box_corner(collider.box_min, collider.box_max, corners[2]));
                add_triangle(nearby, { a, b, c }, squash, t, target.mirrored, triangle_origin_t(),
                             false);
            }
        } else {
            if (!target.invertible) {
                continue;
            }
            const mat4_t& into = target.into;
            // The sweep's box in the mesh's own space, where its tree is.
            vec3_t local_min = transform_point(into, low);
            vec3_t local_max = local_min;
            for (unsigned corner = 1; corner < 8; ++corner) {
                const vec3_t p = transform_point(into, box_corner(low, high, corner));
                local_min = least(local_min, p);
                local_max = greatest(local_max, p);
            }
            // In the order of the mesh's own triangles, which the tree's indices are, not its
            // leaves', so a refitted tree and one built again give the same touches, ties too;
            // targets come in their order.
            const bvh_t& tree = scene().geometries[target.geometry].tree;
            nearby.indices.clear();
            tree.overlapping(local_min, local_max, nearby.stack,
                             [&](std::uint32_t triangle) { nearby.indices.push_back(triangle); });
            std::ranges::sort(nearby.indices);
            for (const std::uint32_t triangle : nearby.indices) {
                const vec3_t* corners = tree.corners(triangle);
                const vec3_t a = transform_point(target.matrix, corners[0]);
                const vec3_t b = transform_point(target.matrix, corners[1]);
                const vec3_t c = transform_point(target.matrix, corners[2]);
                add_triangle(nearby, { a, b, c }, squash, t, target.mirrored, tree.origin(triangle),
                             true);
            }
        }
    }
}

/// A place in the world in a mover's own space, where its ellipsoid is a sphere.
vec3_t into_sphere(const mover_t& mover, vec3_t p) {
    return { p.x, p.y * (mover.horizontal / mover.vertical), p.z };
}

/// Before a sweep from `at` along `v` in sphere space, gathers again if it could touch what's past
/// what's gathered, as only a move that began in two surfaces can, its pushes taking it further
/// than its move. Only as far as the sweep needs and as much again, as a floor of small triangles
/// has many more in a wide box, and a little every way, as a push out of the next is as likely
/// another way. What was gathered is gone after it, so nothing may point there.
void cover(const snapshot_t& snapshot, const mover_t& mover, nearby_t& nearby, vec3_t at,
           vec3_t v) {
    if (!nearby.in_two) {
        return;
    }
    // More than rounding's off by, though there's no skin.
    constexpr float slack = 1e-4F;
    const float stretch = mover.vertical / mover.horizontal;
    const vec3_t to = at + v;
    const float past = mover.horizontal + snapshot.world->collision_skin + slack;
    const vec3_t reach(past, past * stretch, past);
    const vec3_t from_world(at.x, at.y * stretch, at.z);
    const vec3_t to_world(to.x, to.y * stretch, to.z);
    const vec3_t under = greatest(nearby.low - (least(from_world, to_world) - reach), vec3_t());
    const vec3_t over = greatest((greatest(from_world, to_world) + reach) - nearby.high, vec3_t());
    if (same(under, vec3_t()) && same(over, vec3_t())) {
        return;
    }
    const vec3_t most = greatest(under, over);
    const float little = std::fmin(2.0F * std::fmax(most.x, std::fmax(most.y, most.z)),
                                   std::fmin(mover.horizontal, mover.vertical) * 0.1F);
    const vec3_t every_way(little, little, little);
    nearby.low = nearby.low - greatest(under * 2.0F, every_way);
    nearby.high = nearby.high + greatest(over * 2.0F, every_way);
    gather(snapshot, mover, nearby);
    nearby.gathered += nearby.triangles.size();
}

/// Whether a touch, by its normal in sphere space, is on ground the mover climbs: back in the
/// world, within its max slope of up.
bool on_ground(const mover_t& mover, vec3_t normal) {
    const float squash = mover.horizontal / mover.vertical;
    return normalize(vec3_t(normal.x, normal.y * squash, normal.z)).y >= mover.ground;
}

/// The first touch of a sphere of radius `r` going from `c` along `v`, if it touches anything near.
bool first_touch(const nearby_t& nearby, vec3_t c, vec3_t v, float r, hit_t& hit) {
    bool found = false;
    for (const triangle_t& triangle : nearby.triangles) {
        sweep_triangle(c, v, r, triangle, hit, found);
    }
    for (const ellipsoid_t& ellipsoid : nearby.ellipsoids) {
        sweep_ellipsoid(c, v, r, ellipsoid, hit, found);
    }
    return found;
}

/// The point of a triangle nearest `p`.
vec3_t nearest_on(const triangle_t& triangle, vec3_t p) {
    const vec3_t under = p - triangle.normal * dot(triangle.normal, p - triangle.corners[0]);
    if (inside(triangle, under)) {
        return under;
    }
    vec3_t nearest;
    float least = INFINITY;
    for (std::size_t k = 0; k < 3; ++k) {
        const vec3_t start = triangle.corners[k];
        const vec3_t edge = triangle.corners[(k + 1) % 3] - start;
        const vec3_t on =
            start + edge * std::clamp(dot(p - start, edge) / dot(edge, edge), 0.0F, 1.0F);
        if (length(p - on) < least) {
            least = length(p - on);
            nearest = on;
        }
    }
    return nearest;
}

/// What a mover's in, and where it's nearest: a triangle, or an ellipsoid with none.
struct touch_t {
    vec3_t point;
    vec3_t normal;
    float distance = 0.0F;
    const triangle_t* triangle = nullptr;
};

/// How far apart touches are to be two places, and how far off a plane what's on it can be.
constexpr float one_place = 1e-4F;

/// Whether two touches are of triangles in one plane, by where they're touched.
bool one_plane(const touch_t& a, const touch_t& b) {
    constexpr float level = 1.0F - 1e-5F;
    return a.triangle != nullptr && b.triangle != nullptr &&
           dot(a.triangle->normal, b.triangle->normal) > level &&
           std::fabs(dot(b.point - a.point, a.triangle->normal)) < one_place;
}

/// Drops the touches of a flat piece's triangles at their sides, where the piece goes on nearer the
/// mover in another: the piece is touched there. That one's nearer by its length at most, so from
/// each only those that little nearer are looked at, not all of them.
void drop_sides(std::vector<touch_t>& touches) {
    std::ranges::stable_sort(touches, {}, &touch_t::distance);
    float longest = 0.0F;
    for (const touch_t& touch : touches) {
        const auto& c = touch.triangle->corners;
        longest =
            std::max({ longest, length(c[1] - c[0]), length(c[2] - c[1]), length(c[0] - c[2]) });
    }
    std::vector<touch_t> kept;
    for (std::size_t i = 0; i < touches.size(); ++i) {
        const touch_t& touch = touches[i];
        const float least_near = touch.distance - longest - one_place;
        bool goes_on = false;
        for (std::size_t k = i; k > 0 && !goes_on && touches[k - 1].distance >= least_near; --k) {
            const touch_t& nearer = touches[k - 1];
            goes_on = nearer.distance < touch.distance && one_plane(nearer, touch) &&
                      length(nearest_on(*nearer.triangle, touch.point) - touch.point) < one_place;
        }
        if (!goes_on) {
            kept.push_back(touch);
        }
    }
    touches = std::move(kept);
}

/// Whether a mover at `at` is in two surfaces at once, by more than rounding. A face and the next
/// one round an edge are one: the nearest point of the second is on the first's plane. So is a
/// flat piece, however many triangles it's of.
bool in_two(const nearby_t& nearby, vec3_t at, float r) {
    std::vector<touch_t> touches;
    // Those right under the mover's middle, one for each plane.
    std::vector<touch_t> under;
    for (const triangle_t& triangle : nearby.triangles) {
        if (dot(triangle.normal, at - triangle.corners[0]) < 0.0F) {
            continue;
        }
        const vec3_t point = nearest_on(triangle, at);
        const float distance = length(at - point);
        if (distance >= r - tiny) {
            continue;
        }
        const touch_t touch{
            .point = point,
            .normal = normalize(at - point),
            .distance = distance,
            .triangle = &triangle,
        };
        touches.push_back(touch);
        const vec3_t foot = at - triangle.normal * dot(triangle.normal, at - triangle.corners[0]);
        if (length(point - foot) < one_place &&
            std::ranges::none_of(
                under, [&touch](const touch_t& other) { return one_plane(other, touch); })) {
            under.push_back(touch);
        }
    }
    // The rest of a plane it's right over is that one, touched further off.
    std::erase_if(touches, [&under](const touch_t& touch) {
        return std::ranges::any_of(under, [&touch](const touch_t& other) {
            return other.triangle != touch.triangle && one_plane(other, touch);
        });
    });
    drop_sides(touches);
    for (const ellipsoid_t& ellipsoid : nearby.ellipsoids) {
        const vec3_t inverse(1.0F / ellipsoid.radii.x, 1.0F / ellipsoid.radii.y,
                             1.0F / ellipsoid.radii.z);
        const vec3_t offset = at - ellipsoid.center;
        const float across = length(offset * inverse);
        if (across < 1.0F && (1.0F - across) * length(offset) > tiny) {
            const vec3_t normal = normalize(offset * inverse * inverse);
            touches.push_back({ .point = at - normal * r, .normal = normal, .distance = r });
        }
    }
    for (std::size_t i = 0; i < touches.size(); ++i) {
        for (std::size_t k = i + 1; k < touches.size(); ++k) {
            const vec3_t between = touches[k].point - touches[i].point;
            if (dot(between, touches[i].normal) > one_place &&
                dot(between, touches[k].normal) < -one_place) {
                return true;
            }
        }
    }
    return false;
}

/// The first touch of a push of a mover that may be in things already: as first_touch, but for what
/// the push takes it no further into. A triangle and an ellipsoid are convex, so a push that
/// begins going no nearer one never gets nearer it later: leaving those out misses nothing.
bool first_touch_past(const nearby_t& nearby, vec3_t c, vec3_t v, float r, hit_t& hit) {
    constexpr float level = 1e-4F;
    const float nearer = -level * length(v);
    bool found = false;
    const auto keep = [&](const hit_t& touch) {
        if (dot(touch.normal, v) < nearer && (!found || touch.time < hit.time)) {
            hit = touch;
            found = true;
        }
    };
    for (const triangle_t& triangle : nearby.triangles) {
        hit_t touch;
        bool touched = false;
        sweep_triangle(c, v, r, triangle, touch, touched);
        if (touched) {
            keep(touch);
        }
    }
    for (const ellipsoid_t& ellipsoid : nearby.ellipsoids) {
        hit_t touch;
        bool touched = false;
        sweep_ellipsoid(c, v, r, ellipsoid, touch, touched);
        if (touched) {
            keep(touch);
        }
    }
    return found;
}

/// What faces a push more than this has the mover squeezed between it and what it's pushed out of.
constexpr float squeezed = -0.5F;

/// Where a mover pushed along `direction`, at most `most`, goes when squeezed: halfway across the
/// gap along it, from what's `behind` it to the plane of what it touched ahead.
vec3_t halfway(vec3_t at, vec3_t direction, float most, float behind, const hit_t& blocking) {
    const float facing = dot(blocking.normal, direction);
    const float ahead = std::fmax(dot(blocking.point - at, blocking.normal) / facing, 0.0F);
    return at + direction * std::clamp((ahead - behind) * 0.5F, -behind, most);
}

/// Where a squeezed mover in more than two goes from `at` toward `to`, its middle through no face:
/// only halfway to the first there is.
vec3_t short_of(const snapshot_t& snapshot, const mover_t& mover, nearby_t& nearby, vec3_t at,
                vec3_t to) {
    cover(snapshot, mover, nearby, at, to - at);
    hit_t hit;
    bool found = false;
    for (const triangle_t& triangle : nearby.triangles) {
        sweep_triangle(at, to - at, 0.0F, triangle, hit, found);
    }
    return found ? at + (to - at) * (hit.time * 0.5F) : to;
}

/// As pushed_out, for a mover that began its move in two surfaces at once: one doesn't stop its
/// push out of the other. The push goes along what's in its way, as far as takes it out, and no
/// further than `most`.
vec3_t freed(const snapshot_t& snapshot, const mover_t& mover, nearby_t& nearby, vec3_t at,
             vec3_t wanted, vec3_t touched, float most) {
    const float r = mover.horizontal;
    // Along others, a push goes at most this much of its way out of what it touched.
    constexpr float least_out = 0.5F;
    float left = length(wanted - at);
    const vec3_t out = (wanted - at) * (1.0F / left);
    vec3_t direction = out;
    float outward = 1.0F;
    vec3_t along;
    for (int turned = 0; turned < 3; ++turned) {
        const float far = std::fmin(left / outward, most);
        const vec3_t going = direction * far;
        cover(snapshot, mover, nearby, at, going);
        hit_t blocking;
        if (!first_touch_past(nearby, at, going, r, blocking)) {
            return at + going;
        }
        if (dot(blocking.normal, direction) <= squeezed) {
            const float behind = std::fmax(dot(at - touched, out), 0.0F) / outward;
            return short_of(snapshot, mover, nearby, at,
                            halfway(at, direction, far, behind, blocking));
        }
        at = at + going * blocking.time;
        most -= far * blocking.time;
        left = left * (1.0F - blocking.time);
        // Along the one it would go further into, or, of two, the crease where they meet.
        direction = out - blocking.normal * dot(out, blocking.normal);
        if (turned > 0) {
            const vec3_t crease = cross(along, blocking.normal);
            direction = crease * dot(crease, out);
        }
        direction = normalize(direction);
        outward = dot(direction, out);
        if (outward < least_out) {
            break;
        }
        along = blocking.normal;
    }
    return at;
}

/// Whether a move began in two surfaces at once, looked at once, when a push first needs it, so
/// it's by what the move alone gathered.
bool began_in_two(const mover_t& mover, nearby_t& nearby) {
    if (!nearby.looked) {
        nearby.looked = true;
        nearby.in_two = in_two(nearby, into_sphere(mover, mover.from), mover.horizontal);
    }
    return nearby.in_two;
}

/// Where a mover at `at`, in what it touched at `touched`, goes pushed out of it to `wanted`:
/// there, unless something else is in the way, when it stops where that is; but between two that
/// face each other, its middle goes halfway across the gap between them along the push, sharing the
/// overlap, so squeezed below its diameter it sits in the gap's middle, never with its middle in
/// either. A move that began in two surfaces at once, as a wall and the floor, is freed of them.
vec3_t pushed_out(const snapshot_t& snapshot, const mover_t& mover, nearby_t& nearby, vec3_t at,
                  vec3_t wanted, vec3_t touched) {
    const float r = mover.horizontal;
    const vec3_t push = wanted - at;
    const float size = length(push);
    if (size <= 0.0F) {
        return wanted;
    }
    cover(snapshot, mover, nearby, at, push);
    hit_t blocking;
    const bool blocked = first_touch(nearby, at, push, r, blocking);
    // A push out of little more than the skin can't go past what its move gathered.
    if ((blocked || size > 3.0F * snapshot.world->collision_skin) && began_in_two(mover, nearby)) {
        const vec3_t started = into_sphere(mover, mover.from);
        const float moved = length(into_sphere(mover, mover.to) - started);
        const float most = std::fmax((2.0F * r) + moved - length(at - started), 0.0F);
        return freed(snapshot, mover, nearby, at, wanted, touched, most);
    }
    if (!blocked) {
        return wanted;
    }
    const vec3_t direction = push * (1.0F / size);
    if (dot(blocking.normal, direction) > squeezed) {
        return at + push * blocking.time;
    }
    return halfway(at, direction, size, length(at - touched), blocking);
}

/// After a move from `from` used up its iterations on its touches, the mover pushed out of every
/// plane it still touches at once, a few rounds of moving out of each in turn, if that leaves it
/// less in them than it is, and swept there as a push is; but back at `from` if it's still further
/// in them than it was there. Out of what's steeper than ground, no higher than `ceiling`.
vec3_t settle(const snapshot_t& snapshot, const mover_t& mover, nearby_t& nearby, vec3_t from,
              vec3_t base, const std::vector<hit_t>& hits, float ceiling) {
    const float r = mover.horizontal;
    const float skin = snapshot.world->collision_skin;
    // Only what it's still at: a plane it slid off, over an edge, isn't one to push out of.
    std::vector<hit_t> touched;
    for (const hit_t& hit : hits) {
        if (length(base - hit.point) <= r + (2.0F * skin) + tiny) {
            touched.push_back(hit);
        }
    }
    const auto deepest = [&](vec3_t at) {
        float most = 0.0F;
        for (const hit_t& hit : touched) {
            most = std::fmax(most, r + skin - dot(at - hit.point, hit.normal));
        }
        return most;
    };
    vec3_t settled = base;
    const float highest = std::fmax(ceiling, base.y);
    for (int round = 0; round < 4; ++round) {
        for (const hit_t& hit : touched) {
            const float apart = dot(settled - hit.point, hit.normal);
            if (apart >= r + skin) {
                continue;
            }
            vec3_t out = hit.normal * (r + skin - apart);
            if (!on_ground(mover, hit.normal)) {
                out.y = std::fmin(out.y, std::fmax(highest - settled.y, 0.0F));
            }
            settled = settled + out;
        }
    }
    vec3_t ended = base;
    if (deepest(settled) < deepest(base)) {
        hit_t blocking;
        const vec3_t push = settled - base;
        cover(snapshot, mover, nearby, base, push);
        ended =
            first_touch(nearby, base, push, r, blocking) ? base + push * blocking.time : settled;
    }
    // Further in than it started, as along a crease into a wedge that narrows ahead, with no way
    // out: it doesn't go.
    return deepest(ended) > deepest(from) + tiny ? from : ended;
}

/// A sweep of a slide, from a place along a way.
struct swept_t {
    vec3_t from;
    vec3_t along;
};

/// Whether a move that began in two surfaces went away from a face's plane within its radius in
/// any of its sweeps, by every face within two radii and its move of what it gathered at first:
/// further than its sweeps needed gathered, as a far wall's plane counts as a near one's does.
bool left_a_plane(const snapshot_t& snapshot, const mover_t& mover, nearby_t& nearby,
                  const std::vector<swept_t>& sweeps) {
    if (sweeps.empty()) {
        return false;
    }
    const float further =
        (2.0F * std::fmax(mover.horizontal, mover.vertical)) + length(mover.to - mover.from);
    vec3_t low;
    vec3_t high;
    window_of(mover, reach_of(snapshot, mover) + further, low, high);
    nearby.low = least(nearby.low, low);
    nearby.high = greatest(nearby.high, high);
    gather(snapshot, mover, nearby);
    nearby.gathered += nearby.triangles.size();
    return std::ranges::any_of(nearby.triangles, [&](const triangle_t& triangle) {
        return std::ranges::any_of(sweeps, [&](const swept_t& sweep) {
            const float distance = dot(triangle.normal, sweep.from - triangle.corners[0]);
            return distance >= 0.0F && distance < mover.horizontal &&
                   dot(triangle.normal, sweep.along) >= tiny;
        });
    });
}

/// A move from `base` along `v` in sphere space, touching and sliding as the rules say, at most
/// `iterations` times, never sliding higher than `ceiling` but up ground; gives where it ended and
/// adds what it touched.
vec3_t slide(const snapshot_t& snapshot, const mover_t& mover, nearby_t& nearby, vec3_t base,
             vec3_t v, float ceiling, std::vector<hit_t>& hits) {
    const float r = mover.horizontal;
    const float skin = snapshot.world->collision_skin;
    const vec3_t from = base;
    const vec3_t original = v;
    vec3_t previous_normal;
    bool has_previous = false;
    const std::size_t first = hits.size();
    // Whether it didn't move, or went away from a face it was in, as one something closed on is.
    const bool still = dot(v, v) < tiny * tiny;
    bool left_a_face = false;
    // Its sweeps once it's known to have begun in two, which left_a_plane goes by.
    std::vector<swept_t> sweeps;
    std::int32_t i = 0;
    for (; i < snapshot.world->collision_iterations; ++i) {
        if (dot(v, v) < tiny * tiny) {
            break;
        }
        cover(snapshot, mover, nearby, base, v);
        if (nearby.in_two) {
            sweeps.push_back({ .from = base, .along = v });
        }
        hit_t hit;
        bool found = false;
        for (const triangle_t& triangle : nearby.triangles) {
            sweep_triangle(base, v, r, triangle, hit, found, &left_a_face);
        }
        for (const ellipsoid_t& ellipsoid : nearby.ellipsoids) {
            sweep_ellipsoid(base, v, r, ellipsoid, hit, found);
        }
        if (!found) {
            base = base + v;
            break;
        }
        hits.push_back(hit);
        const bool ground = on_ground(mover, hit.normal);
        const vec3_t at = base + v * hit.time;
        const vec3_t out = normalize(at - hit.point);
        const vec3_t away = dot(out, out) > 0.0F ? out : hit.normal;
        // What's left of the move, from where it ends up, toward where it was going.
        vec3_t remaining = v * (1.0F - hit.time);
        if (hit.time <= 0.0F) {
            // Touching it from the start, it may be in it, as when it moved into the mover: pushed
            // out skin away only as far as nothing else is, so a mover squeezed between two stays
            // where it is, never pushed into either.
            base =
                pushed_out(snapshot, mover, nearby, at, hit.point + away * (r + skin), hit.point);
        } else {
            // Back the way it came until it's skin away from what it touched, never further back
            // than where this part of the move began: where it's been is clear, while a push off
            // what it touched could go into something it's leaving. What it went back is left to
            // go, along what it touched.
            const float travelled = length(v) * hit.time;
            const vec3_t heading = v * (1.0F / length(v));
            const float closing = -dot(heading, away);
            const float back = closing > tiny ? std::fmin(skin / closing, travelled) : 0.0F;
            base = at - heading * back;
            remaining = remaining + heading * back;
            if (!ground) {
                // Nor does it end higher than its move and step allow.
                base.y = std::fmin(base.y, std::fmax(ceiling, at.y));
            }
        }
        const std::int32_t response =
            response_of(*snapshot.world, mover.group, snapshot.targets[hit.target].group);
        if (response == FBE_RESPONSE_STOP) {
            break;
        }
        vec3_t next = remaining - hit.normal * dot(remaining, hit.normal);
        if (has_previous && dot(next, previous_normal) < 0.0F) {
            // Between two surfaces, along the crease where they meet, or not at all.
            const vec3_t crease = cross(previous_normal, hit.normal);
            const float size = length(crease);
            next = size > tiny ? crease * (dot(next, crease) / (size * size)) : vec3_t();
        }
        if (response == FBE_RESPONSE_SLIDE_HORIZONTAL) {
            const float across =
                std::sqrt((remaining.x * remaining.x) + (remaining.z * remaining.z));
            const float size = length(next);
            if (size > across) {
                next = size > 0.0F ? next * (across / size) : vec3_t();
            }
        }
        // Up ground, a slide raises it as far as the slope goes; up anything steeper, edges and
        // corners too, no higher than its move and its step allow, so a tall mover sliding up an
        // edge isn't thrown up by its slide.
        if (!ground) {
            next.y = std::fmin(next.y, std::fmax(ceiling - base.y, 0.0F));
        }
        if (dot(next, original) <= 0.0F) {
            break;
        }
        v = next;
        previous_normal = hit.normal;
        has_previous = true;
    }
    if (i == snapshot.world->collision_iterations && hits.size() > first) {
        const std::vector<hit_t> touched(hits.begin() + static_cast<std::ptrdiff_t>(first),
                                         hits.end());
        base = settle(snapshot, mover, nearby, from, base, touched, ceiling);
    }
    // Still in a face it moved away from, as when something closed on it from behind as it went
    // the other way: pushed out of the deepest, as from a touch at its start, and, if it started in
    // two at once, of what's deepest then, a few times. Only a mover that didn't move, or left a
    // face it was in, can be.
    constexpr int most_pushes = 4;
    for (int push = 0; (still || left_a_face || !sweeps.empty()) && push < most_pushes; ++push) {
        // Its normal, not the triangle: a push can gather them all again.
        cover(snapshot, mover, nearby, base, vec3_t());
        bool found = false;
        vec3_t facing;
        vec3_t foot;
        float least = r;
        for (const triangle_t& triangle : nearby.triangles) {
            vec3_t under;
            float distance = 0.0F;
            if (in_face(base, r, triangle, under, distance) && distance < least - tiny) {
                found = true;
                facing = triangle.normal;
                foot = under;
                least = distance;
            }
        }
        if (!found || (push > 0 && !began_in_two(mover, nearby))) {
            break;
        }
        if (!still && !left_a_face) {
            left_a_face = left_a_plane(snapshot, mover, nearby, sweeps);
            if (!left_a_face) {
                break;
            }
        }
        vec3_t wanted = foot + facing * (r + skin);
        if (!on_ground(mover, facing)) {
            wanted.y = std::fmin(wanted.y, std::fmax(ceiling, base.y));
        }
        base = pushed_out(snapshot, mover, nearby, base, wanted, foot);
    }
    return base;
}

/// How far a move went across, in X and Z.
float across(vec3_t from, vec3_t to) {
    return std::sqrt(((to.x - from.x) * (to.x - from.x)) + ((to.z - from.z) * (to.z - from.z)));
}

result_t move(const snapshot_t& snapshot, const mover_t& mover, nearby_t& nearby) {
    const float squash = mover.horizontal / mover.vertical;
    const auto into = [squash](vec3_t p) { return vec3_t(p.x, p.y * squash, p.z); };
    const auto out = [squash](vec3_t p) { return vec3_t(p.x, p.y / squash, p.z); };
    window_of(mover, reach_of(snapshot, mover), nearby.low, nearby.high);
    gather(snapshot, mover, nearby);
    nearby.gathered = nearby.triangles.size();
    nearby.looked = false;
    nearby.in_two = false;
    const vec3_t start = into(mover.from);
    const vec3_t wanted = into(mover.to) - start;
    // No slide along what's steeper than ground takes a mover higher than its move rises, and its
    // step height.
    const float step = mover.step * squash;
    const float ceiling = start.y + std::fmax(wanted.y, 0.0F) + step;
    std::vector<hit_t> hits;
    vec3_t end = slide(snapshot, mover, nearby, start, wanted, ceiling, hits);

    // Blocked going across: up the step, across, and back down, if that lands on ground no
    // higher than the step, within its max slope, and gets further.
    if (step > 0.0F && !hits.empty() && across(start, end) + tiny < across(start, start + wanted)) {
        std::vector<hit_t> stepped;
        const vec3_t up =
            slide(snapshot, mover, nearby, start, { 0.0F, step, 0.0F }, ceiling, stepped);
        const vec3_t over =
            slide(snapshot, mover, nearby, up, { wanted.x, 0.0F, wanted.z }, ceiling, stepped);
        const std::size_t before_down = stepped.size();
        const vec3_t down = slide(snapshot, mover, nearby, over,
                                  { 0.0F, -(over.y - start.y) + std::fmin(wanted.y, 0.0F), 0.0F },
                                  ceiling, stepped);
        bool landed = false;
        for (std::size_t i = before_down; i < stepped.size(); ++i) {
            landed = landed || on_ground(mover, stepped[i].normal);
        }
        // Within the skin of the step's height: a step as high as it is stepped onto.
        const float skin = snapshot.world->collision_skin;
        if (landed && down.y <= ceiling + skin + tiny &&
            across(start, down) > across(start, end) + tiny) {
            end = down;
            hits = std::move(stepped);
        }
    }

    // Resting on ground it didn't move into, standing or going along it, it touches that too, at
    // its move's end, within twice the skin of it, so it's on the ground at every collide, not
    // only those it fell in.
    if (std::ranges::none_of(hits,
                             [&mover](const hit_t& hit) { return on_ground(mover, hit.normal); })) {
        const float r = mover.horizontal;
        const float within = (2.0F * snapshot.world->collision_skin) + tiny;
        // As far down as the steepest ground is that near it.
        const float level = std::sqrt(std::fmax(1.0F - (mover.ground * mover.ground), 0.0F));
        const float up = mover.ground / squash;
        const float down = up > 0.0F ? within * std::sqrt((level * level) + (up * up)) / up : r;
        cover(snapshot, mover, nearby, end, { 0.0F, -std::fmin(down, r), 0.0F });
        hit_t under;
        if (first_touch(nearby, end, { 0.0F, -r, 0.0F }, r, under) &&
            on_ground(mover, under.normal) && dot(end - under.point, under.normal) <= r + within) {
            under.time = 1.0F;
            hits.push_back(under);
        }
    }

    keep_some(nearby.triangles);
    keep_some(nearby.ellipsoids);
    keep_some(nearby.indices);
    keep_some(nearby.under);
    keep_some(nearby.stack);
    result_t result;
    result.end = out(end);
    result.low = nearby.low;
    result.high = nearby.high;
    result.began_in_two = nearby.in_two;
    result.gathered = nearby.gathered;
    for (const hit_t& hit : hits) {
        const target_t& target = snapshot.targets[hit.target];
        contact_t contact;
        contact.entity = scene().entities.slots.handle(target.entity);
        contact.point = out(hit.point);
        contact.normal = normalize(vec3_t(hit.normal.x, hit.normal.y * squash, hit.normal.z));
        contact.time = hit.time;
        if (hit.from_mesh) {
            contact.geometry = scene().geometry_slots.handle(target.geometry);
            contact.surface = static_cast<std::int32_t>(hit.origin.surface);
            contact.triangle = static_cast<std::int32_t>(hit.origin.triangle);
        }
        result.contacts.push_back(contact);
        result.touched.push_back(target.entity);
    }
    return result;
}

/// Whether an entity's group moves in its world: a source in a pair that collides.
bool moves(const world_t& world, std::int32_t group) {
    if (group == 0) {
        return false;
    }
    return std::ranges::any_of(world.collisions, [group](const auto& pair) {
        return static_cast<std::int32_t>(pair.first >> 16U) == group &&
               pair.second != FBE_RESPONSE_NONE;
    });
}

/// Whether two boxes meet, as gather has it: one that isn't apart from the other, NaN and all.
bool meet(vec3_t min, vec3_t max, vec3_t low, vec3_t high) {
    const bool apart = max.x < low.x || min.x > high.x || max.y < low.y || min.y > high.y ||
                       max.z < low.z || min.z > high.z;
    return !apart;
}

/// Whether a mover moves as it did at its World's last collide, so it ends as it did then.
bool moves_as(const mover_t& mover, const mover_t& last) {
    return mover.group == last.group && same(mover.from, last.from) && same(mover.to, last.to) &&
           mover.horizontal == last.horizontal && mover.vertical == last.vertical &&
           mover.step == last.step && mover.ground == last.ground;
}

/// Builds an entity's target as its collider and kind say, into `target`, with `shape` worked out
/// already and `center` where an ellipsoid's touched.
void build_target(std::uint32_t entity, std::int32_t shape, std::uint32_t geometry, vec3_t center,
                  target_t& target) {
    scene_t& s = scene();
    const entities_t& entities = s.entities;
    const collider_t& collider = entities.colliders[entity];
    target = target_t();
    target.entity = entity;
    target.group = collider.group;
    target.matrix = entities.world_matrix[entity];
    target.invertible = inverse_affine(target.matrix, target.into);
    target.mirrored = mirrors(target.matrix);
    target.horizontal = collider.horizontal;
    target.vertical = collider.vertical;
    target.shape = shape;
    if (shape == FBE_COLLISION_ELLIPSOID) {
        target.center = center;
        const vec3_t radii(collider.horizontal, collider.vertical, collider.horizontal);
        target.min = target.center - radii;
        target.max = target.center + radii;
    } else if (shape == terrain_shape) {
        vec3_t min;
        vec3_t max;
        terrain_bounds(s.terrains[entities.component[entity]], min, max);
        world_box(entity, min, max, target.min, target.max);
    } else if (shape == plane_shape) {
        // Everywhere: every move's box is over some of it.
        target.min = vec3_t(-INFINITY, -INFINITY, -INFINITY);
        target.max = vec3_t(INFINITY, INFINITY, INFINITY);
    } else if (shape == FBE_COLLISION_BOX) {
        world_box(entity, collider.box_min, collider.box_max, target.min, target.max);
    } else {
        target.geometry = geometry;
        vec3_t min;
        vec3_t max;
        geometry_bounds(geometry, min, max);
        world_box(entity, min, max, target.min, target.max);
        // Built now, since the moves only read it.
        geometry_tree(geometry);
    }
}

/// Whether any mover's group collides with a target's.
bool touched_by_any(const world_t& world, std::int32_t group) {
    return std::ranges::any_of(world.collisions, [group](const auto& rule) {
        return static_cast<std::int32_t>(rule.first & 0xFFFFU) == group &&
               rule.second != FBE_RESPONSE_NONE;
    });
}

/// Puts what changed in order along X, each with how far any up to it reaches. One that's not a
/// number is everywhere, as meet has it.
void put_in_order(std::vector<change_t>& boxes) {
    const auto start = [](const change_t& change) {
        return std::isnan(change.min.x) ? -INFINITY : change.min.x;
    };
    std::ranges::sort(boxes, {}, start);
    float furthest = -INFINITY;
    for (change_t& change : boxes) {
        furthest = std::fmax(furthest, std::isnan(change.max.x) ? INFINITY : change.max.x);
        change.furthest = furthest;
    }
}

/// Whether nothing of what changed is what a mover's move could have come of: what's in the box it
/// gathered, of a group its own collides with, and isn't the mover.
bool untouched(const world_t& world, const kept_move_t& kept, changes_t& changed) {
    constexpr std::size_t worth_order = 16;
    std::vector<change_t>& boxes = changed.boxes;
    if (boxes.empty()) {
        return true;
    }
    if (++changed.asked == worth_order) {
        put_in_order(boxes);
    }
    const vec3_t low = kept.result.low;
    const vec3_t high = kept.result.high;
    auto first = boxes.begin();
    if (changed.asked >= worth_order) {
        first = std::ranges::lower_bound(boxes, low.x, {}, &change_t::furthest);
    }
    for (auto change = first; change != boxes.end(); ++change) {
        if (changed.asked >= worth_order && change->min.x > high.x) {
            break;
        }
        if (meet(change->min, change->max, low, high) && change->entity != kept.mover.entity &&
            response_of(world, kept.mover.group, change->group) != FBE_RESPONSE_NONE) {
            return false;
        }
    }
    return true;
}

/// Moves a World's movers, each from where its last move ended to where it is, as their groups'
/// rules say, against a snapshot of its targets. What a collide works out is kept for the next:
/// each target, built again only when what it's built from changed, and each move, which a mover
/// that moves as it did then or the time before, as one standing still does, goes by again when no
/// target whose box meets what it gathered changed, came, or went since, so a still crowd costs
/// little.
void collide(std::uint32_t world_slot) {
    scene_t& s = scene();
    entities_t& entities = s.entities;
    const world_t& world = s.worlds[world_slot];
    kept_t& keep = kept();
    if (keep.worlds.size() <= world_slot) {
        keep.worlds.resize(std::size_t{ world_slot } + 1);
    }
    if (keep.targets.size() < entities.slots.size()) {
        keep.targets.resize(entities.slots.size());
        keep.moves.resize(entities.slots.size());
    }
    world_kept_t& here = keep.worlds[world_slot];
    const std::uint64_t handle = s.world_slots.handle(world_slot);
    if (here.world != handle) {
        here = world_kept_t();
        here.world = handle;
    }
    const std::uint64_t call = ++here.call;
    // A move goes as its last did only by the rules it went by.
    const bool as_last = keeping_moves && here.collisions == world.collisions &&
                         here.iterations == world.collision_iterations &&
                         here.skin == world.collision_skin;
    here.collisions = world.collisions;
    here.iterations = world.collision_iterations;
    here.skin = world.collision_skin;
    targets_built = 0;

    // The boxes of the targets that changed, came, or went, where they were and are, but for those
    // no rule has touched. What's asked of them is by the same rules as were then.
    changes_t changed;
    const auto change = [&](const target_t& target) {
        if (touched_by_any(world, target.group)) {
            changed.boxes.push_back({
                .entity = target.entity,
                .group = target.group,
                .min = target.min,
                .max = target.max,
            });
        }
    };
    std::vector<std::uint32_t> members;
    bool came = false;
    std::vector<mover_t> movers;
    for (std::uint32_t entity = 0; entity < entities.slots.size(); ++entity) {
        if (!entities.slots.find(entities.slots.handle(entity)) ||
            entities.world[entity] != world_slot) {
            continue;
        }
        collider_t& collider = entities.colliders[entity];
        collider.contacts.clear();
        if (collider.group == 0 || !showing(entity)) {
            continue;
        }
        update_world(entity);
        const vec3_t position = entities.world_matrix[entity].axis(3);
        const bool moving = moves(world, collider.group);
        if (moving) {
            if (!collider.has_previous) {
                collider.previous = position;
                collider.has_previous = true;
            }
            movers.push_back({
                .entity = entity,
                .group = collider.group,
                .from = collider.previous,
                .to = position,
                .horizontal = collider.horizontal,
                .vertical = collider.vertical,
                .step = collider.step_height,
                .ground = std::cos(collider.max_slope),
                .depth = depth_of(entity),
            });
        }

        std::int32_t shape = collider.shape;
        const std::int32_t kind = entities.kind[entity];
        const bool mesh = kind == FBE_ENTITY_MESH;
        const std::uint32_t geometry = mesh ? s.meshes[entities.component[entity]].geometry : none;
        if (kind == FBE_ENTITY_PLANE &&
            (shape == FBE_COLLISION_AUTO || shape == FBE_COLLISION_MESH)) {
            shape = plane_shape;
        } else if (kind == FBE_ENTITY_TERRAIN &&
                   (shape == FBE_COLLISION_AUTO || shape == FBE_COLLISION_MESH)) {
            shape = terrain_shape;
        } else if (shape == FBE_COLLISION_AUTO) {
            shape = mesh && geometry != none ? FBE_COLLISION_MESH : FBE_COLLISION_ELLIPSOID;
        }
        if (shape == FBE_COLLISION_MESH && geometry == none) {
            continue;
        }
        // A mover is touched where its last move ended.
        const vec3_t center = moving ? collider.previous : position;
        std::uint64_t shaped_by = 0;
        std::uint64_t version = 0;
        if (shape == FBE_COLLISION_MESH) {
            shaped_by = s.geometry_slots.handle(geometry);
            version = s.geometries[geometry].version;
        } else if (shape == terrain_shape) {
            version = s.terrains[entities.component[entity]].version;
        }
        const mat4_t& matrix = entities.world_matrix[entity];
        kept_target_t& was = keep.targets[entity];
        const std::uint64_t made = entities.made[entity];
        members.push_back(entity);
        const bool member = was.world == handle && was.call + 1 == call && was.made == made;
        came = came || !member;
        // An ellipsoid's touched by its center and radii alone, so it's only as it was while it
        // stands, however it's turned.
        const bool ellipsoid = shape == FBE_COLLISION_ELLIPSOID;
        if (keeping_moves && member && was.kind == kind &&
            (ellipsoid || was.matrix.m == matrix.m) && was.group == collider.group &&
            was.shape == shape && was.horizontal == collider.horizontal &&
            was.vertical == collider.vertical && same(was.box_min, collider.box_min) &&
            same(was.box_max, collider.box_max) && same(was.center, center) &&
            was.shaped_by == shaped_by && was.version == version) {
            was.call = call;
            continue;
        }
        build_target(entity, shape, geometry, center, was.target);
        was.world = handle;
        was.call = call;
        was.built = call;
        was.made = made;
        was.kind = kind;
        was.matrix = matrix;
        was.group = collider.group;
        was.shape = shape;
        was.horizontal = collider.horizontal;
        was.vertical = collider.vertical;
        was.box_min = collider.box_min;
        was.box_max = collider.box_max;
        was.center = center;
        was.shaped_by = shaped_by;
        was.version = version;
        change(was.target);
        ++targets_built;
    }
    // Where each that was there last time and isn't as it was then was.
    bool went = false;
    for (std::size_t i = 0; i < here.order.size(); ++i) {
        const kept_target_t& now = keep.targets[here.order[i]];
        const bool there = now.world == handle && now.call == call;
        went = went || !there;
        if (!there || now.built == call) {
            change(here.targets[i]);
        }
    }
    // As the entities were made, not as their slots are, which frees elsewhere reuse: touches that
    // tie go by the targets' order, and contacts come in the movers'.
    if (came || went) {
        std::ranges::stable_sort(
            members, {}, [&entities](std::uint32_t entity) { return entities.made[entity]; });
        here.order = std::move(members);
        here.targets.resize(here.order.size());
        for (std::size_t i = 0; i < here.order.size(); ++i) {
            here.targets[i] = keep.targets[here.order[i]].target;
        }
    } else if (targets_built != 0) {
        for (std::size_t i = 0; i < here.order.size(); ++i) {
            const kept_target_t& now = keep.targets[here.order[i]];
            if (now.built == call) {
                here.targets[i] = now.target;
            }
        }
    }
    std::ranges::stable_sort(
        movers, {}, [&entities](const mover_t& mover) { return entities.made[mover.entity]; });

    snapshot_t snapshot;
    snapshot.world = &world;
    snapshot.targets = here.targets;
    // Those that don't move as they did, or near what changed, are worked out; the rest end as
    // they did.
    std::vector<std::uint32_t> working;
    for (std::uint32_t i = 0; i < movers.size(); ++i) {
        const mover_t& mover = movers[i];
        kept_moves_t& kept = keep.moves[mover.entity];
        const std::uint64_t made = entities.made[mover.entity];
        // One that wasn't in the last collide has nothing that's known to be so still.
        if (!as_last || kept.world != handle || kept.call + 1 != call || kept.made != made) {
            kept.moves[0].made = false;
            kept.moves[1].made = false;
        }
        const auto again = [&](const kept_move_t& move) {
            if (!move.made || !moves_as(mover, move.mover) || !untouched(world, move, changed)) {
                return false;
            }
            // Made at the collide before the last, it's by what changed at that too.
            return move.call + 1 == call || (move.call + 2 == call && here.as_before &&
                                             untouched(world, move, here.changed));
        };
        kept.world = handle;
        kept.call = call;
        kept.made = made;
        if (!again(kept.moves[kept.last])) {
            kept.last = 1 - kept.last;
            if (!again(kept.moves[kept.last])) {
                kept.moves[kept.last].made = true;
                kept.moves[kept.last].mover = mover;
                working.push_back(i);
            }
        }
        kept.moves[kept.last].call = call;
    }
    here.changed = std::move(changed);
    here.as_before = as_last;
    moves_worked = working.size();
    for_each_move(working.size(), [&](std::size_t i, nearby_t& nearby) {
        const mover_t& mover = movers[working[i]];
        kept_moves_t& kept = keep.moves[mover.entity];
        kept.moves[kept.last].result = move(snapshot, mover, nearby);
    });
    gathered_by_moves = 0;
    begun_in_two = 0;
    for (const std::uint32_t i : working) {
        const result_t& result = keep.moves[movers[i].entity].result();
        gathered_by_moves += result.gathered;
        begun_in_two += result.began_in_two ? 1 : 0;
    }

    // Parents first, since moving one takes its children with it: a blocked child's set to its end
    // in the world once its parent's at its own, and one that wasn't blocked stays where it is
    // under its parent, going back with a parent that was. Those of one depth don't meet.
    std::vector<std::uint32_t> applying(movers.size());
    for (std::size_t i = 0; i < applying.size(); ++i) {
        applying[i] = static_cast<std::uint32_t>(i);
    }
    std::ranges::stable_sort(applying, {}, [&movers](std::uint32_t i) { return movers[i].depth; });
    for (const std::uint32_t i : applying) {
        const mover_t& mover = movers[i];
        const vec3_t end = keep.moves[mover.entity].result().end;
        if (!same(end, mover.to)) {
            set_world_position(mover.entity, end);
        }
        entities.colliders[mover.entity].previous = end;
    }
    for (const mover_t& mover : movers) {
        const result_t& result = keep.moves[mover.entity].result();
        collider_t& collider = entities.colliders[mover.entity];
        for (std::size_t c = 0; c < result.contacts.size(); ++c) {
            const contact_t& contact = result.contacts[c];
            collider.contacts.push_back(contact);
            // What it touched has the contact too, with the mover as its other.
            contact_t theirs = contact;
            theirs.entity = entities.slots.handle(mover.entity);
            theirs.geometry = 0;
            theirs.surface = -1;
            theirs.triangle = -1;
            entities.colliders[result.touched[c]].contacts.push_back(theirs);
        }
    }
}

collider_t* collider_of(std::uint64_t entity) {
    const std::uint32_t slot = entity_slot(entity);
    return slot != none ? &scene().entities.colliders[slot] : nullptr;
}

} // namespace

void set_move_path(move_path_t path) {
    move_path = path;
}

std::size_t move_scratch_kept() {
    std::size_t most = 0;
    for (const nearby_t& scratch : move_scratches()) {
        most = std::max({
            most,
            scratch.triangles.capacity(),
            scratch.ellipsoids.capacity(),
            scratch.indices.capacity(),
            scratch.under.capacity(),
            scratch.stack.capacity(),
        });
    }
    return most;
}

std::size_t move_scratch_count() {
    return move_scratches().size();
}

std::size_t moves_run_here() {
    return moves_here;
}

void set_collide_keeping(bool on) {
    keeping_moves = on;
}

std::size_t moves_worked_out() {
    return moves_worked;
}

std::size_t triangles_gathered() {
    return gathered_by_moves;
}

std::size_t moves_begun_in_two() {
    return begun_in_two;
}

std::size_t targets_built_again() {
    return targets_built;
}

} // namespace fbe::scene

using fbe::scene::collider_of;
using fbe::scene::collider_t;
using fbe::scene::none;
using fbe::scene::scene;
using fbe::scene::world_slot;

extern "C" {

FBE_API bool fbe_entity_set_collision_group(uint64_t entity, int32_t group) {
    collider_t* found = collider_of(entity);
    if (found == nullptr || !fbe::scene::valid_group(group)) {
        return false;
    }
    found->group = group;
    found->has_previous = false;
    return true;
}

FBE_API int32_t fbe_entity_collision_group(uint64_t entity) {
    const collider_t* found = collider_of(entity);
    return found != nullptr ? found->group : -1;
}

FBE_API bool fbe_entity_set_collision_radius(uint64_t entity, float horizontal, float vertical) {
    collider_t* found = collider_of(entity);
    if (found == nullptr) {
        return false;
    }
    if (!(horizontal > 0.0F && vertical > 0.0F && std::isfinite(horizontal) &&
          std::isfinite(vertical))) {
        return fbe::fail(
            std::format("collision radii are above 0, not {} and {}", horizontal, vertical));
    }
    found->horizontal = horizontal;
    found->vertical = vertical;
    fbe::scene::pickable_moved(fbe::scene::entity_slot(entity));
    return true;
}

FBE_API bool fbe_entity_collision_radius(uint64_t entity, fbe_vec2_t* radius) {
    const collider_t* found = collider_of(entity);
    if (found == nullptr) {
        return false;
    }
    *radius = { .x = found->horizontal, .y = found->vertical };
    return true;
}

FBE_API bool fbe_entity_set_collision_shape(uint64_t entity, int32_t shape) {
    collider_t* found = collider_of(entity);
    if (found == nullptr) {
        return false;
    }
    if (shape < FBE_COLLISION_AUTO || shape > FBE_COLLISION_MESH) {
        return fbe::fail(std::format("{} isn't a CollisionShape", shape));
    }
    found->shape = shape;
    return true;
}

FBE_API int32_t fbe_entity_collision_shape(uint64_t entity) {
    const collider_t* found = collider_of(entity);
    return found != nullptr ? found->shape : -1;
}

FBE_API bool fbe_entity_set_collision_box(uint64_t entity, const fbe_aabb_t* box) {
    collider_t* found = collider_of(entity);
    if (found == nullptr) {
        return false;
    }
    const bool ordered =
        box->min.x <= box->max.x && box->min.y <= box->max.y && box->min.z <= box->max.z;
    if (!ordered) {
        return fbe::fail(std::format("a collision box has its least corner at or below its "
                                     "greatest, not ({}, {}, {}) to ({}, {}, {})",
                                     box->min.x, box->min.y, box->min.z, box->max.x, box->max.y,
                                     box->max.z));
    }
    found->box_min = { box->min.x, box->min.y, box->min.z };
    found->box_max = { box->max.x, box->max.y, box->max.z };
    fbe::scene::pickable_moved(fbe::scene::entity_slot(entity));
    return true;
}

FBE_API bool fbe_entity_collision_box(uint64_t entity, fbe_aabb_t* box) {
    const collider_t* found = collider_of(entity);
    if (found == nullptr) {
        return false;
    }
    *box = {
        .min = { .x = found->box_min.x, .y = found->box_min.y, .z = found->box_min.z },
        .max = { .x = found->box_max.x, .y = found->box_max.y, .z = found->box_max.z },
    };
    return true;
}

FBE_API bool fbe_entity_set_step_height(uint64_t entity, float height) {
    collider_t* found = collider_of(entity);
    if (found == nullptr) {
        return false;
    }
    if (std::isnan(height) || height < 0.0F || !std::isfinite(height)) {
        return fbe::fail(std::format("a step height is 0 or more, not {}", height));
    }
    found->step_height = height;
    return true;
}

FBE_API float fbe_entity_step_height(uint64_t entity) {
    const collider_t* found = collider_of(entity);
    return found != nullptr ? found->step_height : 0.0F;
}

FBE_API bool fbe_entity_set_max_slope(uint64_t entity, float radians) {
    collider_t* found = collider_of(entity);
    if (found == nullptr) {
        return false;
    }
    if (std::isnan(radians) || radians < 0.0F || radians > std::numbers::pi_v<float> / 2.0F) {
        return fbe::fail(std::format("a max slope is 0 to Pi / 2, not {}", radians));
    }
    found->max_slope = radians;
    return true;
}

FBE_API float fbe_entity_max_slope(uint64_t entity) {
    const collider_t* found = collider_of(entity);
    return found != nullptr ? found->max_slope : 0.0F;
}

FBE_API bool fbe_entity_reset_collisions(uint64_t entity) {
    collider_t* found = collider_of(entity);
    if (found == nullptr) {
        return false;
    }
    found->has_previous = false;
    found->contacts.clear();
    return true;
}

FBE_API int32_t fbe_entity_collisions(uint64_t entity, fbe_collision_t* collisions,
                                      int32_t capacity) {
    const collider_t* found = collider_of(entity);
    if (found == nullptr) {
        return -1;
    }
    const std::size_t count =
        std::min(found->contacts.size(), static_cast<std::size_t>(std::max(capacity, 0)));
    for (std::size_t i = 0; i < count; ++i) {
        const fbe::scene::contact_t& contact = found->contacts[i];
        collisions[i] = {
            .entity = contact.entity,
            .point = { .x = contact.point.x, .y = contact.point.y, .z = contact.point.z },
            .normal = { .x = contact.normal.x, .y = contact.normal.y, .z = contact.normal.z },
            .time = contact.time,
            .geometry = contact.geometry,
            .surface = contact.surface,
            .triangle = contact.triangle,
        };
    }
    return static_cast<std::int32_t>(found->contacts.size());
}

FBE_API bool fbe_world_set_collision(uint64_t world, int32_t source, int32_t target,
                                     int32_t response) {
    const std::uint32_t slot = world_slot(world);
    if (slot == none || !fbe::scene::valid_group(source) || !fbe::scene::valid_group(target)) {
        return false;
    }
    if (source == 0 || target == 0) {
        return fbe::fail("group 0 is no group, which collides with nothing");
    }
    if (response < FBE_RESPONSE_NONE || response > FBE_RESPONSE_SLIDE_HORIZONTAL) {
        return fbe::fail(std::format("{} isn't a CollisionResponse", response));
    }
    const std::uint32_t pair = fbe::scene::pair_of(source, target);
    auto& rules = scene().worlds[slot].collisions;
    std::erase_if(rules, [pair](const auto& rule) { return rule.first == pair; });
    if (response != FBE_RESPONSE_NONE) {
        rules.emplace_back(pair, response);
    }
    return true;
}

FBE_API int32_t fbe_world_collision(uint64_t world, int32_t source, int32_t target) {
    const std::uint32_t slot = world_slot(world);
    if (slot == none || !fbe::scene::valid_group(source) || !fbe::scene::valid_group(target)) {
        return -1;
    }
    return fbe::scene::response_of(scene().worlds[slot], source, target);
}

FBE_API bool fbe_world_clear_collisions(uint64_t world) {
    const std::uint32_t slot = world_slot(world);
    if (slot == none) {
        return false;
    }
    scene().worlds[slot].collisions.clear();
    return true;
}

FBE_API bool fbe_world_set_collision_iterations(uint64_t world, int32_t iterations) {
    const std::uint32_t slot = world_slot(world);
    if (slot == none) {
        return false;
    }
    if (iterations < 1 || iterations > fbe::scene::most_iterations) {
        return fbe::fail(std::format("a move touches 1 to {} times, not {}",
                                     fbe::scene::most_iterations, iterations));
    }
    scene().worlds[slot].collision_iterations = iterations;
    return true;
}

FBE_API int32_t fbe_world_collision_iterations(uint64_t world) {
    const std::uint32_t slot = world_slot(world);
    return slot != none ? scene().worlds[slot].collision_iterations : -1;
}

FBE_API bool fbe_world_set_collision_skin(uint64_t world, float skin) {
    const std::uint32_t slot = world_slot(world);
    if (slot == none) {
        return false;
    }
    if (std::isnan(skin) || skin < 0.0F || skin > fbe::scene::most_skin) {
        return fbe::fail(
            std::format("a collision skin is 0 to {}, not {}", fbe::scene::most_skin, skin));
    }
    scene().worlds[slot].collision_skin = skin;
    return true;
}

FBE_API float fbe_world_collision_skin(uint64_t world) {
    const std::uint32_t slot = world_slot(world);
    return slot != none ? scene().worlds[slot].collision_skin : 0.0F;
}

FBE_API bool fbe_world_collide(uint64_t world) {
    const std::uint32_t slot = world_slot(world);
    if (slot == none) {
        return false;
    }
    fbe::scene::collide(slot);
    return true;
}

} // extern "C"
