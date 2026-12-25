// The frame's commands: begun the first time something records after a Flip, the frame graph
// recorded into them as they're submitted, at the Flip, uploads first, and what each frame in
// flight leaves to free once the GPU's done with it. A submit that fails for want of memory keeps
// the frame's uploads, and what they copy from, for the next submit to run first, and puts the
// writes the graph recorded as passes into it again, so a texture written then still gets its
// pixels; a lost GPU runs nothing, freeing what each frame leaves at once. What's left to free with
// nothing recorded that could use it doesn't wait for a Flip: it's freed at once if the GPU's done
// with every frame, or with the last one submitted. An allocation the device has no room for frees
// nothing itself: the exported call it failed, holding nothing, frees what the frames submitted
// left and runs again, and only if there's still no room submits what's recorded, waits, frees
// that too, and runs a last time. A program that uploads and frees but doesn't flip has what's
// recorded submitted, and what that left freed, whenever too much waits, as such a call begins.
// And the counters of what the last frame did, its GPU time read from its timestamps once the
// GPU's done with it.

#include "core/engine.hpp"
#include "fbengine.h"
#include "gpu/graph.hpp"
#include "gpu/vulkan.hpp"

#include <array>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace {

using fbe::gpu::flag;

/// A failed submit's uploads, carried to the next: the frame's pool they're in, which the frame
/// gave up for a new one, and what they wait for to be freed, as their staging buffers.
struct carried_t {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer uploads = VK_NULL_HANDLE;
    std::vector<std::function<void()>> garbage;
    VkDeviceSize garbage_bytes = 0;
};

std::vector<carried_t> carried;
/// What's freed with the next frame begun, which holds no memory of the device: after_next_frame.
std::vector<std::function<void()>> with_next;

/// How deep in a frame's submit the engine is: what's freed or made in there, as the graph's
/// transient targets are, leaves the frame alone.
int submitting = 0;
/// Whether an allocation's failed for want of room since the outermost public call began, and how
/// many of those calls are begun.
bool no_room = false;
int edges = 0;
/// How many times a frame's been given to the queue, and what's been asked of the driver.
std::uint64_t submits = 0;
fbe::gpu::reached_t asked{};

/// In a frame's submit for as long as it lives.
struct submitting_t {
    submitting_t() {
        ++submitting;
    }
    submitting_t(const submitting_t&) = delete;
    submitting_t& operator=(const submitting_t&) = delete;
    submitting_t(submitting_t&&) = delete;
    submitting_t& operator=(submitting_t&&) = delete;
    ~submitting_t() {
        --submitting;
    }
};

/// The most bytes let wait for the frame being recorded before it's submitted to free them.
VkDeviceSize waiting_limit = fbe::gpu::most_waiting;

/// The most allocations a test lets the device have, below 0 for all it has.
std::int64_t allocation_limit = -1;

/// What the frame being recorded has done so far, what the last frame did, and how long the GPU
/// took over the last frame its timestamps were read for, -1 before.
fbe_gpu_counters_t counting{};
fbe_gpu_counters_t counted{ .gpu_milliseconds = -1.0F };
float gpu_time = -1.0F;
/// Frames submitted at a Flip, which VMA counts too.
std::uint32_t flips = 0;

/// Reads how long the GPU took over the frame's last submit, once it's done with it.
void read_timer(const fbe::gpu::device_t& gpu, fbe::gpu::frame_t& frame) {
    if (!frame.timed) {
        return;
    }
    frame.timed = false;
    std::array<std::uint64_t, 2> stamps{};
    const VkResult read = vkGetQueryPoolResults(gpu.device, frame.timer, 0, 2, sizeof(stamps),
                                                stamps.data(), sizeof(std::uint64_t),
                                                flag<VkQueryResultFlags>(VK_QUERY_RESULT_64_BIT));
    if (read != VK_SUCCESS) {
        return;
    }
    const std::uint64_t mask = gpu.timestamp_bits >= 64
                                   ? ~std::uint64_t{ 0 }
                                   : (std::uint64_t{ 1 } << gpu.timestamp_bits) - 1;
    const std::uint64_t ticks = (stamps[1] - stamps[0]) & mask;
    gpu_time = static_cast<float>(static_cast<double>(ticks) * gpu.timestamp_period / 1.0e6);
}

