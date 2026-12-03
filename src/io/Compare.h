// Image comparison for regression checks against reference renders (`welder compare`,
// tools/nk_compare.py): a Welder render of an imported .nk against the frames Nuke rendered.
//
// Both images are compared over the union of their data windows (black outside a data window,
// as the compositor treats it), channel by channel for the channels they share.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "../core/Node.h"
#include "ExrIO.h"

namespace strata::compare {

struct Options {
    double tolerance = 0.002;   // a pixel differs when any compared channel is off by more than this
    double failPercent = 0;     // pass while at most this % of pixels differ
    std::vector<std::string> channels;  // empty: every channel both have
};

struct ChannelStats {
    double maxError = 0, meanError = 0, rmse = 0;
    double psnr = 0;  // dB, against a peak of 1 (infinite: identical -> 999)
};

struct Result {
    bool pass = false;
    std::string problem;                     // why it can't pass outright: "format 1920x1080 vs 2048x1080", ...
    int width = 0, height = 0;               // the region compared
    std::map<std::string, ChannelStats> channels;
    std::vector<std::string> missing;        // asked for / in the reference, not in the test (or the other way)
    double maxError = 0;                     // over every compared channel
    long long overTolerance = 0;             // pixels with a channel off by more than the tolerance
    double overPercent = 0;
    int worstX = 0, worstY = 0;              // where maxError is (y up)
    std::string worstChannel;
    json toJson() const;
};

// The difference image (|test - reference| per channel, over the compared region) is written to
// `diffPath` when it isn't empty.
Result images(const ExrFile& test, const ExrFile& reference, const Options& o = {}, const std::string& diffPath = "");

// "shot.####.exr" / "shot.%04d.exr" / "shot.$F4.exr" with the frame number filled in; other paths unchanged.
std::string framePath(const std::string& pattern, long frame);

}  // namespace strata::compare
