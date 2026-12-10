// stb_vorbis as native/fbengine_audio/CMakeLists.txt patches it: its CRC table, const and worked
// out there, is what finds a streamed Ogg's pages as it's sought, so a seek in one plays what the
// whole sound decoded in memory does from there.

#include "fbengine_audio.h"
#include "stability.hpp"

#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr std::int32_t rate = 44100;

/// `frames` frames of `sound`, played from `seconds` in on its own.
std::vector<float> from(std::uint64_t sound, double seconds, std::int32_t frames) {
    const std::uint64_t channel = fbe_sound_play(sound, 1.0F, 0.0F, 1.0F, false, false, 0.0, 0, 0);
    REQUIRE(channel != 0);
    REQUIRE(fbe_channel_seek(channel, seconds));
    std::vector<float> samples(static_cast<std::size_t>(frames) * 2);
    REQUIRE(fbe_audio_mix(samples.data(), frames));
    fbe_channel_stop(channel);
    // What's stopped ramps out in the next mix, before the next play.
    std::vector<float> after(std::size_t{ 4410 } * 2);
    REQUIRE(fbe_audio_mix(after.data(), 4410));
    return samples;
}

} // namespace

TEST_CASE("a streamed Ogg Vorbis of many pages, sought, plays what it does loaded from there") {
    const std::vector<std::uint8_t> bytes = fbe::tests::read(
        std::filesystem::path(FBE_AUDIO_TEST_CORPUS) / "ogg_vorbis_stereo_44100_small_pages.ogg");
    REQUIRE(!bytes.empty());
    REQUIRE(fbe_audio_start(2, rate, 2, nullptr, 0.0));
    const auto size = static_cast<std::int64_t>(bytes.size());
    const std::uint64_t loaded = fbe_sound_load(bytes.data(), size);
    const std::uint64_t streamed = fbe_sound_stream(bytes.data(), size);
    REQUIRE(loaded != 0);
    REQUIRE(streamed != 0);
    // Into each of its pages, and back.
    for (const double seconds : std::array{ 0.07, 0.015, 0.045, 0.085, 0.03 }) {
        INFO("from " << seconds << " s");
        const std::vector<float> whole = from(loaded, seconds, 512);
        const std::vector<float> paged = from(streamed, seconds, 512);
        float louder = 0.0F;
        float apart = 0.0F;
        for (std::size_t i = 0; i < whole.size(); ++i) {
            louder = std::fmax(louder, std::fabs(whole[i]));
            apart = std::fmax(apart, std::fabs(whole[i] - paged[i]));
        }
        CHECK(louder > 0.1F);
        CHECK(apart < 1e-4F);
    }
    fbe_sound_free(loaded);
    fbe_sound_free(streamed);
    fbe_audio_stop();
}

namespace {

/// `frames` frames of `sound` played from its start on its own, then stopped and ramped out.
std::vector<float> played(std::uint64_t sound, std::int32_t frames) {
    const std::uint64_t channel = fbe_sound_play(sound, 1.0F, 0.0F, 1.0F, false, false, 0.0, 0, 0);
    REQUIRE(channel != 0);
    std::vector<float> samples(static_cast<std::size_t>(frames) * 2);
    REQUIRE(fbe_audio_mix(samples.data(), frames));
    fbe_channel_stop(channel);
    std::vector<float> after(std::size_t{ 4410 } * 2);
    REQUIRE(fbe_audio_mix(after.data(), 4410));
    return samples;
}

std::vector<std::uint8_t> corpus(const char* name) {
    std::vector<std::uint8_t> bytes =
        fbe::tests::read(std::filesystem::path(FBE_AUDIO_TEST_CORPUS) / name);
    REQUIRE(!bytes.empty());
    return bytes;
}

} // namespace

