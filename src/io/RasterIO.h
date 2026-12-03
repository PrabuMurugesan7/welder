// Native readers / writers for the integer and float raster formats that aren't
// EXR: DPX (8/10/12/16-bit, method A/B and packed 10-bit, RGB/RGBA/luma, either
// byte order) and TIFF (strips or tiles, contiguous or planar, 8/16-bit integer,
// 16/32-bit float; none / LZW / Deflate / PackBits, predictors 2 and 3), plus the
// stb formats (PNG JPEG TGA BMP HDR) through the same Raster.
//
// A Raster holds straight (un-premultiplied) samples, top row first, n channels
// interleaved (1 grey, 2 grey+alpha, 3 RGB, 4 RGBA); integer data is normalised
// to 0..1.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace strata::raster {

struct Raster {
    int w = 0, h = 0, n = 0;
    bool isFloat = false;  // float samples (scene-linear), not normalised integers
    int bits = 8;          // bits per sample in the file
    std::vector<float> px;
    float* at(int x, int y) { return &px[((size_t)y * w + x) * n]; }
    const float* at(int x, int y) const { return &px[((size_t)y * w + x) * n]; }
};

Raster readDpx(const std::string& path);
// bits: 8, 10, 12 or 16. n: 1, 3 or 4. timecode: "HH:MM:SS:FF" for the TV header ("": none).
void writeDpx(const std::string& path, const Raster& r, int bits, double fps = 0, bool bigEndian=true, bool fill=true, int transfer=0,
              const std::string& timecode = "");

// A DPX file's timecode (TV header, SMPTE BCD) and frame rate, from its header alone.
struct FileTimecode {
    std::string timecode;  // "HH:MM:SS:FF" ("": the file has none)
    double fps = 0;        // 0: the file doesn't say
};
FileTimecode dpxTimecode(const std::string& path);
// SMPTE BCD (0xHHMMSSFF, as DPX stores it) <-> "HH:MM:SS:FF". 0xffffffff / bad digits: "".
std::string timecodeFromBcd(uint32_t bcd, double fps = 0);
uint32_t timecodeToBcd(const std::string& timecode, double fps = 0);  // 0xffffffff when it doesn't parse

// Cineon (.cin, Kodak 4.5): the film-scan format DPX grew out of. Reads 8 / 10 / 12 / 16-bit, RGB or
// one channel, 10-bit filled into 32-bit words (packing 5) or tightly packed, either byte order;
// writes 10-bit RGB filled into 32-bit words, big-endian, as scanners and other apps expect.
// Samples are the file's code values / max (printing density for log scans: the Read's Cineon
// colour space linearises them).
Raster readCineon(const std::string& path);
// bits: 8, 10 or 16. Alpha is dropped (Cineon has no alpha); grey stays one channel.
void writeCineon(const std::string& path, const Raster& r, int bits = 10);

Raster readTiff(const std::string& path);
// bits: 8, 16 (integer) or 32 (float); compression: "none", "lzw", "zip" (Deflate) or "packbits".
void writeTiff(const std::string& path, const Raster& r, int bits, const std::string& compression);

// Whether the file's samples are float (TIFF SampleFormat 3, DPX 32-bit; never Cineon).
bool isFloatFile(const std::string& path);

std::vector<unsigned char> readFile(const std::string& path);
void writeFile(const std::string& path, const std::vector<unsigned char>& data);

}  // namespace strata::raster
