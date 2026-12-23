#include <algorithm>
#include <cmath>
#include <functional>
#include <random>
#include <vector>

#include "game/frame_pacer.h"
#include "test.h"

namespace {

// A game with a main thread, a render thread and a graphics card. The render thread waits until at
// most `queue` frames are in flight, as with a swap chain's frame latency handle.
struct Load {
    int queue;
    double gpu;
    double main;
    double render;
};

struct Result {
    double fps;
    double uneven;  // standard deviation of the frame time
    double delay;   // median time from the read of the input to the finished picture
    double worst;   // the 95th percentile of the same
};

Result Run(bool paced, const std::function<Load(int)>& loadAt, int from, int to, double hitch = 0) {
    std::mt19937 random(1);
    std::normal_distribution<double> noise;
    std::vector<double> read(to), wait(to), present(to), done(to), taken(to);
    bc::Game::FramePacer pacer;
    double mainEnd = 0;
    int seen = 0;
    for (int n = 0; n < to; ++n) {
        const Load load = loadAt(n);
        double now = mainEnd;
        if (n > 0) {
            now = (std::max)({now, taken[n - 1], read[n - 1] + 1000.0 / 240});
        }
        for (; seen < n && present[seen] <= now; ++seen) {
            pacer.AddFrame(present[seen], wait[seen]);
        }
        read[n] = paced ? pacer.NextRead(now) : now;
        mainEnd = read[n] + load.main * (1 + 0.05 * noise(random)) + (n % 97 == 0 ? hitch : 0);
        taken[n] = n > 0 ? (std::max)(mainEnd, present[n - 1]) : mainEnd;
        const double ready = taken[n] + load.render * (1 + 0.05 * noise(random));
        wait[n] = n >= load.queue ? (std::max)(0.0, done[n - load.queue] - ready) : 0;
        present[n] = ready + wait[n];
        done[n] = (std::max)(present[n], n > 0 ? done[n - 1] : 0) + load.gpu * (1 + 0.02 * noise(random));
    }

    std::vector<double> delays;
    double sum = 0, squares = 0;
    for (int n = from; n < to; ++n) {
        const double frame = present[n] - present[n - 1];
        sum += frame;
        squares += frame * frame;
        delays.push_back(done[n] - read[n]);
    }
    std::sort(delays.begin(), delays.end());
    const double count = to - from;
    const double mean = sum / count;
    return {1000 / mean, std::sqrt((std::max)(0.0, squares / count - mean * mean)), delays[delays.size() / 2], delays[delays.size() * 95 / 100]};
}

Result Steady(bool paced, const Load& load, double hitch = 0) {
    return Run(paced, [&](int) { return load; }, 300, 2000, hitch);
}

const Load kLimitedByGraphics[] = {
    {1, 5.5, 1, 1}, {1, 10, 1, 1}, {1, 16, 1.5, 1}, {1, 31, 1.5, 1}, {1, 10, 7, 1}, {1, 16, 3, 12},
    {2, 5.5, 1, 1}, {2, 10, 1, 1}, {2, 16, 1.5, 1}, {2, 31, 1.5, 1}, {2, 10, 7, 1}, {2, 16, 3, 12},
};

}  // namespace

TEST(FramePacerShortensTheDelayAndKeepsTheFrameRate) {
    for (const Load& load : kLimitedByGraphics) {
        const Result before = Steady(false, load);
        const Result after = Steady(true, load);
        CHECK(after.fps > before.fps * 0.99);
        CHECK(after.uneven < before.uneven + 0.1);
        CHECK(after.delay < before.delay * 0.85);
        CHECK(after.worst < before.worst);
    }
}

TEST(FramePacerLeavesOtherFramesAlone) {
    for (const Load& load : {Load{1, 3, 2, 1.5}, Load{2, 3, 2, 1.5}, Load{1, 3, 9, 1}, Load{2, 3, 2, 9}}) {
        const Result before = Steady(false, load);
        const Result after = Steady(true, load);
        CHECK(std::abs(after.fps - before.fps) < before.fps * 0.01);
        CHECK(std::abs(after.delay - before.delay) < 0.3);
    }
}

