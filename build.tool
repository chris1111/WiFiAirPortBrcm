#!/bin/bash
# Builds WiFiAirPortBrcm.kext (double-click). Needs Xcode or the Command Line Tools.
cd "$(dirname "$0")" || exit 1
NAME=WiFiAirPortBrcm
KEXT="build/$NAME.kext"
# What the build needs on the way stays out of the folder build: only the kext and check.tool are in it at the end
WORK="$(mktemp -d "${TMPDIR:-/tmp}/$NAME.XXXXXX")" || exit 1
trap 'rm -rf "$WORK"' EXIT
LOG="$WORK/build.log"

finish() { echo; echo "$1"; [ "$2" = 0 ] || rm -rf build; exit "$2"; }

rm -rf build; mkdir -p "$KEXT/Contents/MacOS" "$WORK/objects"
# The version is written in one place: CFBundleShortVersionString of Info.plist
VERSION="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' Info.plist 2>/dev/null)"
[ -n "$VERSION" ] || finish "No CFBundleShortVersionString in Info.plist" 1
SDK="$(xcrun --sdk macosx --show-sdk-path 2>/dev/null)"
[ -n "$SDK" ] || finish "Xcode or the Command Line Tools were not found." 1
HEADERS="$SDK/System/Library/Frameworks/Kernel.framework/Headers"
[ -d "$HEADERS/IOKit/network" ] || finish "Kernel headers were not found in $SDK" 1

# Broadcom's microcode and tables come from Broadcom's own download (once), never from this project.
# scripts/bcm4360-fwcut.py checks the SHA-256 of Broadcom's file before it takes anything out.
TARBALL=hybrid-v35_64-nodebug-pcoem-6_30_223_271.tar.gz
PYTHON="$(xcrun --find python3 2>/dev/null || command -v python3)"
[ -n "$PYTHON" ] || finish "python3 was not found (it comes with the Command Line Tools)." 1
cut_data() { [ -s "broadcom/$TARBALL" ] && "$PYTHON" scripts/bcm4360-fwcut.py "broadcom/$TARBALL" "$WORK/broadcom-data.bin" 2>>"$LOG"; }
mkdir -p broadcom
# What was downloaded once is kept for the next versions of the project, too
KEPT="$HOME/Library/Caches/$NAME"; mkdir -p "$KEPT"
keep() { cp -f "broadcom/$1" "$KEPT/$1" 2>/dev/null; }
again() { [ -s "$KEPT/$1" ] && cp -f "$KEPT/$1" "broadcom/$1"; }
# download <address> <file>: goes on where a slow or broken connection stopped, up to 5 times
download() {
    local PART="$WORK/part" TRY
    rm -f "$PART"
    for TRY in 1 2 3 4 5; do
        curl -fL -C - --connect-timeout 20 --speed-limit 500 --speed-time 30 -o "$PART" "$1" 2>>"$LOG" &&
            { mv -f "$PART" "broadcom/$2"; return 0; }
        [ -s "$PART" ] || return 1
        echo "   the connection stopped, going on"
        sleep 2
    done
    return 1
}
if cut_data; then
    keep "$TARBALL"
elif again "$TARBALL" && cut_data; then
    echo "Broadcom's file is still here from the last build"
else
    for URL in "https://docs.broadcom.com/docs-and-downloads/docs/linux_sta/$TARBALL" \
               "https://web.archive.org/web/2024id_/https://docs.broadcom.com/docs-and-downloads/docs/linux_sta/$TARBALL"; do
        echo "Downloading $URL"
        download "$URL" "$TARBALL" && cut_data && { keep "$TARBALL"; break; }
    done
