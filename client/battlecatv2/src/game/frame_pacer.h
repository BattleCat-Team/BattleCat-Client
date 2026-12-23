#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <numeric>

namespace bc::Game {

// Decides when a frame reads the mouse while the graphics card sets the pace.
//
// Every frame then waits for the card before it is presented, and that wait makes its input old.
// The pacer reads the input at the rhythm the frames are presented in, shifted until only a small
// wait is left. The wait itself stays, so the card never runs dry. Correcting the delay instead of
// the rhythm swings back and forth: the queue shows a change only some frames later.
//
// Times are in milliseconds. Main thread only.
class FramePacer {
public:
    // A frame was released to be presented at this time, after waiting this long.
    void AddFrame(double released, double waited) {
        if (hasReleased_) {
            Push(intervals_, intervalCount_, released - lastReleased_);
        }
        hasReleased_ = true;
        lastReleased_ = released;
        Push(waits_, waitCount_, waited);
        idleFrames_ = 0;

        // Without a wait the graphics card is not the limit, or the pacer holds it up.
        starved_ = waited < kNoWait ? starved_ + 1 : 0;
        if (starved_ >= kStarvedFrames) {
            Restart();
            freeFrames_ = kFreeFrames;
        }
    }

    // When the frame that is ready now should read its input; never before now.
    double NextRead(double now) {
        if (++idleFrames_ > kIdleFrames) {  // loading or minimized
            Restart();
        }
        double read = now;
        if (freeFrames_ > 0) {
            --freeFrames_;
        } else if (intervalCount_ >= kMinIntervals && hasRead_) {
            const double interval = Interval();
            const double margin = (std::max)(kMinMargin, kMarginShare * interval);
            const double shift = std::clamp(kGain * (Shortest() - margin), -margin, kMaxShiftShare * interval);
            read = std::clamp(lastRead_ + interval + shift, now, now + (std::min)(interval, kMaxDelay));
        }
        hasRead_ = true;
        lastRead_ = read;
        return read;
    }

    // Whether the graphics card sets the pace.
    bool Limited() const {
        return freeFrames_ == 0 && idleFrames_ < kIdleFrames && intervalCount_ >= kMinIntervals && Shortest() > kNoWait;
    }

    static constexpr double kMaxDelay = 50.0;

private:
    static constexpr double kMinMargin = 1.0;
    static constexpr double kMarginShare = 0.1;
    static constexpr double kGain = 0.2;
    static constexpr double kMaxShiftShare = 0.1;
    static constexpr double kNoWait = 0.1;
    static constexpr int kStarvedFrames = 2;
    static constexpr int kFreeFrames = 4;
    static constexpr int kIdleFrames = 4;
    static constexpr std::size_t kMinIntervals = 4;

    // The average of the middle half, so that a hitch does not count.
    double Interval() const {
        auto sorted = intervals_;
        std::sort(sorted.begin(), sorted.begin() + intervalCount_);
        const std::size_t skip = intervalCount_ / 4;
        const auto first = sorted.begin() + skip;
        const auto last = sorted.begin() + intervalCount_ - skip;
        return std::accumulate(first, last, 0.0) / static_cast<double>(last - first);
    }

    double Shortest() const {
        return *std::min_element(waits_.begin(), waits_.begin() + waitCount_);
    }

    template <std::size_t N>
    static void Push(std::array<double, N>& values, std::size_t& count, double value) {
        if (count == N) {
            std::move(values.begin() + 1, values.end(), values.begin());
            --count;
        }
        values[count++] = value;
    }

    void Restart() {
        intervalCount_ = waitCount_ = 0;
        hasReleased_ = false;
        starved_ = 0;
    }

    std::array<double, 8> intervals_{};
    std::array<double, 4> waits_{};
    std::size_t intervalCount_ = 0;
    std::size_t waitCount_ = 0;
    double lastReleased_ = 0;
    double lastRead_ = 0;
    bool hasReleased_ = false;
    bool hasRead_ = false;
    int starved_ = 0;
    int freeFrames_ = 0;
    int idleFrames_ = 0;
};

// Tells whether the whole work for a frame fits between two refreshes of the screen. Then a frame can
// start right after the last one was shown and still make the next refresh.
class RefreshFit {
public:
    void AddFrame(double work, double refresh) {
        refresh_ = refresh;
        work_ = work_ > 0 ? (std::max)(work, work_ + kForget * (work - work_)) : work;
        fits_ = refresh_ > 0 && work_ < (fits_ ? kRoomToStay : kRoom) * refresh_;
    }

    // The part that the main thread needs, and whether the graphics card was done by then.
    void AddProcessor(double work, bool graphicsDone) {
        processor_ += kProcessorGain * ((graphicsDone ? work : 0) - processor_);
        busy_ = refresh_ > 0 && processor_ > (busy_ ? kIdleAgain : kBusy) * refresh_;
    }

    bool Fits() const {
        return fits_ && !busy_;
    }

    // How long after a refresh the frame can start, with room for one that takes longer.
    double Spare() const {
        return Fits() ? (std::max)(refresh_ - work_ - (std::max)(kMinRoom, kRoomShare * work_), 0.0) : 0;
    }

    // The main thread alone takes about as long as a refresh.
    bool ProcessorBusy() const {
        return busy_;
    }

private:
    static constexpr double kForget = 0.03;
    static constexpr double kRoom = 0.65;
    static constexpr double kRoomToStay = 0.8;
    static constexpr double kBusy = 0.7;
    static constexpr double kMinRoom = 3.0;
    static constexpr double kRoomShare = 0.5;
    static constexpr double kIdleAgain = 0.6;
    static constexpr double kProcessorGain = 0.1;

    double refresh_ = 0;
    double work_ = 0;  // the longest of the last frames
    double processor_ = 0;
    bool fits_ = false;
    bool busy_ = false;
};

}
