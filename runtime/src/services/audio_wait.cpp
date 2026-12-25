// SPDX-License-Identifier: GPL-3.0-or-later
// A sink over the platform's own that has no device yet: while the device does not open (a screen asleep, a headset not connected yet, the
// sound service still starting, nothing plugged in) it takes the frames as the null sink does, with no device clock, and tries again every
// few seconds; from the first open that works it only passes on. What happens to a device that is lost later is the platform sink's to handle.
#include <chrono>
#include <mutex>
#include <utility>

#include "nxrt/audio_sink.h"
#include "nxrt/log.h"

namespace nxrt::audio {
namespace {

using Clock = std::chrono::steady_clock;
constexpr auto kRetry = std::chrono::seconds(3);

class WaitingSink final : public AudioSink {
public:
    explicit WaitingSink(std::shared_ptr<AudioSink> inner) : inner_(std::move(inner)) {}

    // Always true: without a device the frames are taken all the same.
    bool open(uint32_t sample_rate, uint32_t channels) override {
        std::lock_guard<std::mutex> lk(mu_);
        rate_ = sample_rate;
        channels_ = channels;
        try_open();
        if (!ready_) NXLOG_W("audio", "no output device opens: no sound for now, tried again every %d s", static_cast<int>(kRetry.count()));
        return true;
    }

    void close() override {
        std::lock_guard<std::mutex> lk(mu_);
        inner_->close();
        ready_ = false;
        rate_ = 0;
    }

    uint32_t write(const int16_t* pcm, uint32_t frames) override {
        std::lock_guard<std::mutex> lk(mu_);
        if (!ready_ && rate_ && Clock::now() >= next_) {
            try_open();
            if (ready_) NXLOG_I("audio", "an output device opened: sound from here on");
        }
        if (ready_) return inner_->write(pcm, frames);
        skipped_ += frames;
        return frames;
    }

    uint32_t queued_frames() override {
        std::lock_guard<std::mutex> lk(mu_);
        return ready_ ? inner_->queued_frames() : 0;
    }

    bool has_device_clock() const override {
        std::lock_guard<std::mutex> lk(mu_);
        return ready_ && inner_->has_device_clock();
    }

    const char* name() const override { return inner_->name(); }

    SinkStats stats() override {
        std::lock_guard<std::mutex> lk(mu_);
        SinkStats s = inner_->stats();
        s.frames_written += skipped_;
        s.frames_dropped += skipped_;
        return s;
    }

private:
    void try_open() {
        ready_ = inner_->open(rate_, channels_);
        next_ = Clock::now() + kRetry;
    }

    mutable std::mutex mu_;
    std::shared_ptr<AudioSink> inner_;
    bool ready_ = false;
    uint32_t rate_ = 0, channels_ = 0;
    uint64_t skipped_ = 0;   // frames taken with no device
    Clock::time_point next_{};
};

}  // namespace

std::shared_ptr<AudioSink> make_waiting_sink(std::shared_ptr<AudioSink> inner) { return std::make_shared<WaitingSink>(std::move(inner)); }

}  // namespace nxrt::audio