fi
[ -s "$WORK/broadcom-data.bin" ] || { cat "$LOG"; finish "Broadcom's file could not be downloaded or is not the right one.
Download $TARBALL yourself, put it in the folder 'broadcom' and start build.tool again." 1; }

# The 802.11n cards have a microcode of their own. Broadcom gives it to the Linux firmware collection as two files.
SUM_N=24668c702e723d2b1caebda047ee975ce16d7edf23788bc447dc12bcaf246b0f
SUM_N_HDR=4aaa2ba62983d64b65f351908c59062a8a7c99100d190904c0e780d7c30f0dd0
right() { [ -s "broadcom/$1" ] && [ "$(shasum -a 256 "broadcom/$1" | cut -d' ' -f1)" = "$2" ]; }
fetch() {
    right "$1" "$2" && { keep "$1"; return 0; }
    again "$1" && right "$1" "$2" && return 0
    for FROM in "https://raw.githubusercontent.com/endlessm/linux-firmware/master/brcm" \
                "https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/brcm" \
                "https://gitlab.com/kernel-firmware/linux-firmware/-/raw/main/brcm"; do
        echo "Downloading $FROM/$1"
        download "$FROM/$1" "$1" && right "$1" "$2" && { keep "$1"; return 0; }
    done
    return 1
}
if fetch bcm43xx_hdr-0.fw "$SUM_N_HDR" && fetch bcm43xx-0.fw "$SUM_N"; then
    cat broadcom/bcm43xx_hdr-0.fw broadcom/bcm43xx-0.fw >"$WORK/broadcom-n.bin"
else
    finish "The microcode of the 802.11n cards (bcm43xx-0.fw, bcm43xx_hdr-0.fw) could not be downloaded.
Take both from the folder brcm of linux-firmware, put them in the folder 'broadcom' and start build.tool again." 1
fi

# On a failure show the errors, not every warning of the build
failed() { grep -A 3 -E "error:|Undefined symbols" "$LOG" | head -60; [ "${PIPESTATUS[0]}" = 0 ] || tail -n 20 "$LOG"; }
FLAGS=(-target x86_64-apple-macos11.0 -isysroot "$SDK" -mkernel -Os -fno-builtin -fno-common -fno-stack-check
       -D_FORTIFY_SOURCE=0 -nostdinc -isystem "$HEADERS" -DKERNEL -DKERNEL_PRIVATE -DDRIVER_PRIVATE -DAPPLE -DNeXT
       -DBCM4360_OSL "-DWAB_VERSION=\"$VERSION\"" -Iengine/include -Iengine/core -fno-strict-aliasing -fwrapv -fno-delete-null-pointer-checks
       -Wall -Wno-deprecated-declarations -Wno-inconsistent-missing-override)
# Static objects must be destroyed the kext way, not through an exit handler the kernel does not have
EXTRA=()
if echo 'int a;' | xcrun clang -x c - -target x86_64-apple-macos11.0 -mllvm -disable-atexit-based-global-dtor-lowering \
        -c -o "$WORK"/objects/probe.o 2>/dev/null; then
    EXTRA=(-mllvm -disable-atexit-based-global-dtor-lowering)
fi
OBJECTS=()
for SOURCE in src/*.cpp; do
    OBJECT="$WORK/objects/$(basename "$SOURCE" .cpp).o"
    echo "Compiling $SOURCE"
    xcrun clang++ "${FLAGS[@]}" -std=c++17 -fapple-kext -fno-exceptions -fno-rtti -fno-use-cxa-atexit \
        ${EXTRA[@]+"${EXTRA[@]}"} -c "$SOURCE" -o "$OBJECT" 2>>"$LOG" || { failed; finish "BUILD FAILED" 1; }
    OBJECTS+=("$OBJECT")
done
echo "Compiling the card engine"
for SOURCE in src/*.c engine/*/*.c; do
    case "$SOURCE" in engine/lib/iovar.c|engine/lib/module.c|engine/mac/offload.c|engine/phy/phy_todo.c) continue ;; esac
    OBJECT="$WORK/objects/$(echo "${SOURCE%.c}" | tr / _).o"
    xcrun clang "${FLAGS[@]}" -std=gnu11 -c "$SOURCE" -o "$OBJECT" 2>>"$LOG" || { failed; finish "BUILD FAILED: $SOURCE" 1; }
    OBJECTS+=("$OBJECT")
done
echo "Compiling the engine of the 802.11n cards"
FLAGS_N=(-Iengine-n/shim -Iengine-n/include -Iengine-n/smac -Iengine-n/smac/phy -Iengine-n)
for SOURCE in engine-n/*.c engine-n/smac/*.c engine-n/smac/phy/*.c; do
    OBJECT="$WORK/objects/$(echo "${SOURCE%.c}" | tr / _).o"
    xcrun clang "${FLAGS_N[@]}" "${FLAGS[@]}" -std=gnu11 -w -c "$SOURCE" -o "$OBJECT" 2>>"$LOG" || { failed; finish "BUILD FAILED: $SOURCE" 1; }
    OBJECTS+=("$OBJECT")
done
xcrun clang -target x86_64-apple-macos11.0 -I "$WORK" -c src/Data.S -o "$WORK"/objects/Data.o 2>>"$LOG" || { failed; finish "BUILD FAILED" 1; }
OBJECTS+=("$WORK"/objects/Data.o)

echo "Linking"
xcrun clang++ -target x86_64-apple-macos11.0 -isysroot "$SDK" -nostdlib -Xlinker -kext \
    "${OBJECTS[@]}" -L"$SDK/usr/lib" -lkmod \
    -o "$KEXT/Contents/MacOS/$NAME" 2>>"$LOG" || { failed; finish "BUILD FAILED" 1; }
cp Info.plist "$KEXT/Contents/Info.plist"
plutil -replace CFBundleVersion -string "$VERSION" "$KEXT/Contents/Info.plist" || finish "Info.plist is not valid" 1
plutil -lint "$KEXT/Contents/Info.plist" >/dev/null || finish "Info.plist is not valid" 1

file "$KEXT/Contents/MacOS/$NAME" | grep -q "kext bundle x86_64" || finish "The result is not an x86_64 kext" 1
nm -u "$KEXT/Contents/MacOS/$NAME" | grep -q '___cxa_atexit' && finish "BUILD FAILED: ___cxa_atexit is referenced" 1
# Names a newer SDK may bring in and macOS 11 does not have
NEWER="$(nm -u "$KEXT/Contents/MacOS/$NAME" | grep -E 'NetworkController(20allocatePacketNoWait|18setHardwareAssists)|OSObject_typed|IOMallocTypeImpl|kalloc_type|IOUserClient2022')"
[ -z "$NEWER" ] || { echo "$NEWER" | tee -a "$LOG"; finish "BUILD FAILED: these names do not exist on macOS 11" 1; }
sed "s/WAB-132/WAB-${VERSION//./}/g" check.tool >build/check.tool && chmod +x build/check.tool || finish "check.tool could not be copied" 1
[ -n "$CI" ] || open -R "$KEXT"
finish "BUILD OK: $KEXT" 0
