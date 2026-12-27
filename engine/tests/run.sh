#!/data/data/com.termux/files/usr/bin/bash
# Builds the engine sources natively for the Termux host and runs the host tests.
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p build/host
clang -std=c11 -O1 -g -Wall -Wextra -Werror -Wno-unused-result -fsanitize=address,undefined -fno-omit-frame-pointer \
    -Iinclude -Isrc src/*.c tests/host_test.c -llog -lm -o build/host/host_test
./build/host/host_test

# Same tests built as an armeabi-v7a executable with the engine's real flags,
# run directly (the phone supports 32-bit processes). Exercises the exact
# codegen the 32-bit HAL loads.
NDK=../tools/ndk
SYSROOT=$NDK/sysroot
LIBDIR=$SYSROOT/usr/lib/arm-linux-androideabi/30
if [ -f "$NDK/builtins/libclang_rt.builtins-arm-android.a" ]; then
    T="--target=armv7a-linux-androideabi30 --sysroot=$SYSROOT"
    clang $T -march=armv7-a -mfpu=neon -mfloat-abi=softfp -mthumb -std=c11 -O2 -fPIE -fno-math-errno \
        -Wall -Wextra -Werror -Wno-unused-result -Iinclude -Isrc -c src/*.c tests/host_test.c
    mv ./*.o build/host/
    clang $T -fuse-ld=lld -nostdlib -pie "$LIBDIR/crtbegin_dynamic.o" build/host/*.o \
        "$NDK/builtins/libclang_rt.builtins-arm-android.a" -L"$LIBDIR" -lm -llog -lc -ldl \
        "$LIBDIR/crtend_android.o" -Wl,--dynamic-linker=/system/bin/linker -o build/host/host_test_arm32
    rm -f build/host/*.o
    if command -v patchelf >/dev/null; then patchelf --remove-rpath build/host/host_test_arm32; fi
    echo "-- arm32:"
    env -u LD_PRELOAD -u LD_LIBRARY_PATH ./build/host/host_test_arm32
fi
