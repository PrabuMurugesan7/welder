#!/usr/bin/env bash
# Build OpenImageIO 3.1 (static, read plugins only) for Welder's optional OIIO fallback: a Read
# opens through OIIO what Welder's own readers can't (TGA / BMP variants, PSD extras, SGI, PNM,
# IFF, DDS, ICO, RLA, Softimage PIC, FITS, Ptex-less ZFile, and TIFF / JPEG / PNG flavours the
# built-in readers turn down).
#
#   tools/build_oiio.sh <src-dir> <install-dir> [--windows] <ocio-install-dir>
#
# OpenImageIO links against the same OpenEXR / Imath (third_party) and OpenColorIO
# (tools/build_ocio.sh) as Welder, so there is one copy of each in the program; its own extra
# dependencies (libtiff 4.7.0, libjpeg-turbo 3.0.4, libpng 1.6.44) are built static here.
# Then configure Welder with -DSTRATA_OIIO_DIR=<install-dir> (and the same -DSTRATA_OCIO_DIR).
set -euo pipefail
SRC=$(mkdir -p "$1" && cd "$1" && pwd)
OUT=$(mkdir -p "$2" && cd "$2" && pwd)
ROOT=$(cd "$(dirname "$0")/.." && pwd)
WIN=${3:-}
OCIO=$(cd "${4:?the OpenColorIO install dir (tools/build_ocio.sh)}" && pwd)
clone() {  # repo tag dir
  [ -d "$SRC/$3" ] || git clone -q --depth 1 --branch "$2" "https://github.com/$1.git" "$SRC/$3"
}
clone AcademySoftwareFoundation/OpenImageIO v3.1.10.0 OpenImageIO
clone libjpeg-turbo/libjpeg-turbo 3.0.4 libjpeg-turbo
clone pnggroup/libpng v1.6.44 libpng
clone libsdl-org/libtiff v4.7.0 libtiff
clone Tessil/robin-map v1.4.0 robin-map  # header-only (OIIO's own fetch isn't found in a cross build)

COMMON=(-G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$OUT" -DCMAKE_PREFIX_PATH="$OUT;$OCIO"
        -DCMAKE_POSITION_INDEPENDENT_CODE=ON -DBUILD_SHARED_LIBS=OFF -DCMAKE_INSTALL_LIBDIR=lib
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5
        -DZLIB_INCLUDE_DIR="$OCIO/include" -DZLIB_LIBRARY="$OCIO/lib/libz.a" -DZLIB_ROOT="$OCIO" -DZLIB_USE_STATIC_LIBS=ON)
