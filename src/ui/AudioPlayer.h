// The comp's sound track in the editor (Project Settings > Audio): decoded in the background
// through FFmpeg (movie::readAudio), drawn as a waveform in the timeline, and played through the
// system's audio output (miniaudio) in step with the viewer: from the current frame while playing
// forwards, one frame's worth when scrubbing or stepping, silent playing backwards.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "io/MovieIO.h"

namespace strata {
class Comp;
}

namespace strata::ui {

class AudioPlayer {
public:
    struct Track {
        std::string path;                          // resolved
        std::shared_ptr<const movie::Audio> audio;
        std::vector<float> peaks;                  // the loudest sample (any channel) in each 1/kPeaksPerSecond s
        static constexpr int kPeaksPerSecond = 200;
    };

    AudioPlayer();
    ~AudioPlayer();
    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    // Every UI frame: the comp's track, the viewer's frame, and whether / which way it plays.
    void update(const Comp& c, double frame, bool playing, int dir);
    // The decoded track (null while it loads, without one, or when it failed; see error()).
    std::shared_ptr<const Track> track() const;
    std::string error() const;
    bool loading() const;
    bool deviceOpen() const;

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

AudioPlayer& audioPlayer();  // the editor's one player

}  // namespace strata::ui
