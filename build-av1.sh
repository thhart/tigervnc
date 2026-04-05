#!/bin/bash
# build-av1.sh — Build TigerVNC with AV1 encoding on openSUSE Leap
# Copyright 2026 ITTH GmbH & Co. KG
#
# Usage: scp this script + the source to the target host, then run:
#   ./build-av1.sh
#
# Prerequisites are installed automatically (requires root/sudo).

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="$SCRIPT_DIR/build-av1"
PREFIX="/usr/local"
NPROC=$(nproc)

echo "=== TigerVNC AV1 Build Script ==="
echo "Host: $(hostname)"
echo "Cores: $NPROC"
echo ""

# --- Step 1: Install build dependencies ---
echo "--- Installing build dependencies ---"
if command -v zypper &>/dev/null; then
    zypper install -y -n \
        gcc13 gcc13-c++ libstdc++6-devel-gcc13 \
        cmake cmake-full \
        make pkg-config \
        libjpeg8-devel libpixman-1-0-devel \
        libgnutls-devel pam-devel \
        libXtst-devel libXdamage-devel libXrandr-devel libXfixes-devel \
        fltk-devel \
        gettext-tools \
        nasm yasm \
        xorg-x11-server-source \
        autoconf automake libtool \
        xorg-x11-util-devel xorg-x11-fonts-devel \
        libXfont2-devel libepoxy-devel Mesa-libGL-devel \
        libdrm-devel systemd-devel libXau-devel libxshmfence-devel \
        libpciaccess-devel \
        2>/dev/null || true
    echo "zypper dependencies installed"
elif command -v apt-get &>/dev/null; then
    apt-get install -y \
        gcc-13 g++-13 \
        cmake pkg-config \
        libjpeg-dev libpixman-1-dev \
        libgnutls28-dev libpam0g-dev \
        libxtst-dev libxdamage-dev libxrandr-dev libxfixes-dev \
        libfltk1.3-dev \
        gettext nasm \
        git \
        2>/dev/null || true
    echo "apt dependencies installed"
fi

# Use GCC 13 if available
if [ -x /usr/bin/gcc-13 ]; then
    export CC=/usr/bin/gcc-13
    export CXX=/usr/bin/g++-13
    echo "Using GCC 13: $CC"
elif [ -x /usr/bin/gcc-12 ]; then
    export CC=/usr/bin/gcc-12
    export CXX=/usr/bin/g++-12
    echo "Using GCC 12: $CC"
elif [ -x /usr/bin/gcc-11 ]; then
    export CC=/usr/bin/gcc-11
    export CXX=/usr/bin/g++-11
    echo "Using GCC 11: $CC"
fi

# --- Step 2: Build SVT-AV1 from source ---
SVT_AV1_DIR="$SCRIPT_DIR/svt-av1"
SVT_AV1_INSTALL="$PREFIX"

if ! pkg-config --exists SvtAv1Enc 2>/dev/null; then
    echo ""
    echo "--- Building SVT-AV1 from source ---"
    if [ ! -d "$SVT_AV1_DIR" ]; then
        echo "Downloading SVT-AV1 v2.3.0..."
        mkdir -p "$SVT_AV1_DIR"
        curl -sL https://gitlab.com/AOMediaCodec/SVT-AV1/-/archive/v2.3.0/SVT-AV1-v2.3.0.tar.gz | \
            tar xz --strip-components=1 -C "$SVT_AV1_DIR"
    fi
    mkdir -p "$SVT_AV1_DIR/build"
    cd "$SVT_AV1_DIR/build"
    cmake .. \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX="$SVT_AV1_INSTALL" \
        -DBUILD_SHARED_LIBS=ON \
        -DBUILD_APPS=OFF \
        -DBUILD_DEC=OFF \
        -DBUILD_TESTING=OFF
    make -j"$NPROC"
    make install
    ldconfig 2>/dev/null || true
    echo "SVT-AV1 installed to $SVT_AV1_INSTALL"
else
    echo "SVT-AV1 already installed: $(pkg-config --modversion SvtAv1Enc)"
fi

# Ensure pkg-config can find SVT-AV1
export PKG_CONFIG_PATH="$SVT_AV1_INSTALL/lib64/pkgconfig:$SVT_AV1_INSTALL/lib/pkgconfig:$PKG_CONFIG_PATH"