// Opening an Ogg Vorbis's decoder reads its codebooks, a quarter of a millisecond of the main
// thread's, which a game that plays its streamed sounds often paid at every play.
TEST_CASE("a streamed sound's plays one after another open no decoder, each from its start") {
    const std::vector<std::uint8_t> bytes = corpus("ogg_vorbis_stereo_44100_q6.ogg");
    REQUIRE(fbe_audio_start(2, rate, 2, nullptr, 0.0));
    const std::int64_t before = fbe_sound_decoders_opened();
    const std::uint64_t streamed =
        fbe_sound_stream(bytes.data(), static_cast<std::int64_t>(bytes.size()));
    REQUIRE(streamed != 0);
    // Its own, as it's made, which its first play takes.
    CHECK(fbe_sound_decoders_opened() == before + 1);
    const std::vector<float> first = played(streamed, 2048);
    for (int play = 0; play < 5; ++play) {
        CHECK(played(streamed, 2048) == first);
    }
    CHECK(fbe_sound_decoders_opened() == before + 1);
    // Two at once need another, which the second opens as it's first mixed, not as it's played,
    // and both give back.
    const std::uint64_t one = fbe_sound_play(streamed, 1.0F, 0.0F, 1.0F, false, false, 0.0, 0, 0);
    const std::uint64_t two = fbe_sound_play(streamed, 1.0F, 0.0F, 1.0F, false, false, 0.0, 0, 0);
    REQUIRE((one != 0 && two != 0));
    CHECK(fbe_sound_decoders_opened() == before + 1);
    std::vector<float> after(std::size_t{ 4410 } * 2);
    REQUIRE(fbe_audio_mix(after.data(), 4410));
    CHECK(fbe_sound_decoders_opened() == before + 2);
    fbe_channel_stop(one);
    fbe_channel_stop(two);
    REQUIRE(fbe_audio_mix(after.data(), 4410));
    CHECK(played(streamed, 2048) == first);
    CHECK(fbe_sound_decoders_opened() == before + 2);
    fbe_sound_free(streamed);
    fbe_audio_stop();
}

TEST_CASE("a sound decoded on another thread is the one decoded on the main thread") {
    const std::vector<std::uint8_t> bytes = corpus("ogg_vorbis_stereo_44100_q6.ogg");
    const auto size = static_cast<std::int64_t>(bytes.size());
    REQUIRE(fbe_audio_start(2, rate, 2, nullptr, 0.0));
    const std::uint64_t loaded = fbe_sound_load(bytes.data(), size);
    REQUIRE(loaded != 0);
    for (const bool streamed : { false, true }) {
        INFO("streamed " << streamed);
        const std::uint64_t decode = fbe_sound_begin_decode(bytes.data(), size, streamed);
        REQUIRE(decode != 0);
        // Not run yet, there's nothing to take.
        CHECK(fbe_sound_take_decode(decode) == 0);
        bool made = false;
        std::thread([&] { made = fbe_sound_run_decode(decode); }).join();
        CHECK(made);
        CHECK(std::string(fbe_sound_decode_error(decode)).empty());
        const std::uint64_t sound = fbe_sound_take_decode(decode);
        REQUIRE(sound != 0);
        CHECK(fbe_sound_streamed(sound) == streamed);
        CHECK(fbe_sound_frames(sound) == fbe_sound_frames(loaded));
        const std::vector<float> theirs = played(sound, 2048);
        const std::vector<float> ours = played(loaded, 2048);
        float apart = 0.0F;
        for (std::size_t i = 0; i < ours.size(); ++i) {
            apart = std::fmax(apart, std::fabs(ours[i] - theirs[i]));
        }
        CHECK(apart < 1e-4F);
        // Taken, it's gone.
        CHECK(fbe_sound_take_decode(decode) == 0);
        fbe_sound_free(sound);
    }
    // What isn't a sound says why, and makes none.
    const std::vector<std::uint8_t> junk(64, 7);
    const std::uint64_t decode =
        fbe_sound_begin_decode(junk.data(), static_cast<std::int64_t>(junk.size()), true);
    REQUIRE(decode != 0);
    bool made = true;
    std::thread([&] { made = fbe_sound_run_decode(decode); }).join();
    CHECK_FALSE(made);
    CHECK_FALSE(std::string(fbe_sound_decode_error(decode)).empty());
    CHECK(fbe_sound_take_decode(decode) == 0);
    fbe_sound_free_decode(decode);
    CHECK(fbe_sound_begin_decode(nullptr, 0, false) == 0);
    fbe_sound_free(loaded);
    fbe_audio_stop();
}
