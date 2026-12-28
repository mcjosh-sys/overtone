#!/data/data/com.termux/files/usr/bin/bash
# Builds build/libovertone.so: an armeabi-v7a effect library for the phone's
# 32-bit audio effect HAL. Needs Termux clang + lld and the NDK arm sysroot
# subset (python3 tools/fetch-ndk-sysroot.py tools/ndk, run once from the repo root).
set -euo pipefail
cd "$(dirname "$0")"

NDK=../tools/ndk
SYSROOT=$NDK/sysroot
LIBDIR=$SYSROOT/usr/lib/arm-linux-androideabi/30
BUILTINS=$NDK/builtins/libclang_rt.builtins-arm-android.a
[ -f "$BUILTINS" ] || { echo "missing $BUILTINS: run tools/fetch-ndk-sysroot.py tools/ndk" >&2; exit 1; }

OUT=build
mkdir -p "$OUT"

TARGET="--target=armv7a-linux-androideabi30 --sysroot=$SYSROOT"
CFLAGS="$TARGET ${EXTRA_CFLAGS:-} -march=armv7-a -mfpu=neon-vfpv4 -mfloat-abi=softfp -mthumb -std=c11 -O2 -fPIC
  -fvisibility=hidden -ffunction-sections -fdata-sections -fno-math-errno
  -fstack-protector-strong -D_FORTIFY_SOURCE=2 -Wall -Wextra -Werror -Iinclude -Isrc"

OBJS=()
for src in src/*.c; do
    obj=$OUT/$(basename "${src%.c}").o
    clang $CFLAGS -c "$src" -o "$obj"
    OBJS+=("$obj")
done

# Link with -nostdlib so nothing from the Termux (aarch64) environment leaks in:
# explicit crt objects, compiler-rt builtins before libc (so __aeabi_* helpers
# are linked in rather than imported from libc's private symbols), and only
# LLNDK libraries that the vendor linker namespace provides.
clang $TARGET -fuse-ld=lld -shared -nostdlib \
    "$LIBDIR/crtbegin_so.o" "${OBJS[@]}" "$BUILTINS" \
    -L"$LIBDIR" -Wl,--as-needed -lm -llog -lc -ldl "$LIBDIR/crtend_so.o" \
    -Wl,-soname,libovertone.so -Wl,--version-script,overtone.map \
    -Wl,--exclude-libs,ALL -Wl,--gc-sections -Wl,--no-undefined \
    -Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack -Wl,--build-id=sha1 \
    -o "$OUT/libovertone.so"

# Termux's clang driver may inject a RUNPATH pointing into Termux; drop it.
if llvm-readelf -d "$OUT/libovertone.so" | grep -q -E 'RUNPATH|RPATH'; then
    patchelf --remove-rpath "$OUT/libovertone.so"
fi
llvm-strip --strip-unneeded "$OUT/libovertone.so"
echo "built $OUT/libovertone.so ($(stat -c %s "$OUT/libovertone.so") bytes)"
