# Overtone

A sound enhancement module for the Xiaomi 11T Pro (vili) on Android 17 with APatch:
a native effect engine that runs inside the phone's audio effect HAL, plus a
frontend for profiles (bass, immersive, vocal and so on).

Status: v0.2 released and running on the device (engine, module, WebUI, headphone
virtualizer). Next: a companion app (quick settings tile, per-headphone and per-app
profiles). See `docs/` and `CHANGELOG.md`.

## Layout

| Path | What |
|---|---|
| `engine/` | The effect library (C, armeabi-v7a), its build script and host tests |
| `engine/data/hrtf.bin` | The headphone virtualizer's filters, compiled into the library (generated, see below) |
| `module/` | The root module: install and boot scripts, the `overtone` CLI, the effects-config patcher, built-in profiles |
| `module/webroot/` | The module's WebUI (KernelSU / APatch), local files only |
| `tests/module/` | Patcher, CLI and profile tests (dash and the phone's `/system/bin/sh` + awk) |
| `tests/webui/` | WebUI tests (node) and a browser preview backed by a fake CLI |
| `tools/build-module.sh` | Builds the engine, runs all tests, packs `dist/Overtone-<version>.zip` |
| `tools/install-dryrun.sh` | Runs the installer against the live device into a scratch dir |
| `tools/fetch-ndk-sysroot.py` | Fetches the ARM32 sysroot + builtins from the official NDK zip |
| `tools/make-hrtf.py` | Generates `engine/data/hrtf.bin` from the SADIE II database |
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

## Virtualizer filters

`engine/data/hrtf.bin` is generated, and committed so builds don't need the dataset or
numpy. To regenerate it (after changing `tools/make-hrtf.py`):

1. Download `D1.zip` (KU100 dummy head, 117 MB) from the SADIE II database,
   https://zenodo.org/records/12092466, and unzip it.
2. `pkg install python-numpy python-scipy`
3. `python3 tools/make-hrtf.py <unzipped dir>`: prints a summary per preset and rate.

## Releasing

1. Bump `version` and `versionCode` in `module/module.prop`, and add a `CHANGELOG.md` entry.
2. Run `tools/build-module.sh`: it tests, builds `dist/Overtone-<version>.zip` and rewrites
   `update.json` to point at that version's release asset.
3. Merge through a pull request, then publish a GitHub release tagged `<version>` with the zip
   attached. Root managers find it through `update.json` (`updateJson` in `module.prop`).

## License

MIT. `engine/include/effect_abi.h` transcribes Apache-2.0 AOSP headers (noted in the file).
The virtualizer's filters are derived from the SADIE II database (University of York,
Apache-2.0); see `NOTICE` and `LICENSES/Apache-2.0.txt`, both shipped in the module zip.
