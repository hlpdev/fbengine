// Sounds: fbe_sound_load decodes a whole sound with miniaudio's decoders, into 32-bit floats at
// its own rate and channels, which the channels playing it resample to the mix's; fbe_sound_stream
// keeps its file, which each channel playing it decodes as it plays; fbe_sound_open_feed makes a
// ring buffer, which the game fills and its one channel plays from. A streamed sound keeps the
// decoders its channels are done with, so a play opens none. fbe_sound_begin_decode and its
// fellows decode on any thread, as a worker can, for the main thread to take.

#include "sound/sound.hpp"

#include "audio/mixer.hpp"
#include "audio/pool.hpp"
#include "channel/voices.hpp"
#include "emitter/emitters.hpp"
#include "fbengine_audio.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace {

/// The most channels a sound has, as the mix.
constexpr ma_uint32 most_channels = 8;
/// The rates a sound can be at, the mix's: a file's that says another is corrupt.
constexpr ma_uint32 slowest = ma_standard_sample_rate_min;
constexpr ma_uint32 fastest = ma_standard_sample_rate_max;
/// How many frames a decode reads at a time, whatever the file says, as miniaudio's readers take
/// a count of samples as an int.
constexpr ma_uint64 chunk = 4096;
/// The most frames a decode makes room for before it's read them, whatever the file says it has.
constexpr ma_uint64 first_room = ma_uint64{ 1 } << 20U;
/// The most frames a byte of a sound file decodes to, more than any format's silence does; a file
/// that says it has more is lying, and its frames are counted instead.
constexpr ma_uint64 most_frames_a_byte = 4096;
/// The most seconds a fed sound holds unplayed.
constexpr std::int64_t most_fed_seconds = 60;
/// The most decoders a streamed sound keeps that no channel reads from: as many as play it at
/// once, as a game's sounds seldom are more.
constexpr std::size_t most_spares = 4;

/// How many decoders of streamed sounds have been opened, on any thread.
std::atomic<std::int64_t> opened = 0;

/// What a sound handle holds: its share of the sound.
struct sound_t {
    std::shared_ptr<const fbe::audio::sound_data_t> data;
};

/// The sounds, made once and never let go, so a Sound an FB program lets go as it ends finds them.
fbe::audio::pool_t<sound_t>& sounds() {
    static auto* made = new fbe::audio::pool_t<sound_t>(fbe::audio::kind_t::SOUND);
    return *made;
}

/// A decoder over bytes in memory, let go however decoding ends.
struct decoder_t {
    ma_decoder decoder;
    bool open = false;

    decoder_t() = default;
    decoder_t(const decoder_t&) = delete;
    decoder_t& operator=(const decoder_t&) = delete;
    decoder_t(decoder_t&&) = delete;
    decoder_t& operator=(decoder_t&&) = delete;

    ~decoder_t() {
        if (open) {
            ma_decoder_uninit(&decoder);
        }
    }
};

/// Opens `decoder` over the `size` bytes at `data`; false, with fbe_audio_error's message, if they
/// aren't a sound.
bool open(decoder_t& decoder, const std::uint8_t* data, std::int64_t size) {
    if (data == nullptr || size <= 0) {
        return fbe::audio::fail("there are no bytes to read a sound from");
    }
    const ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 0, 0);
    const ma_result result =
        ma_decoder_init_memory(data, static_cast<std::size_t>(size), &config, &decoder.decoder);
    if (result != MA_SUCCESS) {
        return fbe::audio::fail(
            "couldn't read the sound: it isn't WAV, FLAC, Ogg Vorbis, or MP3, or it's corrupt");
    }
    decoder.open = true;
    return true;
}

/// A sound's rate and channels, from its decoder, or null, with fbe_audio_error's message, for
/// one with too many channels or a rate out of range.
std::unique_ptr<fbe::audio::sound_data_t> describe(ma_decoder& decoder) {
    auto data = std::make_unique<fbe::audio::sound_data_t>();
    ma_format format = ma_format_unknown;
    const ma_result result = ma_decoder_get_data_format(
        &decoder, &format, &data->channels, &data->sample_rate, data->map.data(), data->map.size());
    if (result != MA_SUCCESS) {
        fbe::audio::fail_ma("couldn't read the sound", result);
        return nullptr;
    }
    if (data->channels == 0 || data->channels > most_channels) {
        fbe::audio::fail(
            std::format("a sound has 1 to {} channels, not {}", most_channels, data->channels));
        return nullptr;
    }
    if (data->sample_rate < slowest || data->sample_rate > fastest) {
        fbe::audio::fail(std::format("a sound's sample rate is {} to {} Hz, not {}", slowest,
                                     fastest, data->sample_rate));
        return nullptr;
    }
    return data;
}

