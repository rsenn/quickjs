cfg() {
  ({
    if [ -n "$TOOLCHAIN" ]; then
      : # the toolchain file picks the compilers
    elif type gcc 2>/dev/null >/dev/null && type g++ 2>/dev/null >/dev/null; then
      : ${CC:=gcc} ${CXX:=g++}
    elif type clang 2>/dev/null >/dev/null && type clang++ 2>/dev/null >/dev/null; then
      : ${CC:=clang} ${CXX:=clang++}
    fi

    : ${build:=$(${CC:-gcc} -dumpmachine | sed 's|-pc-|-|g')}

    if [ -z "$host" -a -z "$builddir" ]; then
      host=$build
      case "$host" in
        x86_64-w64-mingw32) host="$host"; : ${builddir=build/$host} ;;
        i686-w64-mingw32) host="$host"; : ${builddir=build/$host} ;;
        x86_64-pc-*) host="$host"; : ${builddir=build/$host} ;;
        i686-pc-*) host="$host"; : ${builddir=build/$host} ;;
      esac
    fi

    if false && [ -n "$host" -a -z "$prefix" ]; then
      case "$host" in
        x86_64-w64-mingw32) : ${prefix=/mingw64} ;;
        i686-w64-mingw32) : ${prefix=/mingw32} ;;
        x86_64-pc-*) : ${prefix=/usr} ;;
        i686-pc-*) : ${prefix=/usr} ;;
      esac
    fi

    : ${prefix:=/usr/local}
    : ${libdir:=$prefix/lib}
    [ -d "$libdir/$host" ] && libdir=$libdir/$host

    if [ -e "$TOOLCHAIN" ]; then
      cmakebuild=$(basename "$TOOLCHAIN" .cmake)
      cmakebuild=${cmakebuild%.toolchain}
      cmakebuild=${cmakebuild#toolchain-}
      : ${builddir=build/$cmakebuild}
    else
      : ${builddir=build/$host}
    fi
    case "$host" in
    *msys*) ;;
    #*) test -n "$builddir" && builddir=$(echo $builddir | sed 's|-pc-|-|g') ;;
    esac

    case $(uname -o) in
    # MSys|MSYS|Msys) SYSTEM="MSYS" ;;
    *) SYSTEM="Unix" ;;
    esac

    case "$STATIC:$TYPE" in
    YES:* | yes:* | y:* | 1:* | ON:* | on:* | *:*[Ss]tatic*) set -- "$@" \
      -DBUILD_SHARED_LIBS=OFF \
      -DENABLE_PIC=OFF ;;
    esac

    [ -n "$PKG_CONFIG_PATH" ] && echo "PKG_CONFIG_PATH=$PKG_CONFIG_PATH" 1>&2
    [ -n "$PKG_CONFIG_PATH" ] && export "PKG_CONFIG_PATH=$PKG_CONFIG_PATH"
    [ -n "$PKG_CONFIG" ] && case "$PKG_CONFIG" in
    */*) ;;
    *) PKG_CONFIG=$(which "$PKG_CONFIG") ;;
    esac
    : ${generator:="Unix Makefiles"}

    mkdir -p $builddir
    : ${relsrcdir=$(realpath --relative-to "$builddir" .)}
    echo "Entering directory '$builddir'" 1>&2
    : set -x
    cd "${builddir:-.}"
    IFS="$IFS "
    set -- -Wno-dev \
      -G "$generator" \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
      ${prefix:+-DCMAKE_INSTALL_PREFIX="$prefix"} \
      ${VERBOSE:+-DCMAKE_VERBOSE_MAKEFILE=${VERBOSE:-OFF}} \
      -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
      -DCMAKE_BUILD_TYPE="${TYPE:-Debug}" \
      -DBUILD_SHARED_LIBS=ON \
      ${CC:+-DCMAKE_C_COMPILER="$CC"} \
      ${CXX:+-DCMAKE_CXX_COMPILER="$CXX"} \
      ${PKG_CONFIG:+-DPKG_CONFIG_EXECUTABLE="$PKG_CONFIG"} \
      ${TOOLCHAIN:+-DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN"} \
      ${CC:+-DCMAKE_C_COMPILER="$CC"} \
      ${CXX:+-DCMAKE_CXX_COMPILER="$CXX"} \
      ${MAKE:+-DCMAKE_MAKE_PROGRAM="$MAKE"} \
      "$@" \
      $relsrcdir
    eval "${CMAKE:-cmake} \"\$@\""
  } 2>&1 && echo "Configured in '$builddir'" 1>&2) | tee "${builddir##*/}.log"
}