TEST(FramePacerSurvivesHitches) {
    for (const Load& load : kLimitedByGraphics) {
        const Result before = Steady(false, load, 60);
        const Result after = Steady(true, load, 60);
        CHECK(after.fps > before.fps * 0.98);
        CHECK(after.delay < before.delay);
    }
}

TEST(FramePacerFollowsTheLoad) {
    for (const int queue : {1, 2}) {
        const auto load = [&](int n) { return n / 200 % 2 == 0 ? Load{queue, 17, 1, 1} : Load{queue, 5, 1, 1}; };
        const Result before = Run(false, load, 400, 2000);
        const Result after = Run(true, load, 400, 2000);
        CHECK(after.fps > before.fps * 0.98);
        CHECK(after.delay < before.delay);
    }
}

TEST(FramePacerStopsWithoutFrames) {
    bc::Game::FramePacer pacer;
    double now = 0;
    for (int n = 0; n < 50; ++n) {
        pacer.AddFrame(n * 10.0, 5);
        now = (std::max)(now, n * 10.0);
        now = pacer.NextRead(now);
    }
    CHECK(now > 490);
    for (int n = 0; n < 5; ++n) {
        pacer.NextRead(now);
    }
    for (int n = 0; n < 5; ++n) {
        now += 1;
        CHECK(pacer.NextRead(now) == now);
    }
}

TEST(FramePacerKnowsWhenTheGraphicsCardLimits) {
    bc::Game::FramePacer pacer;
    CHECK(!pacer.Limited());
    double now = 0;
    for (int n = 0; n < 20; ++n) {
        pacer.AddFrame(n * 10.0, 3);
        now = pacer.NextRead((std::max)(now, n * 10.0));
    }
    CHECK(pacer.Limited());
    for (int n = 20; n < 24; ++n) {
        pacer.AddFrame(n * 10.0, 0);
        now = pacer.NextRead((std::max)(now, n * 10.0));
    }
    CHECK(!pacer.Limited());
}

TEST(RefreshFitLeavesRoomForSlowFrames) {
    constexpr double kRefresh = 1000.0 / 60;
    bc::Game::RefreshFit fit;
    CHECK(!fit.Fits());
    CHECK(fit.Spare() == 0);
    fit.AddFrame(4, kRefresh);
    CHECK(fit.Fits());
    CHECK(fit.Spare() > 9);
    CHECK(fit.Spare() + 4 + 3 <= kRefresh);

    // One slow frame counts for a while.
    fit.AddFrame(9, kRefresh);
    fit.AddFrame(4, kRefresh);
    CHECK(fit.Spare() + 8.5 + 3 <= kRefresh);
    for (int n = 0; n < 200; ++n) {
        fit.AddFrame(4, kRefresh);
    }
    CHECK(fit.Spare() > 9);

    fit.AddFrame(2 * kRefresh, kRefresh);
    CHECK(!fit.Fits());
    CHECK(fit.Spare() == 0);
}

TEST(RefreshFitDoesNotSwitchBackAndForth) {
    bc::Game::RefreshFit fit;
    int switches = 0;
    bool last = false;
    for (int n = 0; n < 500; ++n) {
        fit.AddFrame(n % 2 == 0 ? 6.4 : 7.4, 10);
        switches += fit.Fits() != last;
        last = fit.Fits();
    }
    CHECK(switches <= 1);
}

TEST(RefreshFitSeesABusyProcessor) {
    bc::Game::RefreshFit fit;
    fit.AddFrame(5, 10);
    for (int n = 0; n < 50; ++n) {
        fit.AddProcessor(9, true);
    }
    CHECK(fit.ProcessorBusy());
    CHECK(!fit.Fits());
    // The graphics card is the limit too: its wait is needed.
    for (int n = 0; n < 50; ++n) {
        fit.AddProcessor(9, false);
    }
    CHECK(!fit.ProcessorBusy());
}