/// Every frame `decoder` has, or null, with fbe_audio_error's message. The room it makes grows as
/// it reads, never from the length a file says, which a corrupt one makes up.
std::unique_ptr<fbe::audio::sound_data_t> decode(ma_decoder& decoder) {
    std::unique_ptr<fbe::audio::sound_data_t> data = describe(decoder);
    if (data == nullptr) {
        return nullptr;
    }

    ma_uint64 length = 0;
    if (ma_decoder_get_length_in_pcm_frames(&decoder, &length) != MA_SUCCESS) {
        length = 0;
    }
    const std::size_t channels = data->channels;
    data->samples.reserve(static_cast<std::size_t>(std::min(length, first_room)) * channels);
    ma_uint64 frames = 0;
    for (;;) {
        data->samples.resize((frames + chunk) * channels);
        ma_uint64 read = 0;
        const ma_result result =
            ma_decoder_read_pcm_frames(&decoder, &data->samples[frames * channels], chunk, &read);
        frames += read;
        if (result == MA_AT_END || read == 0) {
            break;
        }
        if (result != MA_SUCCESS) {
            fbe::audio::fail_ma("couldn't decode the sound", result);
            return nullptr;
        }
    }
    if (frames == 0) {
        fbe::audio::fail("the sound has no frames");
        return nullptr;
    }
    data->samples.resize(frames * channels);
    data->samples.shrink_to_fit();
    data->frames = frames;
    return data;
}

/// How many frames `decoder`, over `size` bytes, has: what it says, if that's a length its bytes
/// could have, or what it reads, up to the most they could.
ma_uint64 count_frames(ma_decoder& decoder, std::uint32_t channels, std::int64_t size) {
    const ma_uint64 most = static_cast<ma_uint64>(size) * most_frames_a_byte;
    ma_uint64 frames = 0;
    if (ma_decoder_get_length_in_pcm_frames(&decoder, &frames) == MA_SUCCESS && frames != 0 &&
        frames <= most) {
        return frames;
    }
    if (ma_decoder_seek_to_pcm_frame(&decoder, 0) != MA_SUCCESS) {
        return 0;
    }
    frames = 0;
    std::vector<float> scratch(chunk * channels);
    ma_uint64 read = 0;
    do {
        read = 0;
        ma_decoder_read_pcm_frames(&decoder, scratch.data(), chunk, &read);
        frames += read;
    } while (read != 0 && frames <= most);
    return frames;
}

/// A decoder opened over a streamed sound's file, or null, with fbe_audio_error's message.
std::unique_ptr<fbe::audio::stream_decoder_t> open_stream(const std::vector<std::uint8_t>& file) {
    auto made = std::make_unique<fbe::audio::stream_decoder_t>();
    const ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 0, 0);
    const ma_result result =
        ma_decoder_init_memory(file.data(), file.size(), &config, &made->decoder);
    if (result != MA_SUCCESS) {
        fbe::audio::fail_ma("couldn't play the sound", result);
        return nullptr;
    }
    made->open = true;
    opened.fetch_add(1, std::memory_order_relaxed);
    return made;
}

/// The sound of the `size` bytes at `data`: decoded whole, or, `streamed`, a copy of them kept
/// with a decoder open over it, its first channel's; or null, with fbe_audio_error's message.
/// Any thread's.
std::unique_ptr<fbe::audio::sound_data_t> made_sound(const std::uint8_t* data, std::int64_t size,
                                                     bool streamed) {
    if (!streamed) {
        decoder_t decoder;
        if (!open(decoder, data, size)) {
            return nullptr;
        }
        return decode(decoder.decoder);
    }
    if (data == nullptr || size <= 0) {
        fbe::audio::fail("there are no bytes to read a sound from");
        return nullptr;
    }
    std::vector<std::uint8_t> file(data, data + size);
    std::unique_ptr<fbe::audio::stream_decoder_t> first = open_stream(file);
    if (first == nullptr) {
        fbe::audio::fail(
            "couldn't read the sound: it isn't WAV, FLAC, Ogg Vorbis, or MP3, or it's corrupt");
        return nullptr;
    }
    std::unique_ptr<fbe::audio::sound_data_t> made = describe(first->decoder);
    if (made == nullptr) {
        return nullptr;
    }
    made->frames = count_frames(first->decoder, made->channels, size);
    if (made->frames == 0) {
        fbe::audio::fail("the sound has no frames");
        return nullptr;
    }
    // The file's bytes don't move as it goes into the sound, which the decoder reads.
    made->encoded = std::move(file);
    made->give_back(std::move(first));
    return made;
}