cfg-linux32 () 
{ 
    ( build=$(gcc -dumpmachine | sed 's|-pc-|-|g');
    host=${build%%-*}-linux-gnu;
    host=i686-${host#*-};
    if type i686-linux-gnu-gcc 2> /dev/null > /dev/null; then
        CC=i686-linux-gnu-gcc;
        export CC;
    else
        if type i686-pc-linux-gnu-gcc 2> /dev/null > /dev/null; then
            CC=i686-pc-linux-gnu-gcc;
            export CC;
        else
            : ${CC="gcc"};
            CFLAGS="${CFLAGS:+$CFLAGS }-m32";
            export CC CFLAGS;
        fi;
    fi;
    export PKG_CONFIG_PATH=/usr/lib/i386-linux-gnu/pkgconfig;
    : ${builddir=build/$host};
    cfg -DCMAKE_SYSTEM_LIBRARY_PATH=/usr/lib/i386-linux-gnu "$@" )
}

cfg-android()
{
 (build=$(cc -dumpmachine)
  host=arm-linux-androideabi
  : ${builddir=build/$host}
 
  PKG_CONFIG_PATH=/opt/${host}/sysroot/usr/lib/pkgconfig:/opt/${host}/sysroot/usr/share/pkgconfig \
  TOOLCHAIN=/opt/cmake-toolchains/android.cmake \
  prefix=/opt/$host/sysroot/usr \
  CMAKE_PREFIX_PATH=/opt/$host/sysroot/usr \
  cfg "$@")
}

cfg-diet() {
  (
    : ${build=$(gcc -dumpmachine | sed 's|-pc-|-|g')}
    : ${prefix=/opt/diet}
    : ${libdir=/opt/diet/lib-${host%%-*}}
    : ${bindir=/opt/diet/bin-${host%%-*}}

    : ${CC="diet-gcc"}
    : ${host:=$($CC -dumpmachine)}

    export CC

   : ${builddir=build/$host}
    prefix=/opt/diet

    if type ${host}-pkg-config >/dev/null 2>/dev/null; then
      set -- "$@" \
        -DPKG_CONFIG_EXECUTABLE="$(which ${host}-pkg-config)"
    fi

    export builddir prefix
      cfg \
      -DCMAKE_INSTALL_PREFIX="$prefix" \
      -DBUILD_SSL=OFF \
      -DBUILD_SHARED_LIBS=OFF \
      -DENABLE_SHARED=OFF \
      -DSHARED_LIBS=OFF \
      -DBUILD_SHARED_LIBS=OFF \
      -DCMAKE_FIND_ROOT_PATH="$prefix" \
      -DCMAKE_SYSTEM_LIBRARY_PATH="$prefix/lib-${host%%-*}" \
      ${launcher:+-DCMAKE_C_COMPILER_LAUNCHER="$launcher"} \
      "$@"
  )
}

cfg-diet64() {
  (
    build=$(gcc -dumpmachine | sed 's|-pc-|-|g')
    host=${build%%-*}-linux-diet
    host=x86_64-${host#*-}

    export prefix=/opt/diet

    builddir=build/$host \
      PKG_CONFIG_PATH=/opt/diet/lib-x86_64/pkgconfig:/usr/lib/diet/lib-x86_64/pkgconfig \
      CC="diet-gcc" \
      cfg-diet \
      -DCMAKE_SYSTEM_LIBRARY_PATH=/opt/diet/lib-x86_64 \
      "$@"
  )
}

cfg-diet32() {
  (
    build=$(gcc -dumpmachine | sed 's|-pc-|-|g')
    host=${build%%-*}-linux-diet
    host=i686-${host#*-}

    if type diet32-clang 2>/dev/null >/dev/null; then
      CC="diet32-clang"
      export CC
    elif type diet32-gcc 2>/dev/null >/dev/null; then
      CC="diet32-gcc"
      export CC
    else
      CC="gcc"
      launcher="/opt/diet/bin-i386/diet"
      CFLAGS="-m32"
      export CC launcher CFLAGS
    fi

    builddir=build/$host \
      PKG_CONFIG_PATH=/opt/diet/lib-i386/pkgconfig:/usr/lib/diet/lib-i386/pkgconfig \
      cfg-diet \
      -DCMAKE_SYSTEM_LIBRARY_PATH=/opt/diet/lib-i386 \
      "$@"
  )
}

cfg-mingw() {
  (
    build=$(gcc -dumpmachine)
    : ${host=${build%%-*}-w64-mingw32}

    case "$host" in
    x86_64-*) : ${TOOLCHAIN=/opt/cmake-toolchains/mingw64.cmake} ;;
    *) : ${TOOLCHAIN=/opt/cmake-toolchains/mingw32.cmake} ;;
    esac

    : ${PKG_CONFIG_PATH=/usr/${host}/sys-root/mingw/lib/pkgconfig}
    PKG_CONFIG=${host}-pkg-config

    export TOOLCHAIN PKG_CONFIG PKG_CONFIG_PATH

    : ${builddir=build/$host}

    bindir=$prefix/bin \
    libdir=$prefix/lib \
    cfg \
      -DPKG_CONFIG_EXECUTABLE=$(which ${host}-pkg-config) \
      "$@"
  )
}
cfg-mingw32() {
 (host=i686-w64-mingw32
  prefix=/usr/$host/sys-root/mingw \
    TOOLCHAIN=/opt/cmake-toolchains/mingw32.cmake \
    cfg-mingw "$@")
}

cfg-mingw64() {
  (host=x86_64-w64-mingw32
  prefix=/usr/$host/sys-root/mingw \
    TOOLCHAIN=/opt/cmake-toolchains/mingw64.cmake \
    cfg-mingw "$@")
}


cfg-clang() {
  (
    build=$(cc -dumpmachine | sed 's|-pc-|-|g')
    build=${build/-gnu/-clang}
    : ${host=$build}
    : ${builddir=build/$host}
    : ${prefix=/usr/local}

    CC=clang CXX=clang++ \
      cfg \
      "$@"
  )
}

cfg-tcc() {
  (
    build=$(cc -dumpmachine | sed 's|-pc-|-|g')
    host=${build/-gnu/-tcc}
    builddir=build/$host
    prefix=/usr/local
    includedir=/usr/lib/$build/tcc/include
    libdir=/usr/lib/$build/tcc/
    bindir=/usr/bin

    CC=${TCC:-tcc} \
      cfg \
      "$@"
  )
}

# musl: static-capable build with the distro musl-gcc wrapper. Library
# directories come from /etc/ld-musl-<arch>.path, pkg-config directories
# are the pkgconfig dirs found below them. PKG_CONFIG_LIBDIR replaces the
# host's glibc search path so no foreign .pc files leak in.
cfg-musl() {
  (
    : ${arch:=$(uname -m)}
    : ${build:=$(${CC:-gcc} -dumpmachine | sed 's|-pc-|-|g')}
    : ${host:=${arch}-linux-musl}
    : ${builddir:=build/$host}
    : ${prefix:=/opt/musl}
    : ${includedir:=$prefix/include}
    : ${libdir:=$prefix/lib}
    : ${bindir:=$prefix/bin}
    : ${CC:=musl-gcc}
    : ${AR:=ar}
    : ${RANLIB:=ranlib}

    # library directories (existing ones only), space separated
    libdirs=
    pathfile=/etc/ld-musl-${ldarch:-$arch}.path
    if [ -r "$pathfile" ]; then
      while read -r d || [ -n "$d" ]; do
        [ -d "$d" ] && libdirs=${libdirs:+$libdirs }$d
      done <"$pathfile"
    else
      echo "cfg-musl: $pathfile not found, using $libdir" 1>&2
      libdirs=$libdir
    fi

    # pkgconfig directories below the library directories
    pcdirs=$(find $libdirs -name pkgconfig -type d 2>/dev/null | sort -u | tr '\n' ':')
    pcdirs=${pcdirs%:}

    # cmake list of the library directories
    syslibs=$(echo $libdirs | tr ' ' ';')

    : ${PKG_CONFIG:=pkg-config}
    PKG_CONFIG_LIBDIR=$pcdirs
    PKG_CONFIG_PATH=
    export CC AR RANLIB PKG_CONFIG PKG_CONFIG_LIBDIR
    unset PKG_CONFIG_PATH PKG_CONFIG_SYSROOT_DIR

    echo "PKG_CONFIG_LIBDIR=$PKG_CONFIG_LIBDIR" 1>&2

    export build host builddir prefix libdir
    cfg \
      -DCMAKE_INSTALL_INCLUDEDIR="$includedir" \
      -DCMAKE_INSTALL_BINDIR="$bindir" \
      -DCMAKE_PREFIX_PATH="$prefix" \
      -DCMAKE_SYSTEM_LIBRARY_PATH="$syslibs" \
      -DCMAKE_FIND_ROOT_PATH="$prefix" \
      "$@"
  )
}

cfg-musl64() {
  (
    arch=x86_64
    host=x86_64-linux-musl
    CFLAGS="${CFLAGS:+$CFLAGS }-m64"
    export arch host CFLAGS
    cfg-musl "$@"
  )
}

cfg-musl32() {
  (
    arch=i686
    ldarch=i386
    host=i686-linux-musl
    CFLAGS="${CFLAGS:+$CFLAGS }-m32"
    export arch ldarch host CFLAGS
    cfg-musl "$@"
  )
}

cfg-msys() {
  (
    echo "host: $host"
    build=$(gcc -dumpmachine)
    : ${host=${build%%-*}-pc-msys}
    : ${prefix=/usr/$host/sys-root/usr}
    echo "host: $host"

    case "$host" in
    x86_64*) : ${TOOLCHAIN=/opt/cmake-toolchains/msys64.cmake} ;;
    *) : ${TOOLCHAIN=/opt/cmake-toolchains/msys32.cmake} ;;
    esac
    PKG_CONFIG=${host}-pkg-config
    export TOOLCHAIN PKG_CONFIG
    echo "builddir: $builddir"

    : ${builddir=build/$host}

    bindir=$prefix/bin \
      libdir=$prefix/lib \
      host=$host \
      build=$build \
      cfg \
      -DPKG_CONFIG_EXECUTABLE=$(which ${host}-pkg-config) \
      "$@"
  )
}

