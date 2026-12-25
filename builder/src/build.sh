#!/bin/bash
# Builds the small programs in builder/bin from their sources, for Linux and (with MinGW-w64) for Windows:
#   sudo apt install g++ g++-mingw-w64-x86-64-posix cmake make curl && builder/src/build.sh
# The Linux ones in the repo were built with Zig's compiler (pip install ziglang) for glibc 2.28, so that they also run on
# systems older than the one they were built on: CC and CXX name scripts that run "python3 -m ziglang cc" (and "c++")
# with "-target x86_64-linux-gnu.2.28", AR and RANLIB "... ziglang ar" (and "ranlib").
# br3ds.elf is not made here: `make prebuilt` in the project's folder does that, with devkitPro.
set -e
HERE=$(cd "$(dirname "$0")" && pwd); W=${WORK:-$HERE/work}; mkdir -p "$W"; cd "$W"
get() { # folder address sha256
  [ -d "$1" ] && return
  curl -fL "$2" -o "$1.tgz"; echo "$3  $1.tgz" | sha256sum -c; mkdir "$1"; tar xzf "$1.tgz" -C "$1" --strip-components=1
}
get tex3ds https://github.com/devkitPro/tex3ds/archive/refs/tags/v2.3.0.tar.gz 956bc185385b086ca0afd21773f6a56aa1eaf4689c62e162c0b97db002283fc2
get freetype https://download.savannah.gnu.org/releases/freetype/freetype-2.13.3.tar.gz 5c3a8e78f7b24c20b25b54ee575d6daa40007a5f4eea2845861c3409b3021747
get bannertool https://github.com/carstene1ns/3ds-bannertool/releases/download/1.2.3/bannertool-1.2.3.tar.gz 3ae61ff21c7762e75ba37a57f248cc0d6a9d4bff92207c57f7420a86dfbd08e6
get meshopt https://files.pythonhosted.org/packages/35/b9/23259780df3097b6b70e7091970a689b677bd320b02a63fdf60493902167/meshoptimizer-0.2.30a0.tar.gz 36b18b61a95ba992de804b1e91e86be2ba185925e4e2c1481495f8c68a17f5db
# mkbcfnt writes this without ever having set it
sed -i 's/CharWidthInfo defaultWidth;/CharWidthInfo defaultWidth{};/' tex3ds/include/bcfnt.h
sed -i 's/u8 pad\[padLength\] = {0};/u8 pad[padLength]; memset(pad, 0, padLength);/' bannertool/source/3ds/*.cpp bannertool/source/*.cpp   # (clang)
sed -i 's|src/base/ftver\.rc)|)|' freetype/CMakeLists.txt   # (needs a resource compiler)

build() { # folder in bin, C compiler, C++ compiler, ending, library, link options, for cmake
  local O="$HERE/../bin/$1" CC=$2 CXX=$3 X=$4 LIB=$5 L=$6; mkdir -p "$O"
  local F="-O2 -w -DNDEBUG -ffp-contract=off -std=c++17"
  cmake -S freetype -B "ft-$1" $7 -DCMAKE_C_COMPILER="$CC" $8 -DCMAKE_BUILD_TYPE=Release -DFT_DISABLE_ZLIB=ON -DFT_DISABLE_PNG=ON \
    -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON -DFT_DISABLE_BZIP2=ON >/dev/null
  cmake --build "ft-$1" -j8 >/dev/null
  local I="-D_GNU_SOURCE -DPACKAGE_VERSION=\"2.3.0\" -I$HERE -Itex3ds/include -Ifreetype/include" T=tex3ds/source
  "$CXX" $F $I $T/{atlas,encode,huff,lzss,magick_compat,rg_etc1,rle,swizzle,tex3ds,utility}.cpp "$HERE/magick_shim.cpp" -o "$O/tex3ds$X" $L
  "$CXX" $F $I $T/{bcfnt,freetype,magick_compat,mkbcfnt,swizzle,threadPool}.cpp "$HERE/magick_shim.cpp" "ft-$1/libfreetype.a" -o "$O/mkbcfnt$X" $L
  "$CXX" $F -DVERSION='"1.2.3"' -DSTBI_ONLY_PNG -DSTBI_NO_LINEAR -DSTBI_NO_STDIO -DSTB_VORBIS_NO_PUSHDATA_API -DSTB_VORBIS_NO_STDIO \
    -DDR_WAV_NO_STDIO -Ibannertool/source -Ibannertool/source/pc bannertool/source/*.cpp bannertool/source/{3ds,pc}/*.cpp -o "$O/bannertool$X" $L
  local E=-fPIC; [ "$LIB" = meshopt.dll ] && E="-DMESHOPTIMIZER_API=__declspec(dllexport)"
  "$CXX" $F "$E" -shared $(ls meshopt/src/*.cpp | grep -v module.cpp) -o "$O/$LIB" $L
  ls -l "$O"
}
build linux64 "${CC:-gcc}" "${CXX:-g++}" "" libmeshopt.so "-static-libstdc++ -static-libgcc -s -pthread" "" "${AR:+-DCMAKE_AR=$AR -DCMAKE_RANLIB=$RANLIB}"
M=x86_64-w64-mingw32
if command -v $M-g++-posix >/dev/null; then
  build win64 $M-gcc-posix $M-g++-posix .exe meshopt.dll "-static -s" "-DCMAKE_SYSTEM_NAME=Windows"
else echo "no $M-g++-posix: the Windows ones are left as they are"; fi