/// Frees what a frame left, which the GPU is done with.
void collect(fbe::gpu::frame_t& frame) {
    // A free can leave more for later, which goes on the list again, after these.
    const std::vector<std::function<void()>> garbage = std::move(frame.garbage);
    frame.garbage.clear();
    frame.garbage_bytes = 0;
    for (const std::function<void()>& free : garbage) {
        free();
    }
}

/// Begins the frame's commands, if they aren't: waits for the GPU to be done with the frame in
/// flight that last had them, frees what it left, and begins both its command buffers.
fbe::gpu::frame_t& begin() {
    fbe::gpu::device_t& gpu = *fbe::gpu::device();
    fbe::gpu::frame_t& frame = gpu.frames[gpu.frame];
    if (frame.begun) {
        return frame;
    }
    fbe::gpu::lose(fbe::gpu::wait_for(gpu.device, frame.done));
    collect(frame);
    read_timer(gpu, frame);
    vkResetCommandPool(gpu.device, frame.pool, 0);
    ++asked.recordings;
    const VkCommandBufferBeginInfo info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = flag<VkCommandBufferUsageFlags>(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT),
    };
    vkBeginCommandBuffer(frame.timing, &info);
    vkBeginCommandBuffer(frame.uploads, &info);
    vkBeginCommandBuffer(frame.commands, &info);
    if (frame.timer != VK_NULL_HANDLE) {
        vkCmdResetQueryPool(frame.timing, frame.timer, 0, 2);
        vkCmdWriteTimestamp(frame.timing, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, frame.timer, 0);
    }
    frame.begun = true;
    for (std::function<void()>& free : with_next) {
        frame.garbage.push_back(std::move(free));
    }
    with_next.clear();
    return frame;
}

/// Frees what a failed submit's uploads were carrying, and their pool, now.
void drop(const fbe::gpu::device_t& gpu, const carried_t& carry) {
    for (const std::function<void()>& free : carry.garbage) {
        free();
    }
    vkDestroyCommandPool(gpu.device, carry.pool, nullptr);
}

/// Ends and submits the frame's commands with its fence, after any uploads a failed submit
/// carried; false, with fbe_error's why, if the submit failed, which makes the fence and acquire
/// semaphore again and, unless the device was lost, carries the frame's uploads to the next.
bool submit(const fbe::gpu::device_t& gpu, fbe::gpu::frame_t& frame, VkSemaphore wait,
            VkSemaphore signal) {
    // MoltenVK makes a Metal command buffer of each submit, handed back to be let go of later.
    const fbe::autoreleased_t autoreleased;
    if (frame.timer != VK_NULL_HANDLE) {
        vkCmdWriteTimestamp(frame.commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, frame.timer, 1);
    }
    vkEndCommandBuffer(frame.timing);
    vkEndCommandBuffer(frame.uploads);
    vkEndCommandBuffer(frame.commands);
    frame.begun = false;
    const auto output =
        flag<VkPipelineStageFlags2>(VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT);
    const VkSemaphoreSubmitInfo wait_for{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = wait,
        .stageMask = output,
    };
    const VkSemaphoreSubmitInfo signaled{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = signal,
        .stageMask = output,
    };
    std::vector<VkCommandBufferSubmitInfo> commands;
    commands.reserve(carried.size() + 3);
    commands.push_back({
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
        .commandBuffer = frame.timing,
    });
    for (const carried_t& carry : carried) {
        commands.push_back({
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
            .commandBuffer = carry.uploads,
        });
    }
    for (VkCommandBuffer buffer : { frame.uploads, frame.commands }) {
        commands.push_back({
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
            .commandBuffer = buffer,
        });
    }
    const VkSubmitInfo2 info{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount = wait != VK_NULL_HANDLE ? 1U : 0U,
        .pWaitSemaphoreInfos = &wait_for,
        .commandBufferInfoCount = static_cast<std::uint32_t>(commands.size()),
        .pCommandBufferInfos = commands.data(),
        .signalSemaphoreInfoCount = signal != VK_NULL_HANDLE ? 1U : 0U,
        .pSignalSemaphoreInfos = &signaled,
    };
    vkResetFences(gpu.device, 1, &frame.done);
    VkResult result = VK_ERROR_OUT_OF_HOST_MEMORY;
    if (fbe::gpu::faulted(fbe::gpu::fault_t::LOST)) {
        result = VK_ERROR_DEVICE_LOST;
    } else if (!fbe::gpu::faulted(fbe::gpu::fault_t::SUBMIT)) {
        result = gpu.queue_submit(gpu.queue, 1, &info, frame.done);
        ++submits;
        ++asked.submits;
    }
    frame.timed = result == VK_SUCCESS && frame.timer != VK_NULL_HANDLE;
    if (result != VK_SUCCESS) {
        fbe::gpu::lose(result);
        fbe::gpu::miss_passes();
        // Nothing will signal the fence or wait on the acquire, so they're made again, once the
        // GPU's done with everything before.
        fbe::gpu::wait_idle(gpu.device);
        // The frame's uploads, and their staging, go to the next submit, in the pool they're in,
        // and the frame gets a new one; on a lost device, or with no memory for a new pool,
        // they're freed with everything carried before.
        VkCommandPool pool = frame.pool;
        VkCommandBuffer uploads = frame.uploads;
        if (result != VK_ERROR_DEVICE_LOST && fbe::gpu::make_frame_commands(gpu, frame)) {
            carried.push_back({
                .pool = pool,
                .uploads = uploads,
                .garbage = std::move(frame.garbage),
                .garbage_bytes = frame.garbage_bytes,
            });
            frame.garbage.clear();
            frame.garbage_bytes = 0;
            // Writes that were passes in the frame's commands go into the graph again, first.
            fbe::gpu::carry_passes();
        } else {
            collect(frame);
            for (const carried_t& carry : carried) {
                drop(gpu, carry);
            }
            carried.clear();
        }
        fbe::gpu::remake_frame(gpu, frame);
        return fbe::gpu::fail_vulkan("the GPU couldn't run the frame", result);
    }
    // What was carried is freed with the frame, once the GPU's done with it.
    for (carried_t& carry : carried) {
        for (std::function<void()>& free : carry.garbage) {
            frame.garbage.push_back(std::move(free));
        }
        frame.garbage.emplace_back([pool = carry.pool] {
            vkDestroyCommandPool(fbe::gpu::device()->device, pool, nullptr);
        });
    }
    carried.clear();
    return true;
}

