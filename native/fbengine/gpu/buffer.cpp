// Buffers on the GPU, written through the frame's ring in its uploads, or, past 8 MB of them a
// frame, through staging submitted ahead of it in batches, and freed after their frame; and each
// frame in flight's ring of host-visible, coherent memory, given out a slice at a time and
// started again as the frame begins, kept from frame to frame and doubled as a frame needs more.

#include "gpu/buffer.hpp"

#include "core/engine.hpp"
#include "gpu/image.hpp"
#include "gpu/vulkan.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <span>
#include <vector>

namespace {

using fbe::gpu::flag;

/// The least a ring holds, which it doubles from as a frame needs more.
constexpr VkDeviceSize least_ring = VkDeviceSize{ 1 } << 20U;

/// The most of a frame's writes that go through its ring, all of them together, which is kept from
/// frame to frame, as what a game moves every frame needs: what's past it, as a level's geometry
/// is, goes through staging, so the ring isn't grown to it.
constexpr VkDeviceSize most_in_ring = VkDeviceSize{ 8 } << 20U;

/// The least staging that's made, where there's no room for a whole block.
constexpr VkDeviceSize least_staging = VkDeviceSize{ 1 } << 20U;

/// How many buffers have been made, on the GPU and the CPU's alike.
std::uint64_t buffers_made_count = 0;

/// What frame_memory gives of in place of the ring, if anything.
fbe::gpu::unread_frame_memory_t* unread = nullptr;

/// What every buffer and ring can be read as.
constexpr auto readable = flag<VkBufferUsageFlags>(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) |
                          flag<VkBufferUsageFlags>(VK_BUFFER_USAGE_INDEX_BUFFER_BIT) |
                          flag<VkBufferUsageFlags>(VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT) |
                          flag<VkBufferUsageFlags>(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

/// The stages and accesses that read a buffer: as vertices, indices, uniforms, or storage, in any
/// shader, which writes to it wait for and are made visible to.
constexpr auto readers =
    flag<VkPipelineStageFlags2>(VK_PIPELINE_STAGE_2_VERTEX_ATTRIBUTE_INPUT_BIT) |
    flag<VkPipelineStageFlags2>(VK_PIPELINE_STAGE_2_INDEX_INPUT_BIT) |
    flag<VkPipelineStageFlags2>(VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT) |
    flag<VkPipelineStageFlags2>(VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT) |
    flag<VkPipelineStageFlags2>(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT);
constexpr auto reads = flag<VkAccessFlags2>(VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT) |
                       flag<VkAccessFlags2>(VK_ACCESS_2_INDEX_READ_BIT) |
                       flag<VkAccessFlags2>(VK_ACCESS_2_UNIFORM_READ_BIT) |
                       flag<VkAccessFlags2>(VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
constexpr auto transfer = flag<VkPipelineStageFlags2>(VK_PIPELINE_STAGE_2_COPY_BIT) |
                          flag<VkPipelineStageFlags2>(VK_PIPELINE_STAGE_2_CLEAR_BIT);
constexpr auto transfer_write = flag<VkAccessFlags2>(VK_ACCESS_2_TRANSFER_WRITE_BIT);

void buffer_barrier(VkCommandBuffer commands, VkBuffer buffer, VkPipelineStageFlags2 before_stages,
                    VkAccessFlags2 before, VkPipelineStageFlags2 after_stages,
                    VkAccessFlags2 after) {
    const VkBufferMemoryBarrier2 barrier{
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .srcStageMask = before_stages,
        .srcAccessMask = before,
        .dstStageMask = after_stages,
        .dstAccessMask = after,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = buffer,
        .size = VK_WHOLE_SIZE,
    };
    const VkDependencyInfo dependency{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .bufferMemoryBarrierCount = 1,
        .pBufferMemoryBarriers = &barrier,
    };
    fbe::gpu::device()->pipeline_barrier(commands, &dependency);
}

VkDeviceAddress address_of(VkBuffer buffer) {
    const VkBufferDeviceAddressInfo info{
        .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
        .buffer = buffer,
    };
    return vkGetBufferDeviceAddress(fbe::gpu::device()->device, &info);
}

/// A buffer of host-visible, coherent memory the CPU writes or reads through `mapped`, for
/// `usage`; false, with fbe_error's why, if it can't be made. If it's `apart`, its memory's its
/// own, given back to the device as it's freed.
bool make_host_buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool reading,
                      fbe::gpu::buffer_t& made, std::byte*& mapped, bool apart = false) {
    const fbe::gpu::device_t& gpu = *fbe::gpu::device();
    const VkBufferCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    const VmaAllocationCreateInfo allocation{
        .flags =
            (reading ? flag<VmaAllocationCreateFlags>(VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT)
                     : flag<VmaAllocationCreateFlags>(
                           VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT)) |
            flag<VmaAllocationCreateFlags>(VMA_ALLOCATION_CREATE_MAPPED_BIT) |
            (apart ? flag<VmaAllocationCreateFlags>(VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT)
                   : 0U),
        .usage = VMA_MEMORY_USAGE_AUTO,
        .requiredFlags = flag<VkMemoryPropertyFlags>(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) |
                         flag<VkMemoryPropertyFlags>(VK_MEMORY_PROPERTY_HOST_COHERENT_BIT),
    };
    VmaAllocationInfo found{};
    const VkResult result = fbe::gpu::allocated_past_uploads([&] {
        return vmaCreateBuffer(gpu.allocator, &info, &allocation, &made.buffer, &made.memory,
                               &found);
    });
    if (result != VK_SUCCESS) {
        made = {};
        return fbe::gpu::fail_vulkan("couldn't make a buffer the CPU reaches", result);
    }
    ++buffers_made_count;
    made.size = size;
    made.usage = usage;
    mapped = static_cast<std::byte*>(found.pMappedData);
    if (mapped == nullptr) {
        vmaDestroyBuffer(gpu.allocator, made.buffer, made.memory);
        made = {};
        return fbe::fail("couldn't reach a buffer's memory from the CPU");
    }
    return true;
}

/// How many writes there have been.
std::uint64_t writes = 0;

/// Gives the frame another block of staging, its uploads so far submitted first if they've enough,
/// and the GPU waited for if there'd be too much; with no room, what staging there is freed for
/// it, and then a small one. False, with fbe_error's why, if there's none to be had.
bool add_staging() {
    using fbe::gpu::staging_block;
    if (fbe::gpu::recording_frame().staging_bytes + staging_block > fbe::gpu::staging_batch) {
        // If it can't be, they go with the frame, and there's more at once.
        fbe::gpu::submit_uploads();
    }
    while (fbe::gpu::staging_held() + staging_block > fbe::gpu::most_staging &&
           fbe::gpu::finish_uploads()) {}
    if (fbe::gpu::lost()) {
        return fbe::gpu::fail_lost();
    }
    fbe::gpu::frame_t& frame = fbe::gpu::recording_frame();
    fbe::gpu::staging_t block = fbe::gpu::spare_staging();
    if (block.buffer.buffer == VK_NULL_HANDLE) {
        const bool said = fbe::gpu::said_no_room();
        const auto make = [&block](VkDeviceSize size) {
            // A whole block's memory is given back as it's freed; a small one fits where it can.
            return make_host_buffer(size,
                                    flag<VkBufferUsageFlags>(VK_BUFFER_USAGE_TRANSFER_SRC_BIT),
                                    false, block.buffer, block.data, size == staging_block);
        };
        VkDeviceSize size = staging_block;
        while (!make(size)) {
            size /= 2;
            if (size < least_staging) {
                return false;
            }
        }
        // Room was had, so what's said of it isn't why anything after fails.
        if (!said) {
            fbe::gpu::forget_no_room();
        }
    }
    try {
        frame.staging.push_back(block);
    } catch (...) {
        vmaDestroyBuffer(fbe::gpu::device()->allocator, block.buffer.buffer, block.buffer.memory);
        throw;
    }
    frame.staging_used = 0;
    frame.staging_bytes += block.buffer.size;
    return true;
}

/// Copies `region` of `bytes` into `buffer` through staging, as many blocks of it as it takes, with
/// no barriers; false, with fbe_error's why, if there's no more to be had, some of it maybe copied.
bool copy_staged(const fbe::gpu::buffer_t& buffer, std::span<const std::byte> bytes,
                 const VkBufferCopy& region) {
    VkDeviceSize copied = 0;
    while (copied < region.size) {
        const fbe::gpu::frame_t& has = fbe::gpu::recording_frame();
        if ((has.staging.empty() || has.staging_used == has.staging.back().buffer.size) &&
            !add_staging()) {
            return false;
        }
        fbe::gpu::frame_t& frame = fbe::gpu::recording_frame();
        const fbe::gpu::staging_t& block = frame.staging.back();
        const VkDeviceSize size =
            std::min(region.size - copied, block.buffer.size - frame.staging_used);
        std::memcpy(block.data + frame.staging_used, bytes.data() + region.srcOffset + copied,
                    size);
        const VkBufferCopy piece{
            .srcOffset = frame.staging_used,
            .dstOffset = region.dstOffset + copied,
            .size = size,
        };
        vkCmdCopyBuffer(frame.uploads, block.buffer.buffer, buffer.buffer, 1, &piece);
        frame.staging_used += size;
        copied += size;
    }
    return true;
}

/// Gives every frame in flight whose ring holds less than `size` one that does, so the frames after
/// `frame`, the one that's recorded, don't each grow theirs as they first need to, mid-draw. A ring
/// that's too small goes once the GPU's done with its frame, as what the frame's given out of it so
/// far is still read. False, with fbe_error's why, if there's no memory for one.
bool grow_rings(fbe::gpu::frame_t& frame, VkDeviceSize size) {
    for (fbe::gpu::frame_t& each : fbe::gpu::device()->frames) {
        if (each.ring.size >= size) {
            continue;
        }
        fbe::gpu::buffer_t ring{};
        std::byte* mapped = nullptr;
        if (!make_host_buffer(
                size,
                readable | flag<VkBufferUsageFlags>(VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) |
                    flag<VkBufferUsageFlags>(VK_BUFFER_USAGE_TRANSFER_SRC_BIT),
                false, ring, mapped)) {
            return false;
        }
        if (each.ring.buffer != VK_NULL_HANDLE) {
            try {
                auto free = [old = each.ring] {
                    vmaDestroyBuffer(fbe::gpu::device()->allocator, old.buffer, old.memory);
                };
                if (&each == &frame) {
                    fbe::gpu::after_frame(std::move(free), each.ring.size);
                } else {
                    each.garbage.emplace_back(std::move(free));
                }
            } catch (...) {
                // Out of memory, so the frame keeps the ring it has.
                vmaDestroyBuffer(fbe::gpu::device()->allocator, ring.buffer, ring.memory);
                throw;
            }
        }
        ring.address = address_of(ring.buffer);
        each.ring = ring;
        each.ring_data = mapped;
        each.ring_used = 0;
    }
    return true;
}

/// `size` bytes of the frame's ring, as frame_memory gives them.
fbe::gpu::slice_t ring_memory(VkDeviceSize size, VkDeviceSize alignment) {
    fbe::gpu::frame_t& frame = fbe::gpu::recording_frame();
    VkDeviceSize start = (frame.ring_used + alignment - 1) & ~(alignment - 1);
    if (start + size > frame.ring.size) {
        if (!grow_rings(frame, std::max({ least_ring, frame.ring.size * 2, size + alignment }))) {
            return {};
        }
        start = 0;
    }
    frame.ring_used = start + size;
    return {
        .buffer = frame.ring.buffer,
        .offset = start,
        .address = frame.ring.address + start,
        .data = frame.ring_data + start,
    };
}

} // namespace

namespace fbe::gpu {

buffer_t make_buffer(VkDeviceSize size, VkBufferUsageFlags usage) {
    const device_t* gpu = device();
    if (gpu == nullptr) {
        fail("the GPU hasn't started");
        return {};
    }
    if (size == 0 || (usage & ~readable) != 0) {
        fail(std::format("a buffer is at least a byte, read as vertices, indices, uniforms, or "
                         "storage, not {} bytes for {:#x}",
                         size, usage));
        return {};
    }
    const VkBufferCreateInfo info{
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = size,
        .usage = usage | flag<VkBufferUsageFlags>(VK_BUFFER_USAGE_TRANSFER_DST_BIT) |
                 flag<VkBufferUsageFlags>(VK_BUFFER_USAGE_TRANSFER_SRC_BIT) |
                 flag<VkBufferUsageFlags>(VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT),
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    const VmaAllocationCreateInfo allocation{ .usage = VMA_MEMORY_USAGE_AUTO };
    buffer_t made{ .size = size, .usage = usage };
    // What the buffers before it went through is in its way on a GPU that shares the CPU's memory.
    const VkResult result = allocated_past_uploads([&] {
        return vmaCreateBuffer(gpu->allocator, &info, &allocation, &made.buffer, &made.memory,
                               nullptr);
    });
    if (result != VK_SUCCESS) {
        fail_vulkan("couldn't make a buffer", result);
        return {};
    }
    ++buffers_made_count;
    made.address = address_of(made.buffer);
    try {
        VkCommandBuffer commands = upload_commands();
        buffer_barrier(commands, made.buffer, readers, 0, transfer, transfer_write);
        vkCmdFillBuffer(commands, made.buffer, 0, VK_WHOLE_SIZE, 0);
        buffer_barrier(commands, made.buffer, transfer, transfer_write, readers, reads);
    } catch (...) {
        // Out of memory, before any command that names it.
        vmaDestroyBuffer(gpu->allocator, made.buffer, made.memory);
        throw;
    }
    return made;
}

void free_buffer(buffer_t& buffer) {
    if (buffer.buffer != VK_NULL_HANDLE && device() != nullptr) {
        after_use(
            [made = buffer] { vmaDestroyBuffer(device()->allocator, made.buffer, made.memory); },
            buffer.size);
    }
    buffer = {};
}

bool write_buffer_regions(const buffer_t& buffer, std::span<const std::byte> bytes,
                          std::span<const VkBufferCopy> regions) {
    if (device() == nullptr || buffer.buffer == VK_NULL_HANDLE) {
        return fail("there's no such buffer");
    }
    for (const VkBufferCopy& region : regions) {
        if (region.size == 0 || region.srcOffset > bytes.size() ||
            region.size > bytes.size() - region.srcOffset || region.dstOffset > buffer.size ||
            region.size > buffer.size - region.dstOffset) {
            return fail(std::format("{} bytes at {} aren't in a buffer of {}", region.size,
                                    region.dstOffset, buffer.size));
        }
    }
    if (bytes.empty() || regions.empty()) {
        return fail(std::format("{} bytes in {} regions is nothing to write", bytes.size(),
                                regions.size()));
    }
    if (lost()) {
        return fail_lost();
    }
    frame_t& frame = recording_frame();
    if (frame.ring_uploads + bytes.size() > most_in_ring) {
        buffer_barrier(upload_commands(), buffer.buffer, readers, 0, transfer, transfer_write);
        // Ended in the frame's uploads now, which may be others than those it began in, however
        // much of it was copied.
        const auto end = [&] {
            buffer_barrier(upload_commands(), buffer.buffer, transfer, transfer_write, readers,
                           reads);
        };
        bool copied = false;
        try {
            copied = std::ranges::all_of(regions, [&](const VkBufferCopy& region) {
                return copy_staged(buffer, bytes, region);
            });
        } catch (...) {
            end();
            throw;
        }
        end();
        if (!copied) {
            return false;
        }
    } else {
        const slice_t slice = ring_memory(bytes.size(), 4);
        if (slice.data == nullptr) {
            return false;
        }
        frame.ring_uploads += bytes.size();
        std::memcpy(slice.data, bytes.data(), bytes.size());
        std::vector<VkBufferCopy> moved(regions.begin(), regions.end());
        for (VkBufferCopy& region : moved) {
            region.srcOffset += slice.offset;
        }
        VkCommandBuffer commands = upload_commands();
        buffer_barrier(commands, buffer.buffer, readers, 0, transfer, transfer_write);
        vkCmdCopyBuffer(commands, slice.buffer, buffer.buffer,
                        static_cast<std::uint32_t>(moved.size()), moved.data());
        buffer_barrier(commands, buffer.buffer, transfer, transfer_write, readers, reads);
    }
    ++writes;
    count_upload(bytes.size());
    return true;
}

bool write_buffer(const buffer_t& buffer, VkDeviceSize offset, std::span<const std::byte> bytes) {
    if (bytes.empty() || offset > buffer.size || bytes.size() > buffer.size - offset) {
        if (device() == nullptr || buffer.buffer == VK_NULL_HANDLE) {
            return fail("there's no such buffer");
        }
        return fail(std::format("{} bytes at {} aren't in a buffer of {}", bytes.size(), offset,
                                buffer.size));
    }
    const std::array regions{ VkBufferCopy{ .dstOffset = offset, .size = bytes.size() } };
    return write_buffer_regions(buffer, bytes, regions);
}

std::uint64_t staging_writes() {
    return writes;
}

std::uint64_t buffers_made() {
    return buffers_made_count;
}

std::vector<std::byte> read_buffer(const buffer_t& buffer) {
    if (device() == nullptr || buffer.buffer == VK_NULL_HANDLE) {
        fail("there's no such buffer");
        return {};
    }
    if (!finish_frame()) {
        return {};
    }
    buffer_t host{};
    std::byte* mapped = nullptr;
    if (!make_host_buffer(buffer.size, flag<VkBufferUsageFlags>(VK_BUFFER_USAGE_TRANSFER_DST_BIT),
                          true, host, mapped)) {
        return {};
    }
    const bool ran = run_now([&](VkCommandBuffer commands) {
        // After what wrote it, which left it for shaders to read, not for this.
        buffer_barrier(commands, buffer.buffer, readers | transfer, reads | transfer_write,
                       transfer, flag<VkAccessFlags2>(VK_ACCESS_2_TRANSFER_READ_BIT));
        const VkBufferCopy region{ .size = buffer.size };
        vkCmdCopyBuffer(commands, buffer.buffer, host.buffer, 1, &region);
        buffer_barrier(commands, host.buffer, transfer, transfer_write,
                       flag<VkPipelineStageFlags2>(VK_PIPELINE_STAGE_2_HOST_BIT),
                       flag<VkAccessFlags2>(VK_ACCESS_2_HOST_READ_BIT));
    });
    std::vector<std::byte> bytes;
    try {
        if (ran) {
            bytes.assign(mapped, mapped + buffer.size);
        }
    } catch (...) {
        vmaDestroyBuffer(device()->allocator, host.buffer, host.memory);
        throw;
    }
    vmaDestroyBuffer(device()->allocator, host.buffer, host.memory);
    return bytes;
}

slice_t frame_memory(VkDeviceSize size, VkDeviceSize alignment) {
    if (device() == nullptr) {
        fail("the GPU hasn't started");
        return {};
    }
    // A lost GPU's frame begins nothing, and its ring grows no more.
    if (lost()) {
        fail_lost();
        return {};
    }
    return unread != nullptr ? unread->give(size, alignment) : ring_memory(size, alignment);
}

unread_frame_memory_t::unread_frame_memory_t() {
    unread = this;
}

unread_frame_memory_t::~unread_frame_memory_t() {
    unread = nullptr;
}

slice_t unread_frame_memory_t::give(VkDeviceSize size, VkDeviceSize alignment) {
    // Where in the last block, whose own start may be at any address.
    const auto aligned_in = [&](const std::vector<std::byte>& block) {
        const auto start = reinterpret_cast<std::uintptr_t>(block.data());
        return static_cast<std::size_t>(((start + m_used + alignment - 1) & ~(alignment - 1)) -
                                        start);
    };
    if (m_blocks.empty() || aligned_in(m_blocks.back()) + size > m_blocks.back().size()) {
        // What's been given of the others stays where it is.
        m_blocks.emplace_back(static_cast<std::size_t>(std::max(least_ring, size + alignment)));
        m_used = 0;
    }
    std::vector<std::byte>& block = m_blocks.back();
    const std::size_t start = aligned_in(block);
    m_used = start + static_cast<std::size_t>(size);
    m_given = ((m_given + alignment - 1) & ~(alignment - 1)) + size;
    std::byte* data = block.data() + start;
    return { .address = reinterpret_cast<std::uintptr_t>(data), .data = data };
}

bool reserve_frame_memory(VkDeviceSize size) {
    if (device() == nullptr) {
        return fail("the GPU hasn't started");
    }
    if (lost()) {
        return fail_lost();
    }
    return grow_rings(recording_frame(), std::bit_ceil(std::max(least_ring, size)));
}

} // namespace fbe::gpu
