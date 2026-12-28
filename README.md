# Overtone

A sound enhancement module for the Xiaomi 11T Pro (vili) on Android 17 with APatch:
a native effect engine that runs inside the phone's audio effect HAL, plus a
frontend for profiles (bass, immersive, vocal and so on).

Status: Phase 0 done (architecture verified on the device). See `docs/`.

## Layout

| Path | What |
|---|---|
| `engine/` | The effect library (C, armeabi-v7a), its build script and host tests |
| `tools/fetch-ndk-sysroot.py` | Fetches the ARM32 sysroot + builtins from the official NDK zip |
| `tools/spike.sh` | Phase 0 test harness: live bind mounts, no module |
| `docs/options.md` | Options analysis that led to this design |
| `docs/phase0-results.md` | What was verified on the device |

## Build and test (on the phone, in Termux)

    python3 tools/fetch-ndk-sysroot.py tools/ndk   # once
    engine/tests/run.sh                            # engine, DSP and config tests (aarch64 + arm32)
    engine/build.sh                                # engine/build/libovertone.so

## License

MIT. `engine/include/effect_abi.h` transcribes Apache-2.0 AOSP headers (noted in the file).