/// Gives up what a lost GPU's frame recorded, and frees what it and what was carried left now, as
/// nothing will run; false, with fbe_error's why.
bool give_up(const fbe::gpu::device_t& gpu, fbe::gpu::frame_t& frame) {
    fbe::gpu::drop_passes();
    if (frame.begun) {
        vkEndCommandBuffer(frame.timing);
        vkEndCommandBuffer(frame.uploads);
        vkEndCommandBuffer(frame.commands);
        frame.begun = false;
    }
    // Not waited for: nothing's in flight once the GPU's lost, which waited for it as it was lost.
    // So every frame's is freed, and what waited for the next.
    collect(frame);
    for (fbe::gpu::frame_t& other : fbe::gpu::device()->frames) {
        if (!other.begun) {
            collect(other);
        }
    }
    const std::vector<std::function<void()>> next = std::move(with_next);
    with_next.clear();
    for (const std::function<void()>& free : next) {
        free();
    }
    for (const carried_t& carry : carried) {
        drop(gpu, carry);
    }
    carried.clear();
    return fbe::gpu::fail_lost();
}

/// Frees what each frame that isn't being recorded left, waiting for the GPU to be done with it;
/// false if the GPU's lost or couldn't be waited for.
bool collect_done(fbe::gpu::device_t& gpu) {
    for (fbe::gpu::frame_t& frame : gpu.frames) {
        if (frame.begun) {
            continue;
        }
        const VkResult waited = fbe::gpu::wait_for(gpu.device, frame.done);
        if (fbe::gpu::lose(waited) || waited != VK_SUCCESS) {
            return false;
        }
        collect(frame);
    }
    return true;
}

} // namespace