cfg-msys32() {
  : ${PKG_CONFIG=$(which i686-pc-msys-pkg-config)}
  host=i686-pc-msys \
    TOOLCHAIN=/opt/cmake-toolchains/msys32.cmake \
    cfg-msys "$@"
}

cfg-msys64() {
  : ${PKG_CONFIG=$(which x86_64-pc-msys-pkg-config)}
  host=x86_64-pc-msys \
    TOOLCHAIN=/opt/cmake-toolchains/msys64.cmake \
    cfg-msys "$@"
}

cfg-termux() {
  (
    : ${builddir=build/termux}
    cfg \
      -DCMAKE_INSTALL_PREFIX=/data/data/com.termux/files/usr \
      \
      -DCMAKE_TOOLCHAIN_FILE=${TOOLCHAIN:-/opt/android-cmake/android.cmake} \
      -DANDROID_NATIVE_API_LEVEL=21 \
      -DPKG_CONFIG_EXECUTABLE=arm-linux-androideabi-pkg-config \
      -DCMAKE_PREFIX_PATH=/data/data/com.termux/files/usr \
      -DCMAKE_MAKE_PROGRAM=/usr/bin/make \
      -DCMAKE_MODULE_PATH="/data/data/com.termux/files/usr/lib/cmake" \
      "$@"
  )
}
cfg-wasm() {
  export VERBOSE
  (
    EMCC=$(which emcc)
    EMSCRIPTEN=$(dirname "$EMCC")
    EMSCRIPTEN=${EMSCRIPTEN%%/bin*}
    test -f /opt/cmake-toolchains/generic/Emscripten-wasm.cmake && TOOLCHAIN=/opt/cmake-toolchains/generic/Emscripten-wasm.cmake
    test '!' -f "$TOOLCHAIN" && TOOLCHAIN=$(find "$EMSCRIPTEN" -iname emscripten.cmake)
    test -f "$TOOLCHAIN" || unset TOOLCHAIN
    : ${prefix:="$EMSCRIPTEN"}
    : ${builddir=build/wasm32-unknown-emscripten}

    CC="$EMCC" \
      cfg \
      -DEMSCRIPTEN_PREFIX="$EMSCRIPTEN" \
      ${TOOLCHAIN:+-DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN"} \
      -DCMAKE_EXE_LINKER_FLAGS="-s WASM=1" \
      -DCMAKE_EXECUTABLE_SUFFIX=".html" \
      -DCMAKE_EXECUTABLE_SUFFIX_INIT=".html" \
      -DMODULE_{GLFW,IMGUI,NANOVG,NET,FFI}=OFF \
      "$@"
  )
}

cfg-tcc() {
  (
    build=$(cc -dumpmachine | sed 's|-pc-|-|g')
    host=${build/-gnu/-tcc}
    : ${builddir=build/$host}
    prefix=/usr/local
    includedir=/usr/lib/$build/tcc/include
    libdir=/usr/lib/$build/tcc/
    bindir=/usr/bin

    CC=${TCC:-tcc} \
      cfg \
      "$@"
  )
}

cfg-android64() {
  (
    : ${builddir=build/android64}
    cfg -DCMAKE_INSTALL_PREFIX=/opt/aarch64-linux-android/sysroot/usr -DCMAKE_TOOLCHAIN_FILE=${TOOLCHAIN:-/opt/cmake-toolchains/android64.cmake} -DANDROID_NATIVE_API_LEVEL=21 -DPKG_CONFIG_EXECUTABLE=aarch64-linux-android-pkg-config -DCMAKE_PREFIX_PATH=/opt/aarch64-linux-android/sysroot/usr -DCMAKE_MAKE_PROGRAM=/usr/bin/make "$@"
  )
}
 
cfg-emscripten() {
 (CC="emcc" CXX="em++" \
  LDFLAGS="-sWASM=1 -sLLD_REPORT_UNDEFINED" \
  CFLAGS="-sUSE_PTHREADS=0 -DEMSCRIPTEN=1" \
  CXXFLAGS="-sUSE_PTHREADS=0 -DEMSCRIPTEN=1" \
  TOOLCHAIN="${EMSCRIPTEN:=$(dirname $(which emcc))}/cmake/Modules/Platform/Emscripten.cmake" \
  builddir=build/emscripten \
  cfg \
    -DCMAKE_EXE_LINKER_FLAGS="-s WASM=1 -sEXPORTED_RUNTIME_METHODS=['callMain'] -sINVOKE_RUN=0" \
    -DCMAKE_EXECUTABLE_SUFFIX=".html" \
    -DENABLE_SHARED=OFF \
    -DBUILD_SHARED_LIBS=OFF \
    -DENABLE_PIC=FALSE \
    "$@")
}
 
cfg-wasi() {
  (
    build=$(gcc -dumpmachine | sed 's|-pc-|-|g')
    host=${build/-gnu/-wasi}
    builddir=build/wasm32-unknown-wasi

    prefix=/opt/wasi-sdk
    libdir=$prefix/lib
    bindir=$prefix/bin

    export TOOLCHAIN=/opt/cmake-toolchains/wasi-sdk.cmake

    CFLAGS="-w -D_WASI_EMULATED_SIGNAL" \
      cfg \
      -DCMAKE_INSTALL_PREFIX="$prefix" \
      -DMODULE_{GLFW,IMGUI,NANOVG,NET,FFI}=OFF \
      "$@"
  )
}

cfg-wasienv() {
  (
    build=$(gcc -dumpmachine | sed 's|-pc-|-|g')
    host=${build/-gnu/-wasienv}
    builddir=build/wasm32-unknown-wasienv

    prefix=/opt/wasienv
    libdir=$prefix/lib
    bindir=$prefix/bin

    export TOOLCHAIN=/opt/cmake-toolchains/wasienv.cmake

    CFLAGS="-w -D_WASI_EMULATED_SIGNAL" \
      cfg \
      -DCMAKE_INSTALL_PREFIX="$prefix" \
      -DMODULE_{GLFW,IMGUI,NANOVG,NET,FFI}=OFF \
      "$@"
  )
}
 
cfg-cosmo() {
  (
    : ${cosmo:=/opt/cosmopolitan/cosmocc}
    PATH=$cosmo/bin:$PATH
    : ${build:=$(gcc -dumpmachine | sed 's|-pc-|-|g')}
    : ${host:=x86_64-unknown-cosmo}
    : ${builddir:=build/cosmopolitan}
    : ${prefix:=/opt/cosmopolitan/cosmos}
    : ${CC:=x86_64-unknown-cosmo-cc}
    : ${CXX:=x86_64-unknown-cosmo-c++}
    : ${AR:=x86_64-unknown-cosmo-ar}
    export PATH CC CXX AR build host builddir prefix
    CFLAGS="${CFLAGS:+$CFLAGS }-mcosmo" CXXFLAGS="${CXXFLAGS:+$CXXFLAGS }-mcosmo" \
    STATIC=yes cfg -DCMAKE_SYSTEM_NAME=Linux \
      -DLINK_STATIC=ON -DBUILD_SHARED=OFF -DBUILD_SHARED_LIBS=OFF \
      -DMODULE_{GLFW,IMGUI,NANOVG,FFI,LWS}=OFF \
      -DMODULE_{ARCHIVE,MAGIC,MYSQL,PGSQL,SQLITE,SERIAL,GPIO,BCRYPT}=OFF \
      "$@"
  )
}

cfg-aarch64() {
 (: ${build=$(cc -dumpmachine | sed 's|-pc-|-|g')}
  : ${host=aarch64-${build#*-}}
  : ${builddir=build/$host}

  : ${prefix=/usr/aarch64-linux-gnu/sysroot/usr/local}

  : ${TOOLCHAIN=/opt/cmake-toolchains/aarch64-linux-gnu.toolchain.cmake}
  : ${PKG_CONFIG=aarch64-linux-gnu-pkg-config}
  export prefix TOOLCHAIN PKG_CONFIG

  cfg "$@")
}

cfg-rpi4() {
 (TOOLCHAIN=/opt/cmake-toolchains/rpi4.toolchain.cmake
  : ${builddir=build/rpi4}
  : ${prefix=/usr/local}
  cfg "$@") 
}