/// A decode on any thread, for the main thread to take: the bytes it's given, until it's run, and
/// the sound it made, or why it couldn't.
struct decode_t {
    std::mutex lock;
    std::vector<std::uint8_t> bytes;
    bool streamed = false;
    bool ran = false;
    std::unique_ptr<fbe::audio::sound_data_t> made;
    std::string error;
};

/// The decodes, by handle, of any thread; made once and never let go, as the sounds are.
struct decodes_t {
    std::mutex lock;
    std::uint64_t last = 0;
    std::map<std::uint64_t, std::unique_ptr<decode_t>> by_handle;
};

decodes_t& decodes() {
    static auto* made = new decodes_t();
    return *made;
}

/// The decode `handle` is for, or null. One a thread runs isn't freed meanwhile, as the main
/// thread frees it only once it's done.
decode_t* find_decode(std::uint64_t handle) {
    decodes_t& all = decodes();
    const std::scoped_lock lock(all.lock);
    const auto at = all.by_handle.find(handle);
    return at != all.by_handle.end() ? at->second.get() : nullptr;
}

/// Fails, for fbe_audio_error, a call that ran out of memory, and gives 0.
std::uint64_t out_of_memory() {
    fbe::audio::out_of_memory();
    return 0;
}

} // namespace

namespace fbe::audio {

std::unique_ptr<stream_decoder_t> sound_data_t::take_spare() const {
    const std::scoped_lock lock(spare_lock);
    if (spares.empty()) {
        return nullptr;
    }
    std::unique_ptr<stream_decoder_t> spare = std::move(spares.back());
    spares.pop_back();
    return spare;
}

std::unique_ptr<stream_decoder_t> sound_data_t::open_decoder() const {
    return open_stream(encoded);
}

void sound_data_t::give_back(std::unique_ptr<stream_decoder_t> decoder) const {
    if (ma_decoder_seek_to_pcm_frame(&decoder->decoder, 0) != MA_SUCCESS) {
        return;
    }
    const std::scoped_lock lock(spare_lock);
    if (spares.size() < most_spares) {
        spares.push_back(std::move(decoder));
    }
}

std::shared_ptr<const sound_data_t> find_sound(std::uint64_t sound) {
    const sound_t* found = sounds().find(sound);
    return found != nullptr ? found->data : nullptr;
}

} // namespace fbe::audio