namespace fbe::gpu {

VkCommandBuffer frame_commands() {
    return begin().commands;
}

VkCommandBuffer upload_commands() {
    return begin().uploads;
}

frame_t& recording_frame() {
    return begin();
}

std::size_t waiting_frees() {
    const device_t* gpu = device();
    if (gpu == nullptr) {
        return 0;
    }
    std::size_t waiting = 0;
    for (const frame_t& frame : gpu->frames) {
        waiting += frame.garbage.size();
    }
    for (const carried_t& carry : carried) {
        waiting += carry.garbage.size();
    }
    return waiting + with_next.size();
}

void after_frame(std::function<void()> free, VkDeviceSize bytes) {
    // Begun first, so what's left goes with this frame, not one whose beginning frees it now.
    frame_t& frame = begin();
    frame.garbage.push_back(std::move(free));
    frame.garbage_bytes += bytes;
}

void after_use(std::function<void()> free, VkDeviceSize bytes) {
    device_t& gpu = *device();
    // The graph's asked first, as what's held back for it can begin the frame as it's sent.
    const bool waits = graph_waits();
    if (waits || gpu.frames[gpu.frame].begun || !carried.empty() || submitting > 0) {
        // Something recorded and not yet submitted may use it: it goes with that.
        after_frame(std::move(free), bytes);
        return;
    }
    // Only a frame in flight could use it: none, if the GPU's done with them all, and then it's
    // freed now, with what they left.
    bool all_done = true;
    for (frame_t& frame : gpu.frames) {
        VkResult status = VK_NOT_READY;
        if (faulted(fault_t::LOST_FREEING)) {
            status = VK_ERROR_DEVICE_LOST;
        } else if (!faulted(fault_t::NOT_DONE)) {
            status = vkGetFenceStatus(gpu.device, frame.done);
        }
        // Lost, it waits for the frame's giving up, which frees every frame's.
        if (!lose(status) && status == VK_SUCCESS) {
            collect(frame);
        } else {
            all_done = false;
        }
    }
    if (all_done) {
        free();
        return;
    }
    // Or it goes with the last frame submitted, which is done after every one before it.
    const std::uint32_t last = (gpu.frame + frames_in_flight - 1) % frames_in_flight;
    gpu.frames[last].garbage.push_back(std::move(free));
    gpu.frames[last].garbage_bytes += bytes;
}

void after_next_frame(std::function<void()> free) {
    const device_t& gpu = *device();
    if (gpu.frames[gpu.frame].begun) {
        after_frame(std::move(free));
        return;
    }
    with_next.push_back(std::move(free));
}

bool release_done() {
    device_t* gpu = device();
    if (gpu == nullptr || submitting > 0 || lost()) {
        return false;
    }
    const std::size_t waited_for = waiting_frees();
    // What the frames submitted left goes before the graph's asked, which sends what's held back
    // for it, and that wants the room.
    if (!collect_done(*gpu)) {
        return false;
    }
    // Asked before the frame's looked at, as what's held back can begin it as it's sent.
    const bool waits = graph_waits();
    const frame_t& recording = gpu->frames[gpu->frame];
    const bool recorded = waits || recording.begun || !carried.empty();
    // What waited for the next frame has nothing to wait for if nothing's recorded for one.
    if (!recorded) {
        const std::vector<std::function<void()>> next = std::move(with_next);
        with_next.clear();
        for (const std::function<void()>& free : next) {
            free();
        }
    }
    return waiting_frees() < waited_for;
}

bool release_waiting() {
    device_t* gpu = device();
    if (gpu == nullptr || submitting > 0 || lost() || waiting_frees() == 0) {
        return false;
    }
    const std::size_t waited_for = waiting_frees();
    // What the frames submitted left goes before the graph's asked, which sends what's held back
    // for it, and that wants the room.
    if (!collect_done(*gpu)) {
        return false;
    }
    // What's recorded may use what waits: it's submitted. The graph's asked before the frame's
    // looked at, as what's held back for it can begin the frame as it's sent.
    const bool waits = graph_waits();
    if (waits || gpu->frames[gpu->frame].begun || !carried.empty()) {
        // Whatever it says: what a frame it couldn't submit left is carried, with its uploads,
        // to the next submit, so it isn't among what's freed below; and what it couldn't record
        // for want of room is in fbe_error.
        (void)finish_frame();
    }
    // Each frame's is freed once its own fence says the GPU's done with it, whatever finishing the
    // frame said, which submits nothing if the graph recorded nothing.
    if (!collect_done(*gpu)) {
        return false;
    }
    // Every frame's done and none's begun, so what waited for the next has nothing to wait for.
    if (!gpu->frames[gpu->frame].begun && carried.empty()) {
        const std::vector<std::function<void()>> next = std::move(with_next);
        with_next.clear();
        for (const std::function<void()>& free : next) {
            free();
        }
    }
    return waiting_frees() < waited_for;
}

void release_heavy() {
    const device_t* gpu = device();
    if (gpu == nullptr) {
        return;
    }
    // Only what's yet to be submitted: what's submitted goes as the frames after it begin.
    const frame_t& frame = gpu->frames[gpu->frame];
    VkDeviceSize waiting = frame.begun ? frame.garbage_bytes : 0;
    for (const carried_t& carry : carried) {
        waiting += carry.garbage_bytes;
    }
    if (waiting <= waiting_limit) {
        return;
    }
    (void)release_waiting();
    // What had no room as it went isn't the call's that's about to run.
    no_room = false;
}

void limit_waiting(VkDeviceSize bytes) {
    waiting_limit = bytes;
}

void say_no_room() {
    no_room = true;
}

bool enter_edge() {
    if (edges++ != 0) {
        return false;
    }
    no_room = false;
    return true;
}

void leave_edge() {
    --edges;
}

bool made_room(bool submits) {
    if (!no_room) {
        return false;
    }
    // The call's own error, which it's left with if it isn't run again: what's freed here, or
    // submitted, may say something of its own.
    const std::string own = fbe_error();
    const bool made = submits ? release_waiting() : release_done();
    // Asked for once more by the call's next try, if that has no room either.
    if (made || submits) {
        no_room = false;
    }
    if (!made) {
        fbe::fail(own);
    }
    return made;
}

bool said_no_room() {
    return no_room;
}

void forget_no_room() {
    no_room = false;
}

std::uint64_t frame_submits() {
    return submits;
}

reached_t& reached() {
    return asked;
}

VkResult wait_idle(VkDevice device) {
    ++asked.waits;
    return vkDeviceWaitIdle(device);
}

VkResult wait_for(VkDevice device, VkFence fence) {
    ++asked.waits;
    return vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX);
}

