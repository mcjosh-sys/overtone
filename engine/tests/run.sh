#!/data/data/com.termux/files/usr/bin/bash
# Builds the engine and its tests for the Termux host (aarch64, ASan/UBSan) and as
# armeabi-v7a executables with the engine's real flags (the phone runs 32-bit
# processes, and the HAL that loads the engine is 32-bit), then runs them.
#   host_test: the AELI entry points, the control thread and status file
#   dsp_test:  the DSP blocks and the config parser
set -euo pipefail
cd "$(dirname "$0")/.."
OUT=build/host
mkdir -p "$OUT"
CTL="$PWD/$OUT/otdir"
COMMON=(-std=c11 -Wall -Wextra -Werror -Wno-unused-result -Iinclude -Isrc "-DOT_DIR=\"$CTL\"")

for t in host_test dsp_test; do
    clang "${COMMON[@]}" -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer \
        src/*.c "tests/$t.c" -llog -lm -o "$OUT/$t"
    "./$OUT/$t"
done
# The scalar fallback of the NEON biquads.
clang "${COMMON[@]}" -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -DOT_NO_NEON \
    src/*.c tests/dsp_test.c -llog -lm -o "$OUT/dsp_test_scalar"
echo "-- scalar dsp_test:"
"./$OUT/dsp_test_scalar"

NDK=../tools/ndk
SYSROOT=$NDK/sysroot
LIBDIR=$SYSROOT/usr/lib/arm-linux-androideabi/30
if [ -f "$NDK/builtins/libclang_rt.builtins-arm-android.a" ]; then
    T=(--target=armv7a-linux-androideabi30 "--sysroot=$SYSROOT")
    for t in host_test dsp_test; do
        OBJ=$(mktemp -d "$OUT/obj.XXXXXX")
        for f in src/*.c "tests/$t.c"; do
            clang "${T[@]}" -march=armv7-a -mfpu=neon-vfpv4 -mfloat-abi=softfp -mthumb -O2 -fPIE \
                -fno-math-errno "${COMMON[@]}" -c "$f" -o "$OBJ/$(basename "$f" .c).o"
        done
        clang "${T[@]}" -fuse-ld=lld -nostdlib -pie "$LIBDIR/crtbegin_dynamic.o" "$OBJ"/*.o \
            "$NDK/builtins/libclang_rt.builtins-arm-android.a" -L"$LIBDIR" -lm -llog -lc -ldl \
            "$LIBDIR/crtend_android.o" -Wl,--dynamic-linker=/system/bin/linker -o "$OUT/${t}_arm32"
        rm -rf "$OBJ"
        if command -v patchelf >/dev/null; then patchelf --remove-rpath "$OUT/${t}_arm32"; fi
        echo "-- arm32 $t:"
        env -u LD_PRELOAD -u LD_LIBRARY_PATH "./$OUT/${t}_arm32"
    done
fi
