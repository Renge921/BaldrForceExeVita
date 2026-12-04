#pragma once

#include <cstdint>
#include <string>

namespace bfe {

class DiscFs;
class IRenderer;
class IInput;
class AudioMixer;

struct PssPlayResult {
    bool played = false;
    bool skipped = false;
    uint32_t video_frames = 0;
    uint64_t audio_frames = 0;
};

// Stream and play a PS2 .PSS movie (MPEG-2 Video + SShd/SSbd 48kHz PCM Audio)
// directly from DiscFs (supports both extracted files and >2 GiB offsets inside ISO images).
// If max_frames > 0, stops after decoding that many video frames (useful for unit/headless tests).
PssPlayResult play_pss_movie(DiscFs* disc_fs,
                             const std::string& movie_name,
                             IRenderer* renderer,
                             IInput* input,
                             AudioMixer* audio,
                             uint32_t max_frames = 0,
                             bool realtime_pacing = true);

} // namespace bfe