void limit_allocations(std::int64_t most) {
    allocation_limit = most;
}

bool at_allocation_limit() {
    return allocation_limit >= 0 && std::cmp_greater_equal(allocations().count, allocation_limit);
}

bool make_frame_commands(const device_t& gpu, frame_t& frame) {
    const VkCommandPoolCreateInfo pool_info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = flag<VkCommandPoolCreateFlags>(VK_COMMAND_POOL_CREATE_TRANSIENT_BIT),
        .queueFamilyIndex = gpu.family,
    };
    VkCommandPool pool = VK_NULL_HANDLE;
    VkResult result = vkCreateCommandPool(gpu.device, &pool_info, nullptr, &pool);
    std::array<VkCommandBuffer, 3> buffers{};
    if (result == VK_SUCCESS) {
        const VkCommandBufferAllocateInfo commands_info{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = pool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = static_cast<std::uint32_t>(buffers.size()),
        };
        result = vkAllocateCommandBuffers(gpu.device, &commands_info, buffers.data());
    }
    if (result != VK_SUCCESS) {
        vkDestroyCommandPool(gpu.device, pool, nullptr);
        return fail_vulkan("couldn't make the GPU's frames", result);
    }
    frame.pool = pool;
    frame.uploads = buffers[0];
    frame.commands = buffers[1];
    frame.timing = buffers[2];
    return true;
}

void count_draws(std::uint64_t draws, std::uint64_t triangles) {
    counting.draws += static_cast<std::int64_t>(draws);
    counting.triangles += static_cast<std::int64_t>(triangles);
}

void count_passes(std::uint32_t passes, std::uint32_t barriers) {
    counting.passes += static_cast<std::int32_t>(passes);
    counting.barriers += static_cast<std::int32_t>(barriers);
}

void count_upload(std::uint64_t bytes) {
    counting.uploaded += static_cast<std::int64_t>(bytes);
}

std::uint64_t submitted_frames() {
    return flips;
}

