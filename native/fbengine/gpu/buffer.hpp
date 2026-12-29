#pragma once

// Buffers on the GPU, for vertices, indices, uniforms, and storage: written through the frame's
// uploads and freed once the GPU's done with the frame; and a ring a frame in flight of
// host-visible memory, for what's written every frame, as 2D's batches. Shaders read them through
// their addresses, given in push constants.

#include "gpu/vulkan.hpp"

#include <cstddef>
#include <span>
#include <vector>

namespace fbe::gpu {

/// A buffer `size` bytes on the GPU, zeroed, read as `usage` says, any of VERTEX_BUFFER,
/// INDEX_BUFFER, UNIFORM_BUFFER, and STORAGE_BUFFER, and by its address; an empty one, with
/// fbe_error's why, if it can't be made.
buffer_t make_buffer(VkDeviceSize size, VkBufferUsageFlags usage);

/// Frees a buffer once the GPU's done with the frame being recorded, and empties it.
void free_buffer(buffer_t& buffer);

/// Writes `bytes` into a buffer at `offset` in the frame's uploads, so every draw of the frame
/// reads them, those recorded before too: through its ring, or, past the first 8 MB a frame writes,
/// through staging, 64 MB of which at a time is submitted ahead of the frame and freed as the GPU's
/// done with it, never more than 128 MB at once. Nothing that upload_commands gave is held across
/// it. False, with fbe_error's why, if they're not in it, or there's no room to stage them, and
/// then some of them may have been written.
bool write_buffer(const buffer_t& buffer, VkDeviceSize offset, std::span<const std::byte> bytes);

/// Writes `bytes` into a buffer as `regions` say, whose sources are offsets into `bytes` and whose
/// destinations don't overlap, staged as one and with one barrier around them all.
bool write_buffer_regions(const buffer_t& buffer, std::span<const std::byte> bytes,
                          std::span<const VkBufferCopy> regions);

/// How many writes there have been, for tests.
std::uint64_t staging_writes();

/// How many buffers have been made, the rings' and those writes stage through among them, for
/// tests.
std::uint64_t buffers_made();

/// A buffer's bytes, read back after what the frame's recorded so far; empty, with fbe_error's
/// why, if they can't be.
std::vector<std::byte> read_buffer(const buffer_t& buffer);

/// Space in the frame's ring: its buffer, where in it, its address there, and where the CPU
/// writes it.
struct slice_t {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize offset = 0;
    VkDeviceAddress address = 0;
    std::byte* data = nullptr;
};

/// `size` bytes of the frame's ring, at an offset `alignment` divides (a power of two), which the
/// CPU writes through `data` before the frame's submitted and the GPU reads in the frame, as
/// vertices, indices, uniforms, or storage: what's written every frame. They're the frame's until
/// the GPU's done with it; each frame in flight has a ring of its own, which grows as a frame
/// needs. An empty slice, with fbe_error's why, if there's no memory for it.
slice_t frame_memory(VkDeviceSize size, VkDeviceSize alignment);

/// While there's one, frame_memory gives the CPU's own memory, in no buffer and at an address the
/// GPU can't read, for what works out a frame's draws and draws none of them, as a camera's Prepare
/// does: however many run in a frame, they take none of its ring but for what buffers they write.
/// It's freed as this goes, so nothing that's given is kept, nor drawn with. One at a time.
class unread_frame_memory_t {
public:
    unread_frame_memory_t();
    ~unread_frame_memory_t();
    unread_frame_memory_t(const unread_frame_memory_t&) = delete;
    unread_frame_memory_t& operator=(const unread_frame_memory_t&) = delete;
    unread_frame_memory_t(unread_frame_memory_t&&) = delete;
    unread_frame_memory_t& operator=(unread_frame_memory_t&&) = delete;

    /// How much of a ring what it's given would take.
    [[nodiscard]] VkDeviceSize given() const {
        return m_given;
    }

private:
    friend slice_t frame_memory(VkDeviceSize size, VkDeviceSize alignment);

    slice_t give(VkDeviceSize size, VkDeviceSize alignment);

    std::vector<std::vector<std::byte>> m_blocks;
    /// How much of the last block's given.
    std::size_t m_used = 0;
    VkDeviceSize m_given = 0;
};

/// Has each frame's ring hold `size` bytes at least, so a frame that needs that much makes none as
/// it draws. False, with fbe_error's why, if there's no memory for it.
bool reserve_frame_memory(VkDeviceSize size);

} // namespace fbe::gpu