[ "$WIN" = "--windows" ] && COMMON+=(-DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/mingw-w64-x86_64.cmake")
B="$OUT/build"
mkdir -p "$B"
build() {  # name srcdir args...
  local name=$1 dir=$2
  shift 2
  if [ -f "$B/$name.done" ]; then echo "== $name (done)"; return; fi
  echo "== $name"
  cmake -S "$dir" -B "$B/$name" "${COMMON[@]}" "$@" > "$B/$name.log" 2>&1 || { tail -40 "$B/$name.log"; exit 1; }
  cmake --build "$B/$name" >> "$B/$name.log" 2>&1 || { grep -E "error|Error" "$B/$name.log" | head -30; tail -20 "$B/$name.log"; exit 1; }
  cmake --install "$B/$name" >> "$B/$name.log" 2>&1
  touch "$B/$name.done"
}

build libjpeg-turbo "$SRC/libjpeg-turbo" -DENABLE_SHARED=OFF -DENABLE_STATIC=ON -DWITH_SIMD=OFF -DWITH_TURBOJPEG=OFF \
      -DWITH_JAVA=OFF -DCMAKE_INSTALL_DOCDIR="$B/unused" -DCMAKE_INSTALL_MANDIR="$B/unused"
build libpng "$SRC/libpng" -DPNG_SHARED=OFF -DPNG_STATIC=ON -DPNG_TESTS=OFF -DPNG_TOOLS=OFF -DPNG_FRAMEWORK=OFF
build libtiff "$SRC/libtiff" -Dtiff-tools=OFF -Dtiff-tests=OFF -Dtiff-contrib=OFF -Dtiff-docs=OFF -Djbig=OFF \
      -Dlzma=OFF -Dzstd=OFF -Dwebp=OFF -Dlerc=OFF -Dlibdeflate=OFF -Djpeg12=OFF -Dzlib=ON -Djpeg=ON -Dpixarlog=ON \
      -DJPEG_INCLUDE_DIR="$OUT/include" -DJPEG_LIBRARY="$OUT/lib/libjpeg.a"
# OpenEXR and Imath from Welder's own third_party, configured as CMakeLists.txt builds them
build openexr "$ROOT/third_party/openexr" -DOPENEXR_BUILD_TOOLS=OFF -DOPENEXR_INSTALL_TOOLS=OFF -DOPENEXR_BUILD_EXAMPLES=OFF \
      -DBUILD_TESTING=OFF -DOPENEXR_INSTALL_PKG_CONFIG=OFF -DOPENEXR_LIB_SUFFIX= -DOPENEXR_BUILD_PYTHON=OFF \
      -DOPENEXR_INSTALL_DOCS=OFF -DOPENEXR_FORCE_INTERNAL_IMATH=ON -DFETCHCONTENT_SOURCE_DIR_IMATH="$ROOT/third_party/imath" \
      -DFETCHCONTENT_FULLY_DISCONNECTED=ON -DOPENEXR_FORCE_INTERNAL_DEFLATE=ON -DOPENEXR_FORCE_INTERNAL_OPENJPH=ON -DIMATH_LIB_SUFFIX=
build oiio "$SRC/OpenImageIO" -DOIIO_BUILD_TOOLS=OFF -DOIIO_BUILD_TESTS=OFF -DOIIO_BUILD_DOCS=OFF -DINSTALL_DOCS=OFF \
      -DUSE_PYTHON=OFF -DUSE_QT=OFF -DUSE_FFMPEG=OFF -DUSE_OPENCV=OFF -DUSE_FREETYPE=OFF -DUSE_GIF=OFF -DUSE_HEIF=OFF \
      -DUSE_LIBRAW=OFF -DUSE_OPENJPEG=OFF -DUSE_OPENJPH=OFF -DUSE_OPENVDB=OFF -DUSE_PTEX=OFF -DUSE_WEBP=OFF -DUSE_DCMTK=OFF \
      -DUSE_JXL=OFF -DUSE_TBB=OFF -DUSE_R3DSDK=OFF -DUSE_Nuke=OFF -DUSE_LIBUHDR=OFF -DUSE_BZip2=OFF -DUSE_Libheif=OFF \
      -DUSE_OpenVDB=OFF -DUSE_OpenCV=OFF -DUSE_Ptex=OFF -DUSE_OpenJPEG=OFF -DUSE_LibRaw=OFF -DUSE_WebP=OFF \
      -DOpenImageIO_BUILD_MISSING_DEPS="fmt" -DROBINMAP_INCLUDE_DIR="$SRC/robin-map/include" -DLINKSTATIC=ON -DEMBEDPLUGINS=ON -DOIIO_BUILD_PROFILER=OFF \
      -DCMAKE_CXX_STANDARD=17 -DOpenEXR_ROOT="$OUT" -DImath_ROOT="$OUT" -DOpenColorIO_ROOT="$OCIO" \
      -DTIFF_ROOT="$OUT" -DPNG_ROOT="$OUT" -DJPEG_ROOT="$OUT" -DJPEG_INCLUDE_DIR="$OUT/include" -DJPEG_LIBRARY="$OUT/lib/libjpeg.a" \
      -DTIFF_INCLUDE_DIR="$OUT/include" -DTIFF_LIBRARY="$OUT/lib/libtiff.a" \
      -Dpystring_ROOT="$OCIO" -Dpystring_INCLUDE_DIR="$OCIO/include/pystring" -Dpystring_LIBRARY="$OCIO/lib/libpystring.a" \
      -Dexpat_ROOT="$OCIO" -Dyaml-cpp_ROOT="$OCIO" -Dminizip-ng_ROOT="$OCIO" -Dminizip-ng_STATIC_LIBRARY=ON \
      -DPNG_PNG_INCLUDE_DIR="$OUT/include" -DPNG_LIBRARY="$OUT/lib/libpng16.a" \
      -DOIIO_INTERNALIZE_FMT=ON -DOIIO_DOWNLOAD_MISSING_TESTDATA=OFF
echo "OpenImageIO installed in $OUT"