bool submit_frame(VkSemaphore wait, VkSemaphore signal) {
    const submitting_t in_submit;
    device_t& gpu = *device();
    frame_t& frame = gpu.frames[gpu.frame];
    if (lost()) {
        counted = { .gpu_milliseconds = -1.0F };
        counting = {};
        return give_up(gpu, frame);
    }
    record_graph();
    age_transients();
    // VMA reads the driver's memory budget again each frame.
    vmaSetCurrentFrameIndex(gpu.allocator, ++flips);
    // What the frame did, which its submit ends, the GPU's time a frame or two behind.
    counted = counting;
    counted.transient_images = static_cast<std::int32_t>(transient_images());
    counted.gpu_milliseconds = gpu_time;
    counting = {};
    if (!frame.begun && wait == VK_NULL_HANDLE && carried.empty()) {
        // Nothing was recorded, so no frame begins to free what the finished ones left.
        for (frame_t& finished : gpu.frames) {
            const VkResult done = faulted(fault_t::LOST)
                                      ? VK_ERROR_DEVICE_LOST
                                      : vkGetFenceStatus(gpu.device, finished.done);
            if (lose(done)) {
                return fail_lost();
            }
            if (!finished.begun && done == VK_SUCCESS) {
                collect(finished);
            }
        }
        return true;
    }
    begin();
    const bool submitted = submit(gpu, frame, wait, signal);
    // Its ring starts again as the frame's begun next, once the GPU's done with it; a readback's
    // submit, mid-frame, leaves it, as slices handed out before are still the frame's.
    frame.ring_used = 0;
    gpu.frame = (gpu.frame + 1) % frames_in_flight;
    return submitted;
}

bool finish_frame() {
    const submitting_t in_submit;
    device_t& gpu = *device();
    frame_t& frame = gpu.frames[gpu.frame];
    if (lost()) {
        return give_up(gpu, frame);
    }
    // What the frames already submitted left is freed first, each once the GPU's done with it,
    // as this waits for its own submit, which is after theirs: so what's recorded now, which may
    // make an image of its own, has the room.
    for (frame_t& submitted : gpu.frames) {
        if (submitted.begun) {
            continue;
        }
        const VkResult done = fbe::gpu::wait_for(gpu.device, submitted.done);
        if (lose(done)) {
            return give_up(gpu, frame);
        }
        if (done == VK_SUCCESS) {
            collect(submitted);
        }
    }
    // What the graph can't record for want of room it drops, with fbe_error's why, and this goes
    // on: passed over, so it isn't what a call that then fails for something else runs again for.
    const bool said = no_room;
    record_graph();
    no_room = said;
    if (!frame.begun && carried.empty()) {
        return true;
    }
    begin();
    if (!submit(gpu, frame, VK_NULL_HANDLE, VK_NULL_HANDLE)) {
        // And what its passes, added again for the next submit, had no room for.
        no_room = said;
        return false;
    }
    const VkResult waited = fbe::gpu::wait_for(gpu.device, frame.done);
    if (lose(waited)) {
        return fail_lost();
    }
    return waited == VK_SUCCESS ? true : fail_vulkan("the GPU couldn't finish the frame", waited);
}

void stop_frames() {
    device_t& gpu = *device();
    fbe::gpu::wait_idle(gpu.device);
    const std::vector<std::function<void()>> next = std::move(with_next);
    with_next.clear();
    for (const std::function<void()>& free : next) {
        free();
    }
    for (frame_t& frame : gpu.frames) {
        if (frame.begun) {
            vkEndCommandBuffer(frame.timing);
            vkEndCommandBuffer(frame.uploads);
            vkEndCommandBuffer(frame.commands);
            frame.begun = false;
        }
        collect(frame);
        // What freeing left goes too.
        collect(frame);
        vmaDestroyBuffer(gpu.allocator, frame.ring.buffer, frame.ring.memory);
        frame.ring = {};
        frame.ring_data = nullptr;
        frame.ring_used = 0;
    }
    for (const carried_t& carry : carried) {
        drop(gpu, carry);
    }
    carried.clear();
    gpu.frame = 0;
    allocation_limit = -1;
    waiting_limit = most_waiting;
    counting = {};
    counted = { .gpu_milliseconds = -1.0F };
    gpu_time = -1.0F;
}

} // namespace fbe::gpu

extern "C" {

FBE_API int32_t fbe_gpu_waiting_frees(void) {
    return static_cast<int32_t>(fbe::gpu::waiting_frees());
}

FBE_API bool fbe_gpu_counters(fbe_gpu_counters_t* counters) {
    if (counters == nullptr) {
        return fbe::fail("no counters were given to fill");
    }
    *counters = counted;
    return true;
}

} // extern "C"