extern "C" {

// A file's bytes, read at their word, can ask for more memory than there is, which fails here
// rather than through the C API.
FBE_AUDIO_API uint64_t fbe_sound_load(const uint8_t* data, int64_t size) try {
    std::unique_ptr<fbe::audio::sound_data_t> made = made_sound(data, size, false);
    return made != nullptr ? sounds().add(std::make_unique<sound_t>(std::move(made))) : 0;
} catch (const std::bad_alloc&) {
    return out_of_memory();
}

FBE_AUDIO_API uint64_t fbe_sound_stream(const uint8_t* data, int64_t size) try {
    std::unique_ptr<fbe::audio::sound_data_t> made = made_sound(data, size, true);
    return made != nullptr ? sounds().add(std::make_unique<sound_t>(std::move(made))) : 0;
} catch (const std::bad_alloc&) {
    return out_of_memory();
}

FBE_AUDIO_API int64_t fbe_sound_decoders_opened(void) {
    return opened.load(std::memory_order_relaxed);
}

FBE_AUDIO_API uint64_t fbe_sound_begin_decode(const uint8_t* data, int64_t size,
                                              bool streamed) try {
    if (data == nullptr || size <= 0) {
        fbe::audio::fail("there are no bytes to read a sound from");
        return 0;
    }
    auto decode = std::make_unique<decode_t>();
    decode->bytes.assign(data, data + size);
    decode->streamed = streamed;
    decodes_t& all = decodes();
    const std::scoped_lock lock(all.lock);
    const std::uint64_t handle = ++all.last;
    all.by_handle.emplace(handle, std::move(decode));
    return handle;
} catch (const std::bad_alloc&) {
    return out_of_memory();
}

FBE_AUDIO_API bool fbe_sound_run_decode(uint64_t decode) {
    decode_t* found = find_decode(decode);
    if (found == nullptr) {
        return fbe::audio::fail("the decode was freed, or taken");
    }
    // Run once, by one thread: another run gives what the first did.
    const std::scoped_lock lock(found->lock);
    if (!found->ran) {
        found->ran = true;
        try {
            found->made =
                made_sound(found->bytes.data(), static_cast<std::int64_t>(found->bytes.size()),
                           found->streamed);
            if (found->made == nullptr) {
                found->error = fbe_audio_error();
            }
        } catch (const std::bad_alloc&) {
            found->error = "out of memory";
        }
        std::vector<std::uint8_t>().swap(found->bytes);
    }
    return found->made != nullptr;
}

FBE_AUDIO_API const char* fbe_sound_decode_error(uint64_t decode) {
    decode_t* found = find_decode(decode);
    if (found == nullptr) {
        return "";
    }
    const std::scoped_lock lock(found->lock);
    return found->error.c_str();
}

FBE_AUDIO_API uint64_t fbe_sound_take_decode(uint64_t decode) try {
    decode_t* found = find_decode(decode);
    if (found == nullptr) {
        fbe::audio::fail("the decode was freed, or taken");
        return 0;
    }
    std::unique_ptr<fbe::audio::sound_data_t> made;
    {
        const std::scoped_lock lock(found->lock);
        if (!found->ran || found->made == nullptr) {
            fbe::audio::fail(found->ran ? found->error : "the decode hasn't run");
            return 0;
        }
        made = std::move(found->made);
    }
    const std::uint64_t sound = sounds().add(std::make_unique<sound_t>(std::move(made)));
    fbe_sound_free_decode(decode);
    return sound;
} catch (const std::bad_alloc&) {
    return out_of_memory();
}

FBE_AUDIO_API void fbe_sound_free_decode(uint64_t decode) {
    std::unique_ptr<decode_t> gone;
    decodes_t& all = decodes();
    const std::scoped_lock lock(all.lock);
    const auto at = all.by_handle.find(decode);
    if (at != all.by_handle.end()) {
        gone = std::move(at->second);
        all.by_handle.erase(at);
    }
}

FBE_AUDIO_API uint64_t fbe_sound_open_feed(int32_t sample_rate, int32_t channels, int32_t room,
                                           int32_t buffered) try {
    if (std::cmp_less(sample_rate, slowest) || std::cmp_greater(sample_rate, fastest)) {
        fbe::audio::fail(std::format("a sound's sample rate is {} to {} Hz, not {}", slowest,
                                     fastest, sample_rate));
        return 0;
    }
    if (channels < 1 || std::cmp_greater(channels, most_channels)) {
        fbe::audio::fail(
            std::format("a sound has 1 to {} channels, not {}", most_channels, channels));
        return 0;
    }
    const std::int64_t most = most_fed_seconds * sample_rate;
    if (room < 1 || room > most) {
        fbe::audio::fail(std::format("a fed sound holds 1 to {} frames, {} seconds, not {}", most,
                                     most_fed_seconds, room));
        return 0;
    }
    if (buffered < 0 || buffered > room) {
        fbe::audio::fail(
            std::format("a fed sound buffers 0 to the {} frames it holds, not {}", room, buffered));
        return 0;
    }
    auto data = std::make_unique<fbe::audio::sound_data_t>();
    data->channels = static_cast<std::uint32_t>(channels);
    data->sample_rate = static_cast<std::uint32_t>(sample_rate);
    data->feed = std::make_shared<fbe::audio::feed_t>();
    const ma_result result =
        ma_pcm_rb_init(ma_format_f32, data->channels, static_cast<ma_uint32>(room), nullptr,
                       nullptr, &data->feed->ring);
    if (result != MA_SUCCESS) {
        fbe::audio::fail_ma("couldn't make a fed sound", result);
        return 0;
    }
    data->feed->has_ring = true;
    data->feed->buffered = static_cast<std::uint32_t>(buffered);
    return sounds().add(std::make_unique<sound_t>(std::move(data)));
} catch (const std::bad_alloc&) {
    return out_of_memory();
}

FBE_AUDIO_API int32_t fbe_sound_feed(uint64_t sound, const float* samples, int32_t frames) {
    const sound_t* found = sounds().find(sound);
    if (found == nullptr || !found->data->fed()) {
        fbe::audio::fail(found == nullptr ? "the sound was freed" : "the sound isn't a fed one");
        return -1;
    }
    if (frames < 0 || (samples == nullptr && frames > 0)) {
        fbe::audio::fail(std::format("a feed is 0 frames or more, not {}", frames));
        return -1;
    }
    fbe::audio::feed_t& feed = *found->data->feed;
    const std::size_t channels = found->data->channels;
    std::int32_t done = 0;
    while (done < frames) {
        auto count = static_cast<ma_uint32>(frames - done);
        void* room = nullptr;
        if (ma_pcm_rb_acquire_write(&feed.ring, &count, &room) != MA_SUCCESS || count == 0) {
            break;
        }
        std::copy_n(samples + (static_cast<std::size_t>(done) * channels), count * channels,
                    static_cast<float*>(room));
        ma_pcm_rb_commit_write(&feed.ring, count);
        done += static_cast<std::int32_t>(count);
    }
    return done;
}

FBE_AUDIO_API bool fbe_sound_fed(uint64_t sound) {
    const sound_t* found = sounds().find(sound);
    return found != nullptr && found->data->fed();
}

FBE_AUDIO_API int32_t fbe_sound_queued(uint64_t sound) {
    const sound_t* found = sounds().find(sound);
    if (found == nullptr || !found->data->fed()) {
        return 0;
    }
    return static_cast<int32_t>(ma_pcm_rb_available_read(&found->data->feed->ring));
}

FBE_AUDIO_API bool fbe_sound_streamed(uint64_t sound) {
    const sound_t* found = sounds().find(sound);
    return found != nullptr && found->data->streamed();
}

FBE_AUDIO_API void fbe_sound_free(uint64_t sound) {
    sounds().remove(sound);
}

FBE_AUDIO_API int32_t fbe_sound_count(void) {
    return static_cast<int32_t>(sounds().count());
}

FBE_AUDIO_API int32_t fbe_sound_sample_rate(uint64_t sound) {
    const sound_t* found = sounds().find(sound);
    return found != nullptr ? static_cast<int32_t>(found->data->sample_rate) : 0;
}

FBE_AUDIO_API int32_t fbe_sound_channels(uint64_t sound) {
    const sound_t* found = sounds().find(sound);
    return found != nullptr ? static_cast<int32_t>(found->data->channels) : 0;
}

FBE_AUDIO_API int64_t fbe_sound_frames(uint64_t sound) {
    const sound_t* found = sounds().find(sound);
    return found != nullptr ? static_cast<int64_t>(found->data->frames) : 0;
}

FBE_AUDIO_API uint64_t fbe_sound_play(uint64_t sound, float volume, float pan, float pitch,
                                      bool loop, bool paused, double fade_in, uint64_t bus,
                                      uint64_t emitter) try {
    if (!fbe::audio::check_volume(volume) || !fbe::audio::check_pan(pan) ||
        !fbe::audio::check_pitch(pitch)) {
        return 0;
    }
    std::shared_ptr<const fbe::audio::sound_data_t> data = fbe::audio::find_sound(sound);
    if (data == nullptr) {
        fbe::audio::fail("the sound was freed");
        return 0;
    }
    std::shared_ptr<fbe::audio::bus_t> into = fbe::audio::find_bus(bus);
    if (bus != 0 && into == nullptr) {
        fbe::audio::fail("the bus was freed");
        return 0;
    }
    fbe::audio::emitter_t* from = fbe::audio::find_emitter(emitter);
    if (emitter != 0 && from == nullptr) {
        fbe::audio::fail("the emitter was freed");
        return 0;
    }
    const fbe::audio::play_t how = {
        .volume = volume,
        .pan = pan,
        .pitch = pitch,
        .loop = loop,
        .paused = paused,
        .fade_in = fade_in,
        .bus = std::move(into),
        .emitter = from,
    };
    if (from != nullptr) {
        fbe::audio::make_room(*from);
    }
    const std::uint64_t channel = fbe::audio::play(std::move(data), how);
    if (channel != 0 && from != nullptr) {
        fbe::audio::join(*from, channel);
    }
    return channel;
} catch (const std::bad_alloc&) {
    return out_of_memory();
}

} // extern "C"
