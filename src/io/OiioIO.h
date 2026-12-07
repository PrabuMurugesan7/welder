// Optional OpenImageIO fallback for reading (built with -DSTRATA_OIIO_DIR, tools/build_oiio.sh).
//
// Welder's own readers (EXR, DPX, Cineon, TIFF, PNG, JPEG, TGA, BMP, HDR, PSD) go first; a Read
// whose file is in a format they don't know (SGI, PNM, IFF, DDS, ICO, RLA, PIC, FITS...), or that
// they turn down (an unusual TIFF / JPEG / PNG flavour), opens through OIIO instead. Without OIIO
// in the build, available() is false and nothing here is used.
#pragma once

#include <string>
#include <vector>

#include "RasterIO.h"

namespace strata::oiio {

bool available();
// Whether OIIO has a reader for this file's extension (false without OIIO).
bool canRead(const std::string& path);
// The extensions OIIO reads ("sgi", "rgb", ...), lower case; empty without OIIO.
const std::vector<std::string>& extensions();
// The first subimage, all channels up to RGBA, straight (un-premultiplied) alpha, top row first;
// integer files as 0..1. Throws RenderError.
raster::Raster read(const std::string& path);
std::string version();  // "3.1.10" ("" without OIIO)

}  // namespace strata::oiio
