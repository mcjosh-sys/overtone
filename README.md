# Overtone

A sound enhancement module for the Xiaomi 11T Pro (vili) on Android 17 with APatch:
a native effect engine that runs inside the phone's audio effect HAL, plus a
frontend for profiles (bass, immersive, vocal and so on).

Status: Phase 1 in progress. The engine and the module are built and tested; the
first install on the device is next. See `docs/`.

## Layout

| Path | What |
|---|---|
| `engine/` | The effect library (C, armeabi-v7a), its build script and host tests |
| `module/` | The root module: install and boot scripts, the `overtone` CLI, the effects-config patcher, built-in profiles |
| `module/webroot/` | The module's WebUI (KernelSU / APatch), local files only |
| `tests/module/` | Patcher, CLI and profile tests (dash and the phone's `/system/bin/sh` + awk) |
| `tests/webui/` | WebUI tests (node) and a browser preview backed by a fake CLI |
| `tools/build-module.sh` | Builds the engine, runs all tests, packs `dist/Overtone-<version>.zip` |
| `tools/install-dryrun.sh` | Runs the installer against the live device into a scratch dir |
| `tools/fetch-ndk-sysroot.py` | Fetches the ARM32 sysroot + builtins from the official NDK zip |
| `tools/spike.sh` | Phase 0 test harness: live bind mounts, no module |
| `docs/config-format.md` | Settings, profile and status formats; the CLI contract |
| `docs/options.md` | Options analysis that led to this design |
| `docs/phase0-results.md` | What was verified on the device |

## Build and test (on the phone, in Termux)

    python3 tools/fetch-ndk-sysroot.py tools/ndk   # once
    engine/tests/run.sh                            # engine, DSP and config tests (aarch64 + arm32)
    engine/build.sh                                # engine/build/libovertone.so
    tests/module/run.sh                            # patcher, CLI, profiles
    node tests/webui/run.js                        # WebUI tests
    tools/build-module.sh                          # all of the above, then dist/Overtone-<version>.zip
    tests/webui/preview.sh                         # WebUI preview with a fake CLI

## Releasing

1. Bump `version` and `versionCode` in `module/module.prop`, and add a `CHANGELOG.md` entry.
2. Run `tools/build-module.sh`: it tests, builds `dist/Overtone-<version>.zip` and rewrites
   `update.json` to point at that version's release asset.
3. Merge through a pull request, then publish a GitHub release tagged `<version>` with the zip
   attached. Root managers find it through `update.json` (`updateJson` in `module.prop`).

## License

MIT. `engine/include/effect_abi.h` transcribes Apache-2.0 AOSP headers (noted in the file).
