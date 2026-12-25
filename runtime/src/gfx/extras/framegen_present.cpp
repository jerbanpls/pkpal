// SPDX-License-Identifier: GPL-3.0-or-later
// Frame generation on Android (framegen.h): the frames. One real frame goes like this:
//
//   render thread, end_frame   the finished picture is copied into a shared image (in[0] and in[1] in turn), the overlay is drawn on the
//                              swapchain image as always; a swapchain image is taken for each frame to generate and its commands are
//                              recorded: copy of the shared output, the overlay again
//   where frames are submitted the real frame's submission signals a sync file for the library, the library submits its work on its own
//                              device and answers with one sync file per generated frame, the commands above wait for those; then the
//                              generated frames are presented in order and the real one after them
//
// The screen shows them at even steps through VK_GOOGLE_display_timing: the real frame is held back until its generated ones have had
// their time, which is the delay frame generation costs.
#if defined(__ANDROID__)
#include "framegen_internal.h"

#include <linux/sync_file.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <deque>
#include <iterator>
#include <mutex>
#include <utility>
#include <vector>

#include "nxrt/log.h"

namespace nxrt::extras::framegen {
namespace {

constexpr int64_t kMs = 1000 * 1000;
constexpr int64_t kLongestGap = 100 * kMs;      // real frames further apart than this are a pause: nothing is put between them
constexpr int kHistory = 3;                     // real frames the models take in before their first generated one

int64_t mono_ns() {                             // the clock of VK_GOOGLE_display_timing and of sync files
    timespec t = {};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<int64_t>(t.tv_sec) * 1000000000 + t.tv_nsec;
}

// When a sync file signalled: 0 not yet, -1 unknown.
int64_t signalled_ns(int fd) {
    sync_fence_info fence = {};
    sync_file_info info = {};
    info.num_fences = 1;
    info.sync_fence_info = reinterpret_cast<uint64_t>(&fence);
    if (ioctl(fd, SYNC_IOC_FILE_INFO, &info) != 0) return -1;
    if (info.status == 0) return 0;
    return info.status > 0 && info.num_fences >= 1 ? static_cast<int64_t>(fence.timestamp_ns) : -1;
}

void close_fd(int* fd) {
    if (*fd >= 0) close(*fd);
    *fd = -1;
}

struct Use {
    VkImageLayout layout;
    VkPipelineStageFlags2 stage;
    VkAccessFlags2 access;
    uint32_t family = VK_QUEUE_FAMILY_IGNORED;
};
constexpr Use kNew = {VK_IMAGE_LAYOUT_UNDEFINED, VK_PIPELINE_STAGE_2_TRANSFER_BIT, 0};   // contents not needed; after the transfer-stage waits
constexpr Use kCopyFrom = {VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
constexpr Use kCopyTo = {VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT};
constexpr Use kDraw = {VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                       VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT};
constexpr Use kShow = {VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_PIPELINE_STAGE_2_NONE, 0};
// with the library's device: the layout and owner both sides hand over in
constexpr Use kGiven = {VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_TRANSFER_BIT, 0, VK_QUEUE_FAMILY_EXTERNAL};

VkImageMemoryBarrier2 change(VkImage image, Use from, Use to, uint32_t ours) {
    VkImageMemoryBarrier2 b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = from.stage;
    b.srcAccessMask = from.access;
    b.dstStageMask = to.stage;
    b.dstAccessMask = to.access;
    b.oldLayout = from.layout;
    b.newLayout = to.layout;
    const bool owner = from.family != to.family;
    b.srcQueueFamilyIndex = !owner ? VK_QUEUE_FAMILY_IGNORED : from.family == VK_QUEUE_FAMILY_IGNORED ? ours : from.family;
    b.dstQueueFamilyIndex = !owner ? VK_QUEUE_FAMILY_IGNORED : to.family == VK_QUEUE_FAMILY_IGNORED ? ours : to.family;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return b;
}
void barriers(VkCommandBuffer cmd, const std::vector<VkImageMemoryBarrier2>& list) {
    VkDependencyInfo di = {VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = static_cast<uint32_t>(list.size());
    di.pImageMemoryBarriers = list.data();
    vkCmdPipelineBarrier2(cmd, &di);
}
void copy(VkCommandBuffer cmd, VkImage from, VkImage to, VkExtent2D e) {
    VkImageCopy r = {};
    r.srcSubresource = r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.extent = {e.width, e.height, 1};
    vkCmdCopyImage(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
}

// When each frame is shown. The base is the moment the first frame of a batch can be on the screen: the submission plus the measured time to
// the library's last output plus the time the system's compositor needs after that, moving at the real frames' own pace so that single slow
// frames do not shake it. Without the compositor's part the first frame came a refresh late: with a refresh for each frame (3x on a 120 Hz
// screen) it then met the second one, and Android dropped it.
class Pace {
public:
    void reset() { last_ = 0; base_ = 0; }
    void ready_after(int64_t ns) {
        if (ns <= 0 || ns > kLongestGap) return;
        follow(&lag_, ns);
    }
    void shown_after(int64_t ns) {                  // from the library's last output to the earliest the screen could show it
        if (ns > 0 && ns <= kLongestGap) follow(&compose_, ns);
    }
    // A real frame submitted now. False: it follows a pause (nothing goes before it).
    bool frame(int64_t now) {
        const int64_t gap = last_ ? now - last_ : 0;
        last_ = now;
        if (gap <= 0 || gap > kLongestGap) {
            period_ = base_ = 0;
            return false;
        }
        const double g = static_cast<double>(gap);
        period_ = period_ <= 0 || g > period_ * 1.8 || g < period_ * 0.55 ? g : period_ + 0.1 * (g - period_);
        const double want = static_cast<double>(now) + lag_ + compose_ + 1.0 * kMs;
        const double next = base_ + period_, off = want - next;
        base_ = base_ <= 0 || std::fabs(off) > period_ * 0.5 ? want : next + 0.1 * off;
        return true;
    }
    int64_t at(uint32_t i, uint32_t count) const { return static_cast<int64_t>(base_ + period_ * i / (count + 1)); }
    int64_t step(uint32_t count) const { return static_cast<int64_t>(period_ / (count + 1)); }
    double lag_ms() const { return lag_ / kMs; }
    double compose_ms() const { return compose_ / kMs; }

private:
    static void follow(double* v, int64_t ns) { *v += (static_cast<double>(ns) > *v ? 0.3 : 0.05) * (static_cast<double>(ns) - *v); }   // up quickly, down slowly

    double lag_ = 12.0 * kMs, compose_ = 0, period_ = 0, base_ = 0;
    int64_t last_ = 0;
};

// Desired times moved to the middle between two refreshes of the screen. A time near a refresh falls before it in one frame and after it
// in the next, and of two frames due at one refresh Android drops the first.
class Refreshes {
public:
    void reset(VkSwapchainKHR sc) { sc_ = sc; phase_ = cycle_ = last_ = 0; asked_ = 0; seen_ = 0; }
    // seen(id, t): a frame that was shown, and the earliest it could have been, on a scale without refreshes
    template <class Seen>
    void update(VkDevice dev, int64_t now, Seen seen) {
        if (!vkGetPastPresentationTimingGOOGLE || !vkGetRefreshCycleDurationGOOGLE) return;
        if (now - asked_ > 1000 * kMs) {                                            // the panel's rate changes with the frame rate vote
            asked_ = now;
            VkRefreshCycleDurationGOOGLE d = {};
            if (vkGetRefreshCycleDurationGOOGLE(dev, sc_, &d) == VK_SUCCESS) cycle_ = static_cast<int64_t>(d.refreshDuration);
        }
        VkPastPresentationTimingGOOGLE past[16];
        uint32_t n = 16;
        const VkResult r = vkGetPastPresentationTimingGOOGLE(dev, sc_, &n, past);
        if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || !n) return;
        phase_ = static_cast<int64_t>(past[n - 1].actualPresentTime);
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t id = past[i].presentID;
            if (seen_ && id > seen_ + 1 && id - seen_ < 16) never_shown_ += id - seen_ - 1;     // Android reports only frames that were on the screen
            seen_ = id;
            seen(id, static_cast<int64_t>(past[i].earliestPresentTime) - static_cast<int64_t>(past[i].presentMargin));
        }
    }
    uint32_t take_never_shown() { return std::exchange(never_shown_, 0u); }
    // t: when the frame is wanted, step: the time between two shown frames
    int64_t place(int64_t t, int64_t step) {
        if (cycle_ < 2 * kMs || cycle_ > 50 * kMs || !phase_) return t;
        const double cycle = static_cast<double>(cycle_);
        const int64_t first = static_cast<int64_t>(std::ceil(static_cast<double>(t - phase_) / cycle - 0.1));   // the first refresh it can make
        int64_t k = first;
        if (last_) {        // evenly after the frame before, up to one refresh later than it could be; one refresh each
            const int64_t before = std::llround(static_cast<double>(last_ - phase_) / cycle);
            k = std::clamp<int64_t>(before + std::max<int64_t>(1, std::llround(static_cast<double>(step) / cycle)), first, first + 1);
            if (k <= before && before - k < 2) k = before + 1;
        }
        last_ = phase_ + k * cycle_;
        return last_ - cycle_ / 2;
    }

private:
    VkSwapchainKHR sc_ = VK_NULL_HANDLE;
    int64_t phase_ = 0, cycle_ = 0, last_ = 0, asked_ = 0;
    uint32_t seen_ = 0, never_shown_ = 0;
};

class AndroidPresenter final : public Presenter {
public:
    AndroidPresenter(gfx::Device& dev, uint32_t slots) : dev_(dev), session_(dev, static_cast<uint32_t>(configured_generated())), slots_(slots) {}
    ~AndroidPresenter() override {          // the GPU is idle
        swapchain_gone();
        for (Slot& s : slots_) destroy_slot(s);
    }

    void refuse(const std::string& why) { session_.fail(why); }
    bool init() {
        for (Slot& s : slots_)
            if (!create_slot(s)) return false;
        return true;
    }

    bool active() const override { return !given_up_ && session_.state() != Session::State::Failed; }
    uint32_t extra_images() const override { return session_.generated() + 1; }
    bool take_rebuild() override {
        const bool ended = session_.state() == Session::State::Failed && !given_up_;
        if (ended) given_up_ = true;
        return std::exchange(rebuild_, false) || ended;
    }

    void swapchain_gone() override {
        for (Slot& s : slots_) {
            if (s.running) vkWaitForFences(dev_.device(), 1, &s.fence, VK_TRUE, UINT64_MAX);
            s.running = false;
            s.active = false;
        }
        close_fd(&batch_fd_);
        for (Watch& w : watch_) close_fd(&w.fd);
        watch_.clear();
        if (session_.state() == Session::State::Ready || session_.state() == Session::State::Failed) session_.drop();
        swapchain_ = VK_NULL_HANDLE;
        usable_ = false;
        restart_history();
    }

    void swapchain_made(VkSwapchainKHR sc, VkFormat format, VkExtent2D extent, bool sdr, bool copy_target, std::vector<Image> images) override {
        swapchain_ = sc;
        extent_ = extent;
        images_ = std::move(images);
        refreshes_.reset(sc);
        usable_ = sdr && copy_target && format == kFormat;
        if (usable_ || !active()) return;
        session_.fail(!sdr ? "it does not work with HDR output (turn HDR off)" : "the screen's picture format does not fit");
    }

    bool copy_real(uint32_t slot, VkCommandBuffer cmd, VkImage image) override {
        Slot& s = slots_[slot];
        s.active = false;
        s.count = 0;
        const uint32_t room = static_cast<uint32_t>(allowed_generated());
        if (!usable_ || !in_gameplay() || !room) { restart_history(); return false; }
        const Session::State st = session_.state();
        if (st == Session::State::Idle) { session_.start(extent_); return false; }
        if (st != Session::State::Ready) return false;
        if (session_.extent().width != extent_.width || session_.extent().height != extent_.height) {   // the screen turned while it started
            session_.drop();
            return false;
        }
        if (s.running) {
            if (vkWaitForFences(dev_.device(), 1, &s.fence, VK_TRUE, 1000ull * 1000 * 1000) != VK_SUCCESS) { session_.fail("the GPU did not finish a generated frame"); return false; }
            s.running = false;
        }
        s.wait = VK_NULL_HANDLE;
        if (batch_fd_ >= 0) {               // the shared image is free once the library is done with the last batch
            if (!import_fd(s.batch_done, &batch_fd_)) { session_.fail("a sync file was refused"); return false; }
            s.wait = s.batch_done;
        }
        s.active = true;
        const uint32_t ours = dev_.queue_family();
        std::vector<VkImageMemoryBarrier2> b;
        if (!shared_given_) {               // the library takes over every shared image, also those nothing was written to yet
            shared_given_ = true;
            b.push_back(change(session_.in[1 - next_in_].image, kNew, kGiven, ours));
            for (uint32_t i = 0; i < session_.generated(); ++i) b.push_back(change(session_.out[i].image, kNew, kGiven, ours));
        }
        const VkImage to = session_.in[next_in_].image;
        next_in_ = 1 - next_in_;
        b.push_back(change(image, kDraw, kCopyFrom, ours));
        b.push_back(change(to, kNew, kCopyTo, ours));
        barriers(cmd, b);
        copy(cmd, image, to, extent_);
        barriers(cmd, {change(image, kCopyFrom, kDraw, ours), change(to, kCopyTo, kGiven, ours)});
        s.want = history_ >= kHistory ? std::min(room, session_.generated()) : 0;
        ++history_;
        return true;
    }

    void record(const gfx::FrameInfo& real, const OverlayHook& overlay) override {
        Slot& s = slots_[real.slot];
        const uint32_t ours = dev_.queue_family();
        vkResetCommandPool(dev_.device(), s.pool, 0);
        for (uint32_t i = 0; i < s.want; ++i) {
            uint32_t index = 0;
            const VkResult r = vkAcquireNextImageKHR(dev_.device(), swapchain_, 50ull * 1000 * 1000, s.acquired[i], VK_NULL_HANDLE, &index);
            dev_.note_result(r, "vkAcquireNextImageKHR (generated)");
            if ((r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) || index >= images_.size()) { ++no_image_; break; }   // fewer this time; the real frame's own calls see a lost surface
            const Image& t = images_[index];
            const VkCommandBuffer cmd = s.cmd[i];
            VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(cmd, &bi);
            const VkImage from = session_.out[i].image;
            barriers(cmd, {change(from, kGiven, kCopyFrom, ours), change(t.image, kNew, kCopyTo, ours)});
            copy(cmd, from, t.image, extent_);
            barriers(cmd, {change(from, kCopyFrom, kGiven, ours), change(t.image, kCopyTo, kDraw, ours)});
            if (overlay) {
                gfx::FrameInfo f = real;
                f.cmd = cmd;
                f.image = t.image;
                f.view = t.view;
                f.image_index = index;
                f.repeat = true;
                overlay(f);
            }
            barriers(cmd, {change(t.image, kDraw, kShow, ours)});
            vkEndCommandBuffer(cmd);
            s.image[i] = index;
            s.count = i + 1;
        }
    }

    Sync sync(uint32_t slot) const override { return {slots_[slot].wait, slots_[slot].real_done}; }
    uint32_t next_present_id() override { return ++present_id_; }

    uint64_t present(uint32_t slot) override {
        Slot& s = slots_[slot];
        const int64_t now = mono_ns();
        read_watch();
        refreshes_.update(dev_.device(), now, [this](uint32_t id, int64_t t) {
            for (const Ready& o : ready_) if (o.id == id) pace_.shown_after(t - o.at);
        });
        const bool flows = pace_.frame(now);

        int in_fd = -1;
        VkSemaphoreGetFdInfoKHR gi = {VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR};
        gi.semaphore = s.real_done;
        gi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
        if (vkGetSemaphoreFdKHR(dev_.device(), &gi, &in_fd) != VK_SUCCESS) return stop(s, "a sync file was refused");
        // Every acquired image is presented, also after a pause: the frame between is then a blend over the pause, shown at once.
        BbLsfgPresent out = {};
        char err[512] = {};
        if (session_.lib().present(session_.context(), in_fd, s.count, &out, err, sizeof err) != 0) return stop(s, *err ? err : "the library stopped");
        close_fd(&batch_fd_);
        batch_fd_ = out.batch_complete_fd;
        ++real_;
        if (!s.count) { rate(now); return 0; }

        if (out.out_ready_fd[s.count - 1] >= 0 && watch_.size() < 8) watch_.push_back({dup(out.out_ready_fd[s.count - 1]), now, present_id_ + s.count});
        VkSemaphoreSubmitInfo waits[kMaxGenerated][2] = {}, done[kMaxGenerated] = {};
        VkCommandBufferSubmitInfo cbs[kMaxGenerated] = {};
        VkSubmitInfo2 subs[kMaxGenerated] = {};
        bool ok = true;
        for (uint32_t i = 0; i < s.count; ++i) {
            const auto sem = [](VkSemaphore x, VkPipelineStageFlags2 stage) {
                VkSemaphoreSubmitInfo v = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
                v.semaphore = x;
                v.stageMask = stage;
                return v;
            };
            waits[i][0] = sem(s.acquired[i], VK_PIPELINE_STAGE_2_TRANSFER_BIT);
            const bool wait_ready = out.out_ready_fd[i] >= 0;
            if (wait_ready && !import_fd(s.ready[i], &out.out_ready_fd[i])) ok = false;
            waits[i][1] = sem(s.ready[i], VK_PIPELINE_STAGE_2_TRANSFER_BIT);
            done[i] = sem(images_[s.image[i]].render_done, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT);
            cbs[i] = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
            cbs[i].commandBuffer = s.cmd[i];
            subs[i] = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
            subs[i].waitSemaphoreInfoCount = wait_ready ? 2 : 1;
            subs[i].pWaitSemaphoreInfos = waits[i];
            subs[i].commandBufferInfoCount = 1;
            subs[i].pCommandBufferInfos = &cbs[i];
            subs[i].signalSemaphoreInfoCount = 1;
            subs[i].pSignalSemaphoreInfos = &done[i];
        }
        for (int& fd : out.out_ready_fd) close_fd(&fd);
        if (!ok) return stop(s, "a sync file was refused");
        {
            std::lock_guard<std::mutex> lk(dev_.queue_mutex());
            vkResetFences(dev_.device(), 1, &s.fence);
            const VkResult r = vkQueueSubmit2(dev_.queue(), s.count, subs, s.fence);
            dev_.note_result(r, "vkQueueSubmit2 (generated)");
            ok = r == VK_SUCCESS;
            s.running = ok;
            for (uint32_t i = 0; ok && i < s.count; ++i) {
                VkPresentTimeGOOGLE when = {next_present_id(), flows ? static_cast<uint64_t>(refreshes_.place(pace_.at(i, s.count), pace_.step(s.count))) : 0};
                VkPresentTimesInfoGOOGLE times = {VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE};
                times.swapchainCount = 1;
                times.pTimes = &when;
                VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, dev_.features().display_timing ? &times : nullptr};
                pi.waitSemaphoreCount = 1;
                pi.pWaitSemaphores = &images_[s.image[i]].render_done;
                pi.swapchainCount = 1;
                pi.pSwapchains = &swapchain_;
                pi.pImageIndices = &s.image[i];
                dev_.note_result(vkQueuePresentKHR(dev_.queue(), &pi), "vkQueuePresentKHR (generated)");   // a lost surface: the real frame's present sees it too
            }
        }
        if (!ok) return stop(s, "the GPU refused a generated frame");
        generated_ += s.count;
        session_.frames_shown(s.count);
        rate(now);
        return flows ? static_cast<uint64_t>(refreshes_.place(pace_.at(s.count, s.count), pace_.step(s.count))) : 0;
    }

private:
    struct Slot {
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandBuffer cmd[kMaxGenerated] = {};
        VkFence fence = VK_NULL_HANDLE;                 // the generated frames' submission
        VkSemaphore acquired[kMaxGenerated] = {}, ready[kMaxGenerated] = {};
        VkSemaphore real_done = VK_NULL_HANDLE, batch_done = VK_NULL_HANDLE, wait = VK_NULL_HANDLE;
        uint32_t image[kMaxGenerated] = {};
        uint32_t want = 0, count = 0;
        bool running = false, active = false;
    };
    struct Watch {
        int fd = -1;
        int64_t submitted = 0;
        uint32_t id = 0;                                // the last generated frame's present id
    };
    struct Ready { uint32_t id = 0; int64_t at = 0; };

    uint64_t stop(Slot& s, const std::string& why) {
        // images taken for generated frames go back with the swapchain, which is made again
        if (s.count) rebuild_ = true;
        s.count = 0;
        session_.fail(why);
        return 0;
    }
    void restart_history() {
        history_ = 0;
        if (!usable_) {                                 // the next context starts with in[0] and images nobody owns yet
            next_in_ = 0;
            shared_given_ = false;
        }
        pace_.reset();
        note_rate(0, 0);
        window_ = 0;
    }
    void read_watch() {
        while (!watch_.empty()) {
            const int64_t t = signalled_ns(watch_.front().fd);
            if (t == 0) break;
            if (t > 0) {
                pace_.ready_after(t - watch_.front().submitted);
                ready_[next_ready_++ % std::size(ready_)] = {watch_.front().id, t};
            }
            close_fd(&watch_.front().fd);
            watch_.pop_front();
        }
    }
    // the counter's ratio twice a second, and a line in the log every minute
    void rate(int64_t now) {
        if (!window_) { window_ = now; real0_ = real_; generated0_ = generated_; }
        if (now - window_ >= 500 * kMs) {
            const uint64_t r = real_ - real0_, g = generated_ - generated0_;
            note_rate(static_cast<double>(r), static_cast<double>(r + g));
            window_ = now;
            real0_ = real_;
            generated0_ = generated_;
        }
        if (now - logged_ >= 60000 * kMs) {
            if (logged_)
                NXLOG_I(kTag, "last %.0f s: %llu real and %llu generated frames, ready %.1f ms after the real one was submitted and %.1f ms more to the screen, %u without a free image, %u never shown",
                        static_cast<double>(now - logged_) * 1e-9, static_cast<unsigned long long>(real_ - log_real_),
                        static_cast<unsigned long long>(generated_ - log_generated_), pace_.lag_ms(), pace_.compose_ms(), no_image_,
                        refreshes_.take_never_shown());
            logged_ = now;
            log_real_ = real_;
            log_generated_ = generated_;
            no_image_ = 0;
        }
    }
    bool import_fd(VkSemaphore sem, int* fd) {          // for one wait; the driver owns the fd when it took it
        VkImportSemaphoreFdInfoKHR ii = {VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR};
        ii.semaphore = sem;
        ii.flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT;
        ii.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
        ii.fd = *fd;
        if (vkImportSemaphoreFdKHR(dev_.device(), &ii) != VK_SUCCESS) return false;
        *fd = -1;
        return true;
    }
    bool semaphore(VkSemaphore* s, bool exported) {
        VkExportSemaphoreCreateInfo ex = {VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
        ex.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
        VkSemaphoreCreateInfo ci = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, exported ? &ex : nullptr};
        return vkCreateSemaphore(dev_.device(), &ci, nullptr, s) == VK_SUCCESS;
    }
    bool create_slot(Slot& s) {
        VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.queueFamilyIndex = dev_.queue_family();
        if (vkCreateCommandPool(dev_.device(), &pi, nullptr, &s.pool) != VK_SUCCESS) return false;
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = s.pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = kMaxGenerated;
        VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        bool ok = vkAllocateCommandBuffers(dev_.device(), &ai, s.cmd) == VK_SUCCESS && vkCreateFence(dev_.device(), &fi, nullptr, &s.fence) == VK_SUCCESS;
        for (VkSemaphore* x : {&s.acquired[0], &s.acquired[1], &s.ready[0], &s.ready[1], &s.batch_done}) ok = ok && semaphore(x, false);
        return ok && semaphore(&s.real_done, true);
    }
    void destroy_slot(Slot& s) {
        for (VkSemaphore x : {s.acquired[0], s.acquired[1], s.ready[0], s.ready[1], s.batch_done, s.real_done}) vkDestroySemaphore(dev_.device(), x, nullptr);
        vkDestroyFence(dev_.device(), s.fence, nullptr);
        vkDestroyCommandPool(dev_.device(), s.pool, nullptr);
        s = {};
    }

    gfx::Device& dev_;
    Session session_;
    std::vector<Slot> slots_;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkExtent2D extent_{};
    std::vector<Image> images_;
    bool usable_ = false, given_up_ = false, rebuild_ = false, shared_given_ = false;
    uint32_t next_in_ = 0, present_id_ = 0, no_image_ = 0;
    int history_ = 0;
    int batch_fd_ = -1;                                 // the library's last batch: done with the shared images
    Pace pace_;
    Refreshes refreshes_;
    std::deque<Watch> watch_;
    Ready ready_[8] = {};                               // when the last batches' outputs were finished, for the frames the screen reports later
    uint32_t next_ready_ = 0;
    int64_t window_ = 0, logged_ = 0;
    uint64_t real_ = 0, generated_ = 0, real0_ = 0, generated0_ = 0, log_real_ = 0, log_generated_ = 0;
};

}  // namespace

std::unique_ptr<Presenter> Presenter::create(gfx::Device& dev, uint32_t slots) {
    if (!wanted() || dev.headless()) return nullptr;
    const gfx::DeviceFeatures& f = dev.features();
    VkPhysicalDeviceExternalSemaphoreInfo si = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO};
    si.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    VkExternalSemaphoreProperties sp = {VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    vkGetPhysicalDeviceExternalSemaphoreProperties(dev.physical(), &si, &sp);
    constexpr VkExternalSemaphoreFeatureFlags kBoth = VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
    auto p = std::make_unique<AndroidPresenter>(dev, slots);
    if (!f.ahb_import || !f.semaphore_fd || (sp.externalSemaphoreFeatures & kBoth) != kBoth) p->refuse("the GPU driver cannot share pictures with it");
    else if (!p->init()) p->refuse("the GPU driver refused its objects");
    else {
        if (!f.display_timing) NXLOG_W(kTag, "no VK_GOOGLE_display_timing: generated frames are shown in order, each at the next refresh");
        return p;
    }
    return nullptr;
}

}  // namespace nxrt::extras::framegen
#endif