# --- Step 3: Build TigerVNC with AV1 ---
echo ""
echo "--- Preparing Xorg server source for Xvnc build ---"
XSERVER_SRC="$SCRIPT_DIR/unix/xserver"
if [ -d /usr/src/xserver ] && [ ! -f "$XSERVER_SRC/configure.ac" ]; then
    echo "Copying Xorg server source into TigerVNC tree..."
    cp -r /usr/src/xserver/* "$XSERVER_SRC/"

    # Determine the right patch
    XORG_VER=$(rpm -q --qf '%{VERSION}' xorg-x11-server-source 2>/dev/null | awk -F. '{ print $1 $2 }')
    PATCH_FILE="$SCRIPT_DIR/unix/xserver${XORG_VER}.patch"
    if [ -f "$PATCH_FILE" ]; then
        echo "Applying patch: $PATCH_FILE"
        cd "$XSERVER_SRC"
        patch -p1 < "$PATCH_FILE" || true
        autoreconf -fiv 2>/dev/null || true
        cd "$SCRIPT_DIR"
    else
        echo "WARNING: No patch found for Xorg $XORG_VER (tried $PATCH_FILE)"
    fi
elif [ -f "$XSERVER_SRC/configure.ac" ]; then
    echo "Xorg server source already in place"
else
    echo "WARNING: /usr/src/xserver not found — Xvnc will NOT be built"
    echo "         Install: zypper install xorg-x11-server-source"
fi

echo ""
echo "--- Building TigerVNC with AV1 encoding ---"
mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"

cmake "$SCRIPT_DIR" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" \
    -DENABLE_AV1=ON \
    -DENABLE_H264=AUTO \
    -DCMAKE_C_COMPILER="${CC:-gcc}" \
    -DCMAKE_CXX_COMPILER="${CXX:-g++}"

make -j"$NPROC"

# --- Step 4: Build Xvnc (requires Xorg server source + autotools) ---
XSERVER_DIR="$SCRIPT_DIR/unix/xserver"
if [ -f "$XSERVER_DIR/configure.ac" ]; then
    echo ""
    echo "--- Building Xvnc (Xorg server + VNC) ---"
    cd "$XSERVER_DIR"

    if [ ! -f configure ]; then
        autoreconf -fiv 2>&1 | tail -5
    fi

    if [ ! -f Makefile ]; then
        ./configure \
            --disable-xorg --disable-xnest --disable-xvfb --disable-dmx \
            --disable-xwin --disable-xephyr --disable-kdrive --disable-xwayland \
            --with-pic --disable-static \
            --with-default-font-path="/usr/share/fonts/misc" \
            --enable-glx --disable-dri --enable-dri2 --disable-dri3 \
            --disable-unit-tests \
            --disable-config-hal \
            --disable-config-udev \
            --without-dtrace \
            --disable-devel-docs \
            --disable-selective-werror \
            CC="${CC:-gcc}" CXX="${CXX:-g++}" \
            2>&1 | tail -20
    fi

    make TIGERVNC_BUILDDIR="$BUILD_DIR" -j"$NPROC" 2>&1 | tail -10

    if [ -f hw/vnc/Xvnc ]; then
        echo "Xvnc built successfully!"
        ls -la hw/vnc/Xvnc
    else
        echo "WARNING: Xvnc build failed — only x0vncserver available"
    fi
fi

echo ""
echo "=== Build complete ==="
echo "Binaries in: $BUILD_DIR"
echo ""
echo "Binaries in: $BUILD_DIR"
if [ -f "$XSERVER_DIR/hw/vnc/Xvnc" ]; then
    echo "Xvnc:          $XSERVER_DIR/hw/vnc/Xvnc"
fi
echo "x0vncserver:   $BUILD_DIR/unix/x0vncserver/x0vncserver"
echo ""
echo "To install (replaces system TigerVNC):"
echo "  cd $BUILD_DIR && make install"
if [ -f "$XSERVER_DIR/hw/vnc/Xvnc" ]; then
    echo "  cd $XSERVER_DIR/hw/vnc && make install TIGERVNC_BUILDDIR=$BUILD_DIR"
fi
echo ""
echo "To restart VNC with AV1 support:"
echo "  vncserver -kill :1"
echo "  vncserver :1 -geometry 1920x1080"
echo ""
echo "For x0vncserver with AV1, recommended settings:"
echo "  x0vncserver -PollingCycle=16 -MaxProcessorUsage=95 -FrameRate=60"
