// miniaudio's implementation, playback only (src/ui/AudioPlayer.cpp): no decoders, encoders,
// generators, resource manager, node graph or engine (FFmpeg decodes; movie::readAudio).
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
