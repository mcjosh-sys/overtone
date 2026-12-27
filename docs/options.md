# Sound enhancement module for vili (Xiaomi 11T Pro): options analysis

Date: 2026-12-27. The device facts below were checked on the phone on that date; web sources carry dates where they matter. Anything marked "unverified" or "inference" has not been confirmed.

**Decision (2026-12-27):** the recommended hybrid (H1) was chosen: our own MIT-licensed engine (option C) plus the volume-listener restore (E1), WebUI and CLI first, a priv-app later, speakers and headphones, no proprietary blobs. Phase 0 results are in [phase0-results.md](phase0-results.md).

## 1. Bottom line

The recommended path is to build our own module around a small 32-bit effect library. The phone's vendor effect HAL would load it from a `<postprocess>` music entry in `/vendor/etc/audio/sku_lahaina/audio_effects.xml`, and the library would take its settings from a config file in `/data/vendor/audio`.

The first frontend would be a module WebUI plus a root CLI, the same pattern as static_battery. A small Java app, installed by the module as a priv-app, would come later for the Quick Settings tile, auto-switching and per-app profiles.

This fits the phone well, for four reasons:
- The effect host is a 32-bit HIDL 7.0 process that still loads classic effect plugin libraries.
- Vendor SELinux policy already lets that process read and inotify-watch `/data/vendor/audio`.
- The features you asked for (parametric EQ, virtual bass, stereo width, crossfeed, limiter) are small, cheap DSP blocks we can write ourselves.
- Our own code can stay MIT.

Whether to write every block ourselves or fork JamesDSP (GPL) for the convolver and HRTF parts is your licensing call. Dolby and MiSound can technically be brought back, but they depend on proprietary blobs that cannot be published, and MiSound is unproven on non-MIUI ROMs. Treat both as optional private experiments, not the foundation.

Before writing any DSP, run three short device tests (Section 6):
1. Does a `<postprocess>` music effect attach to Spotify and YT Music?
2. Does a test library load from a Hybrid Mount overlay with correct SELinux labels?
3. Does disabling the module recover audio cleanly?

## 2. What this phone gives us to work with

### Effect host and config
- The audio HAL is HIDL `android.hardware.audio@7.0` plus `audio.effect@7.0`, both hosted in `android.hardware.audio.service`. No AIDL effect HAL is registered.
- That process is 32-bit: ELFCLASS32, domain `hal_audio_default`, uid audioserver (1041), gid audio (1005). It loads every effect from `/vendor/lib/soundfx`. The factory search order is `/odm/lib/soundfx` (absent), then `/vendor/lib/soundfx`, then `/system/lib/soundfx` (absent).
- audioserver is 64-bit and loads no effect libraries. It only parses the config.
- Consequence: any effect library we ship, or any community engine we adopt, must be armeabi-v7a. arm64-only builds never load.
- The config both processes actually use is `/vendor/etc/audio/sku_lahaina/audio_effects.xml`. The search order is `/odm/etc`, then `/vendor/etc/audio/sku_${ro.boot.product.vendor.sku}`, then `/vendor/etc`, then `/system/etc`. The sku is `lahaina` and there is no `/odm/etc` copy.
- Patching only `/vendor/etc/audio_effects.xml` does nothing. Worse, if the sku copy is unreadable or malformed, the HAL silently falls back to the next file (both `parse()` and `resolveLibrary()` test `access(R_OK)`). The HAL and audioserver can then end up using different configs.
- The vendor partition is built by the ROM: Android 17 vendor, no VNDK, `ro.board.api_level=202604`, fingerprint spoofed to V816.0.22.0.
  - The HIDL 7.0 wrapper is the ROM's own build; stock shipped `@6.0-impl`.
  - The 32-bit `audio.primary.lahaina.so` is 951545 bytes, against 892416 in the V816.0.5 dump. It is probably a V816.0.22 stock blob, but byte identity has not been checked.
- Vendor linker namespace: it searches `/odm/lib` and `/vendor/lib` and links LLNDK libraries (libc, libm, libdl, liblog, ...) from system.
  - `/vendor/lib/libc++.so` exists, but it uses the platform `std::__1` ABI, which is not compatible with NDK libc++.
  - The practical rule: write the engine in C or no-STL C++ that links only libc, libm, libdl and liblog, or link libc++ statically.

### Effects already present and loaded
- AOSP effects: bundle (EQ), reverb, downmix, LoudnessEnhancer, DynamicsProcessing (`libdynproc`), visualizer. `libhapticgenerator.so` exists but is not declared.
- Qualcomm effects: qcbassboost, qcvirt, qcreverb, `offload_bundle` (`libqcompostprocbundle`, ADSP offload), audiosphere, shoebox, volume_listener.
- The standard effects are effectProxy pairs: a software library plus an ADSP offload library. The offload bundle shows "(no effects)" in `lshal debug android.hardware.audio.effect@7.0::IEffectsFactory/default`, so whether offload EQ really works is unverified. That command is also the way to confirm a new library has loaded.
- The only postprocess entry is `voice_call -> voice_helper`. Stock vili also attached `music_helper` to music, ring, alarm and notification, which feeds the volume level to the HAL for volume-dependent ACDB speaker calibration. The ROM dropped this through a LineageOS sm8350-common commit (2025-06-16). The AOSP-for-vili DerpFest 17 tree keeps the helpers.
- `libqtigef.so` (Qualcomm's effect bridge) is loaded in the HAL right now.

### Output paths and what an effect can reach
| Output | Notes |
|---|---|
| primary | FAST\|PRIMARY, FastMixer, 960 frames (20 ms), float processing, 24-bit HAL |
| deep_buffer | No FastMixer, 1920 frames (40 ms). WhatsApp and X media were seen here today |
| direct_pcm, hifi_playback (USB only), DSD | DIRECT, so effects are rejected |
| compressed_offload | Effects never run here |
| mmap_no_irq_out | `aaudio.mmap_policy=1` (never by default) |
| VoIP | DIRECT\|VOIP_RX, so calls always bypass playback effects |

The AOSP rules that apply (frameworks/av main, checked Dec 2026):
- Effects never process on offload or MMAP threads.
- Any enabled effect that cannot be offloaded invalidates compress-offload tracks and makes the policy refuse offload. Those tracks fall back to PCM, which costs battery.
- DIRECT threads reject processing effects.
- A software effect on a session with FAST tracks is rejected.
- A software session-0 (global) effect sits on only one output at a time. The policy picks it in the order offload > spatializer > deep_buffer > primary, so other outputs playing at the same moment go unprocessed.
- `audio.deep_buffer.media` is unset. Which thread music lands on depends on each app's performance mode. Spotify and YT Music routing has not been checked live.

### Speakers and amps
- Two Cirrus CS35L41 smart amps: 1-0040 (top unit, doubles as earpiece, "RCV") and 1-0041 (bottom). They are fed over TERT_TDM at 96 kHz, 24-bit.
- Each amp's own DSP runs "Protection" firmware (`cs35l41-dsp1-spk-prot*`), with factory calibration from `/mnt/vendor/persist/audio` (6.45 and 6.58 ohm). Qualcomm-side speaker protection is off. A grep of `mixer_paths.xml` alone misses them because they are in `mixer_paths_overlay_static.xml`.
- AMP PCM Gain is 18 out of a maximum of 20. That is about 18.5 of 20.5 dB by the mainline TLV, so only about 2 dB of headroom is left, and the protection sits in front of it anyway.
- Inference, not measured: large bass shelf boosts on the speakers will mostly drive the amp protection into limiting. Speaker bass should therefore be psychoacoustic bass plus a high-pass filter and a limiter.
- `ro.audio.monitorRotation=true`. Whether the HAL swaps L/R on rotation is unverified.
- No `tinymix` is installed, so all amp values above come from XML files, not live mixer state.

### Dolby and MiSound remnants
- Dolby userspace is gone: no libhwdap or libswdap, no DMS service, no `dax-default.xml`, no UI.
- What remains:
  - The ADSP module `capi_v2_dap_cpdp.so`, registered in `adsp_avs_config.acdb` as module 0x100108DB.
  - That ID also appears in the Tutu ACDB topology and calibration files (Global 6, Speaker 78, Headset 156, Bluetooth 78 hits). A 4-byte-aligned search misses some of them.
  - "get dolby scenario" hooks in the HAL, and the `media_codecs_with_dolby_*.xml` files.
- Stock HyperOS shipped `libhwdap.so` (the "dap" effect, UUID 9d4921da-8225-4f29-aefa-39537a04bcaa, run on the ADSP), `libswdap.so` (software DAP), libswgamedap, libswvqe, libmisoundfx, libozoprocessing, `dms@2.0-service` and a vili `dax-default.xml`.
- MiSound remnants:
  - The ADSP firmware contains `Cmisound4_spk_fxLib` and `Cmisound4_headphone_fxLib` (plus karaoke).
  - `misound_res_spk.bin` and `misound_res_headphone.bin` are in `/vendor/lib/rfsa/adsp`.
  - The HAL has MiSound scenario and ACDB-switching code.
  - `/dev/socket/audio_hw_socket` is alive, but the ultrasound proximity sensor shares it, so "alive" says nothing about MiSound.
  - `libmisoundfx.so` and the MiSound app are missing.

### Bluetooth, USB, wired
- A2DP lives in a separate "bluetooth" HAL module (`audio.bluetooth.default`, "a2dp output" mixer port).
  - The offload flag says enabled, but no codec is actually offloaded. PCM is encoded in software, so software effects apply to Bluetooth and ADSP-side effects (MiSound, hwdap) cannot reach it.
  - Codecs: LHDCv5, LDAC, aptX HD, aptX, AAC, SBC. Opus appears only in the priority table. No aptX Adaptive. LE Audio is not initialized.
- USB DACs and headsets go through the primary module with ADSP USB offload. They follow the same FAST and DIRECT rules as the speaker, and ADSP effects could apply to them. There is no BIT_PERFECT port, and system bit-perfect playback is AIDL-HAL-only.
- There is no 3.5 mm jack (spec), but an FSA4480 switch and a WCD938x codec are bound, so passive USB-C analog adapters use the internal headphone amp.

### Spatial audio
- `dumpsys audio`: `mHasSpatializerEffect:false`, STATE_NOT_SUPPORTED, no head tracking. audio_policy reports "Spatializer no supportted".
- The AOSP docs say HAL 7.1 is required. See E9 for why it is not strictly impossible, but it is not a realistic target.

### Control channels, permissions, hidden APIs
- `hal_audio_default` may read, write, create, rename, map and inotify-watch files in `/data/vendor/audio` (label `vendor_audio_data_file`, owner audio:audio, mode 0771). It may also read `vendor.audio.*` properties. Nothing else can write there except `vendor_audioftm` and root (APatch su runs as `u:r:magisk:s0`), so any app must go through su.
- Hidden-API flags read from this device's `framework.jar`:
  - `AudioEffect(UUID,UUID,int,int)` and `setParameter(int[],short[])` are UNSUPPORTED, so any app can call them. That setParameter is limited to 8 bytes of param and 4 bytes of value per call.
  - The `byte[]` setParameter and getParameter family is BLOCKED (test-api).
  - `getParameter(int[],int[]/byte[])` is MAX-TARGET-R.
  - `command()` is MAX-TARGET-P.
- Permission levels:

| Permission | Protection level | What it unlocks |
|---|---|---|
| MODIFY_AUDIO_SETTINGS | normal | Creating session-0 effects |
| MODIFY_AUDIO_ROUTING | signature\|privileged\|role | Full playback configs, needed for per-app rules |
| MODIFY_DEFAULT_AUDIO_EFFECTS | signature\|privileged | Device effects |
| DUMP | signature\|privileged\|development | pm-grantable |

- `ro.control_privapp_permissions` is not enforcing (observed as `log`, and once as empty).
- Module overlay files keep the `system_file` label. The Thermal_Qualcomm overlay in `/vendor/etc` shows this today, and `hal_audio_default` cannot read `system_file`. Module files must be relabeled `vendor_file` (.so) and `vendor_configs_file` (.xml).

### Installed things to be aware of
- ViPER4Android FX 2.7.2.1 (targetSdk 30). It has no driver, and its bundled driver needs libstdc++ plus a Magisk installer.
- MusicFX (priv-app). It attaches EQ, BassBoost and Virtualizer to sessions that broadcast OPEN_AUDIO_EFFECT_CONTROL_SESSION, which could double-process with our engine.
- LSPosed-style zygisk_vector, playintegrityfix and tricky_store. The last two matter for any prop-spoofing port.

### Toolchain and CPU
- Termux clang 21 can produce an ELF32 ARM .so (`--target=armv7a-linux-androideabi30 -nostdlib`, linked against copies of the device's 32-bit libc, libm, libdl and liblog). Caveats:
  - A normal arm32 link fails, because there is no arm compiler-rt and no `crtbegin_so.o`.
  - Clang injects a Termux RUNPATH, which must be stripped.
  - 64-bit division and conversions import `__aeabi_*` from libc's LIBC_PRIVATE. These bind at load time but are fragile.
  - An NDK arm sysroot plus `libclang_rt.builtins-arm` is the cleaner fix. Where to get one for an aarch64 host is not settled.
- CPU, measured on an aarch64 build at 48 kHz, as a share of one A55 core at maximum clock (the 32-bit build has not been measured):

| Block | Cost |
|---|---|
| 10-band stereo biquad EQ | 0.3 to 0.9% |
| Simple virtual-bass chain | about 0.7% |
| Direct 4x256-tap binaural FIR, NEON-vectorized | 3 to 4% |
| Same FIR, scalar | about 15% |

  CPU is not the constraint.

## 3. The options

Effort figures are my rough estimates of full-time weeks for one developer building on the phone with the existing javac/d8/clang flow. They are not measured.

### A. Adopt an existing engine as-is

A1. RootfulViPER4Android (alienware377/RootlessViPER4Android, rootful flavor plus engine module)
- What it is: a GPL-3 fork of RootlessJamesDSP that runs JamesDSP plus native re-implementations of ViPER effects. "RootfulViPER4Android" is a build flavor in that repo, not a separate repo. v4.8.0 was released 2026-12-24; the repo was created 2026-08-02.
- Features:
  - Everything in JamesDSP (EQ, convolver, bass, crossfeed, widener, reverb, Liveprog).
  - ViPER-style Dynamic System, ViPER Bass, Clarity, Spectrum Extension, FET compressor, AGC, Field and Differential surround, Headphone Surround+.
  - Parametric, dynamic, match and per-channel EQ with AutoEQ import; bass exciter, LUFS normalizer, maximizer; a reorderable chain.
  - Per-device settings for speaker, headphones, BT and USB.
- Frontend: its own Kotlin/Compose app. To get our own, we would write an app against its parameter protocol. A WebUI cannot do that (Section 4).
- Effort: under a week to install and evaluate. You get no frontend of your own.
- Risks:
  - The installer patches every `audio_effects*.xml`, including the sku directories.
  - It reuses JamesDSP's file name and UUID (`libjamesdsp.so`, f27317f4-...), so it conflicts with any JamesDSP install.
  - Issue #43: it skips mounting after reboot when another V4A overlay is present.
  - On the plus side it is APatch-aware (handles 11219+ metamodule ordering and lite mode), installs the 32-bit engine for 32-bit HALs, and has a boot watchdog that sets configs aside if audioserver crash-loops.
- Android 17: no report. The only 32-bit HIDL 7.0 report is issue #27 (Redmi A5, Unisoc, Android 15 Go, KernelSU-Next); #43 is a 64-bit HIDL HAL. The README labels the regular module "Android 14 and below", though the installer detects the HAL type.
- License: GPL-3. It bundles 452 ViPER DDC files with no stated license and uses the ViPER name.

A2. ResonanceFX (xeloria/ResonanceFX)
- What it is: its own engine, not JamesDSP. GPL-3.0-or-later. Created 2026-10-19; v2.10.0 released 2026-12-05.
- Features: 28 effects, including PEQ and GEQ, AutoEQ, multiband compressor, 710-position MIT KEMAR HRTF spatial audio with 3DoF head tracking, speaker correction by measuring your own speaker with the mic, and crosstalk-cancelling speaker widening.
- The README says it supports Magisk, KernelSU and APatch, installs a 32-bit engine for 32-bit HALs and finds SKU config files.
- Risks: very young. In issue #19 (2026-11-26) a Samsung user reported "engine not registered", and the log shows the hidden `getParameter([B[B)` call denied by reflection.
- Effort: under a week to evaluate.

A3. Official JamesDSP: ainur_jamesdsp module plus RootlessJamesDSP
- What it is: the Magisk-Modules-Repo `ainur_jamesdsp` v6.1 (last push 2024-04-24). It ships only a 32-bit arm `libjamesdsp.so`, which matches this HAL.
- Frontend options:
  - RootlessJamesDSP root flavor: v1.6.14 build 51 on the nightly server (2025-04-30). Per its BUILD_ROOT.md the author does not actively test root builds.
  - RootlessJamesDSP rootless mode (AudioPlaybackCapture) needs no module at all. It is a zero-risk way to hear JamesDSP presets today, but Spotify, Chrome and SoundCloud block capture, and it adds latency and a capture notification.
- Risks:
  - The installer's bitness check greps `dumpsys media.audio_flinger`, which prints nothing on this HIDL device, so auto-detection would fail.
  - It sets `hidden_api_policy=1` globally and strips other music postprocess effects.
- Status: the last GitHub release is v1.6.13 (2024-12-23). The 2026-12-04 commit is a localization merge; the last feature work was July 2026.
- License: GPL-3 for RootlessJamesDSP.

A4. ViPER4Android RE (likelikeslike/ViPERFX_RE v2.1.2, 2026-11-15, plus the GPL-3 likelikeslike/ViPER4Android app)
- What it is: a float32 reverse-engineered re-implementation of the V4A DSP. The non-AIDL module installs a 32-bit `libv4a_re.so` and, under KSU and APatch, bind-mounts its files itself (since v2.1.1).
- Risks:
  - Issue #27 reports a bootloop on PixelOS 17 with hybrid_mount. It was on v2.0.2, a different device (veux, SM6375) and a different root manager, and it predates the HAL detection and self-mount changes. The useful lesson: per the reporter, hybrid_mount OverlayFS mounts survived KSU safe mode.
  - App issue #76: v2.1.1 and v2.1.2 setParameter returns -4 on an Android 13 HIDL device.
  - Issue #19: "driver not found" reports on Xiaomi HIDL devices.
- License: the driver and DSP repos have no license; the README says "Not for commercial use". Fine for private testing, but not legally reusable.

A5. Dolby Atmos port (private use only)
- Routes:
  - (a) Software DAP the way vili custom ROMs do it. AOSP-for-vili DerpFest 17 (branch derp-17, pushed 2026-12-13) ships Sony Xperia 5 V DAX3: libswdap, libswgamedap, libswvqe and libdlbvol in lib and lib64 soundfx, plus DMS 2.0 and SELinux rules. Its issue #2 (2026-12-01, same build tag CP2A.260605.016) says "Dolby DAX3 works". croms-vili does the same via `proprietary_vendor_sony_dolby`. These are ROM-build integrations, so a module would have to replicate the pieces: libraries, DMS HIDL service with init rc, VINTF fragment, sepolicy, the effect entry, `dax-default.xml` and a UI.
  - (b) reiryuki modules: Mi-Sound-Redmi-K40 v7.0 and Dolby-Atmos-OnePlus-9-Pro v4.0 (same SM8350). Their changelogs claim Android 17 sepolicy fixes (pushed 2026-11-27/28), with no independent confirmation. They spoof `ro.product.*` (K40: Redmi/alioth), replace the effect HAL impl, need a "Miui Core" or "OPlus Core" module, recommend Magisk Delta or Kitsune for early-init manifest mounting, and warn of "bootloop or even softbrick".
  - (c) Stock vili libhwdap on the ADSP: see E4.
- Features: Dolby profiles, 20-band GEQ, volume leveler, dialogue enhancer, speaker and headphone virtualizer, bass enhancer, Intelligent EQ. Speaker tuning in `dax-default.xml` (a vili copy exists in Adivennataly/DaxConfig).
- Frontend: LunarisDolby (Apache-2.0) documents the protocol: EFFECT_PARAM_CPDP_VALUES=5, DsParam 101 to 113 for virtualizers, leveler, IEQ, dialogue, GEQ, bass and width. But it is platform-signed with sharedUserId system, so it would need re-plumbing.
- Effort: 3 to 6 weeks, with high uncertainty.
- Risks:
  - Bootloops from VINTF or sepolicy mistakes.
  - Prop spoofing can upset playintegrityfix and tricky_store.
  - Reported Wi-Fi, sensor and vibrator side effects.
- License: proprietary. Dolby has filed at least four GitHub takedowns against Android Atmos ports (2018-03-26, 2019-01-28, 2019-04-30, 2022-08-23; the last named reiryuki modules) and recent notices on 2026-08-19 and 2026-09-03 against blob trees. Never publish.

A6. Legacy V4A 2.7.2.1 driver: a dead end
- The driver bundled in the APK is the closed `libv4a_fx.so` 2.5.0.4: 32-bit, effect API 3.0, NEEDED libstdc++, which the vendor namespace does not export.
- The installer is Magisk-only, and there is no magisk binary here.
- The old install pattern uses setenforce 0. There are no success reports on Android 14 or later.

### B. Fork an open engine and put our own frontend and profiles on it
- What it is: take the JamesDSP C core (wrapper `jamesdsp.c` plus `jdsp/*.c`) or RV4A's in-tree engine, and build it as our own effect library.
  - The core builds with APP_STL none, links only liblog, uses effect API 3.0, and accepts float, 16-bit, 24-bit and 32-bit PCM.
  - Upstream james34602 is dormant (last libjamesdsp commit 2023-11-23). The maintained copies are timschneeb (formerly ThePBone)/JamesDSPManager branch "extensions" (pushed 2025-02-25) and RV4A's tree.
- Required changes:
  - A new UUID and file name; do not reuse f27317f4-... or `libjamesdsp.so`.
  - An armv7 build script for Termux clang.
  - Either add a file-watch control thread, so WebUI and CLI can drive it, or keep the setParameter protocol. The protocol is documented by RootlessJamesDSP's `JamesDspRemoteEngine.kt`: IDs 1200 to 1213 enable flags, 12000/12001 chunked buffers, 25000 to 25003 commits, and so on.
- Features: auto bass boost, FIR/IIR and arbitrary-response EQ, partitioned convolver (IR import), BS2B and HRTF crossfeed, widener, Progenitor 2 reverb, multiband compander, tube, ViPER-DDC, EEL2 Liveprog scripting, limiter.
- Frontend: our WebUI and CLI (if file control is added) plus a Java app. LineageOS AudioFX (lineage-24.0, plain Java, Apache-2.0, pluggable backends, per-device presets) fits your no-Gradle toolchain as an app base once its platform-cert assumptions are removed.
- Effort: 4 to 8 weeks to a usable v1.
- Risks:
  - An effect crash takes the HAL down; audio returns when init restarts it.
  - Large IR convolution costs CPU and RAM on the real-time thread of a 32-bit process.
  - Large parameters must be chunked (see V4A RE #76).
- Android 17: same plugin ABI that this HIDL 7.0 HAL loads; no Android 17 report.
- License, and the real catch:
  - JamesDSPManager has GPL-2.0 text only at `Main/LICENSE`. GitHub detects no license, there are no file headers and no "or later" notice, so mixing it with GPL-3 code (RootlessJamesDSP, RV4A) is legally ambiguous.
  - `jdsp/binaryBlobs.c` embeds about 1 MB of impulse-response data of unstated origin.
  - Distributing the module makes it GPL.

### C. Write our own native effect library plus our own frontend
- What it is: our own C (or no-STL C++) effect library, armv7, with our own UUID, in `/vendor/lib/soundfx`, declared in the sku_lahaina XML.
  - It declares EFFECT_FLAG_DEVICE_IND, so AudioFlinger sends EFFECT_CMD_SET_DEVICE and the engine switches speaker, wired, BT and USB defaults by itself.
  - It declares a volume indication flag, so per-session instances receive the effective media volume (Qualcomm's volume listener uses this mechanism here).
  - It accepts float stereo natively and handles EFFECT_CMD_SET_CONFIG at both 44.1 and 48 kHz (44.1 kHz tracks were seen). AudioFlinger falls back to int16 only if float is refused.
- How it attaches: the core architecture decision.

| Attach mode | Coverage | Needs | Problems on this phone |
|---|---|---|---|
| `<postprocess><stream type="music">` (recommended) | Every music session, created by audioserver at startOutput; no app needed | XML entry only | Already-FAST tracks are skipped; disables compress offload while enabled; N sessions = N instances (shared state lives in the library); changes need an audio restart or reboot |
| Session 0 from an app ("legacy mode") | Whole mix of one output | App process kept alive; MODIFY_AUDIO_SETTINGS | Only one output at a time; deprecated; A17 Pixel reports of no effect (Equalizer314 #74, Aug to Oct 2026, possibly not applicable to HIDL); double-processes if combined with postprocess |
| Per session from an app (broadcasts or discovery) | Per-app tuning possible | Priv-app with MODIFY_AUDIO_ROUTING, or DUMP | Few players broadcast; app must stay alive |
| `<deviceprocess>` / AUDIO_SESSION_DEVICE | One instance per output thread | XML or SystemApi | Software device effects are rejected on the FAST primary thread, so coverage is inconsistent (accepted on deep_buffer and BT); least tested |

- Features: MVP is preamp with auto headroom, 10-band PEQ, bass (shelf plus virtual bass), M/S width, bs2b crossfeed, lookahead limiter and loudness compensation. The later set is in Section 5.
- Frontend: WebUI and CLI first, then an app (Section 4).
- Effort: 4 to 6 weeks for the MVP. 3 to 6 months for a full Dolby/V4A-class set, where tuning (HRTF externalization, virtual-bass naturalness) takes most of the time, not code.
- Risks:
  - A crash in `process()` kills `android.hardware.audio.service`. Init restarts it and audioserver. The rc has no `critical` flag, so this means audio dropouts, not a bootloop.
  - `process()` must be real-time safe: no malloc, locks, file I/O or logging.
  - Wrong labels fail silently.
  - If a future ROM moves to an AIDL effect HAL, the library needs an AIDL rewrite and a different config file.
- Android 17: the mechanisms are present in AOSP main as of Dec 2026. Untested on this device.
- License: ours (MIT possible). AOSP effect headers are Apache-2.0. Datasets carry their own licenses (Section 5).

### D. Public-API only (rootless, or root-assisted)
- What it is: a Java app that attaches the stock effects to session 0 or to individual sessions. The effects:
  - DynamicsProcessing: pre-EQ, multiband compressor, post-EQ and limiter per channel.
  - Equalizer (bundle), BassBoost (qcbassboost), Virtualizer (qcvirt), LoudnessEnhancer, and Preset/Environmental reverb (qcreverb).
- Root assistance: the module installs the app as a priv-app (MODIFY_AUDIO_ROUTING for session discovery), or grants DUMP.
- Features: roughly Wavelet's set: 9-band GEQ, AutoEQ, equal loudness, bass tuner, limiter, balance.
- Limits:
  - DynamicsProcessing is FFT-based, so bass resolution is coarse unless you accept long frames and latency (Wavelet: 22 ms vs 170 ms).
  - No virtual bass, convolution, HRTF or true crossfeed. The Qualcomm virtualizer is a black box.
  - EQ, BassBoost, Virtualizer and Reverb can stay offload-friendly; DynamicsProcessing and LoudnessEnhancer cannot.
- Frontend: a normal app with a specialUse foreground service (Android 15+ bans mediaPlayback FGS starts from BOOT_COMPLETED), or a persistent priv-app.
- Effort: 1 to 3 weeks.
- Risks: none to the system. It conflicts with other session-0 and DynamicsProcessing users.
- Android 17: the libraries are loaded here; session 0 is untested.
- License: own code.
- Best use: a prototype for the UI and profile model, and a fallback.

### E. Hardware and DSP tuning

E1. Restore the stock `music_helper` volume-listener postprocess entries (music, ring, alarm, notification)
- This brings back volume-dependent ACDB speaker calibration: the HAL exports `audio_hw_send_gain_dep_calibration` with a 5-level map, and Tutu_Speaker has AVOL* volume chunks.
- A config-only change with a same-device precedent (DerpFest 17). Days of work, low risk.
- How audible it is has not been measured.

E2. Use the Qualcomm effects already loaded
- audiosphere (UUID 184e62ab-2d19-4364-9d1b-c0a40733866c), shoebox (1eab784c-1a36-4b2a-b7fc-e34c44cab89e), and qcbassboost, qcvirt and qcreverb.
- The parameter formats are undocumented for this GEF version. Old CLO `asphere.c` has enable plus strength 0 to 1000.
- The offload variants only run for compress-offload tracks, which are rare here because live playback normally uses deep_buffer.
- Low effort, basic quality.

E3. Revive MiSound
- What exists: the ADSP code, resource bins and HAL hooks.
- What is needed:
  - Stock `libmisoundfx.so` from the vili dump (lib and lib64, V816 builds), version-matched to this HAL's socket protocol.
  - The effect entry (UUID 5b8e36a5-144a-4c38-b1d7-0002a5d5c51b).
  - Props such as `ro.vendor.audio.soundfx.type=mi` and possibly `ro.vendor.audio.sfx.speaker` (unverified).
  - Whatever sets the HAL's `misoundstate` and `headphonetype` (not identified).
  - The app's parameter IDs (unknown).
- Features: speaker XTC, stereo and vocal enhance, rotation awareness; headphone EQ, model compensation, ear compensation and 3D surround. It all runs on the ADSP, so CPU cost is near zero.
- It reaches the speaker, USB and analog adapter, not Bluetooth.
- Evidence against it working:
  - reiryuki's K40 README (2026-11-28): Mi Sound EQ works only on MIUI ROMs; on others the UI shows but does nothing.
  - The renoir port README says MiSound's general effects depend on missing MIUI effects.
  - Stock set `persist.vendor.audio.misound.disable=true` and `ro.vendor.audio.surround.headphone.only=true`, so speaker MiSound may not even have been active on stock.
- Effort: a 2 to 4 week spike with an uncertain outcome. License: proprietary, private only.

E4. Stock DSP Dolby (libhwdap through libqtigef to capi_v2_dap_cpdp)
- The ADSP side is intact: module, AMDB registration, and ACDB topology and calibration entries.
- The Android side (libhwdap, DMS, VINTF, sepolicy, config, UI) is all missing.
- No known AOSP port uses the hwdap route.
- Effort very high. The most likely failure is a working UI with no audible effect. It would not cover Bluetooth.

E5. Raise CS35L41 amp gains or edit protection deltas
- At most about +2 dB, with a risk of permanent speaker damage, and the voice-speaker paths share these settings. Do not do this.

E6. Headphone path tuning for passive USB-C analog adapters (WCD938x)
- Overlay `mixer_paths_overlay_static.xml`: HPH volume, digital volume, HIFI power mode.
- Low hardware risk; hearing and clipping risk at high gain.
- Niche, since most USB-C dongles are USB DACs that bypass this path. Needs an audio restart, and a broken XML breaks routing.

E7. ACDB recalibration
- No open tooling (QACT is closed) and the files are shared with call audio. A dead end.

E8. Custom Hexagon CAPI v2 module
- Needs OEM signing keys for the audio PD. A dead end.

E9. Android framework Spatializer
- Not strictly impossible:
  - AOSP's `DeviceHalHidl` strips the SPATIALIZER flag on HIDL versions below 7.1 and opens a FAST|DEEP_BUFFER stream instead.
  - So it would need a SPATIALIZER mixPort in an overlaid `audio_policy_configuration.xml`, our own EFFECT_TYPE_SPATIALIZER library implementing the spatializer parameter protocol, and `ro.audio.spatializer_enabled` set via resetprop.
- Against it:
  - The AOSP docs say HAL 7.1 is required.
  - Whether the Qualcomm HAL accepts the extra stream is unverified (usecase collision).
  - Head tracking needs a headset with a head-tracker sensor.
  - AOSP-for-vili removed spatial audio from their Dolby integration as "Doesn't work" (commit 2026-04-01).
- The community Spatial-Audio-for-Android module ships an arm64-only Pixel blob, so it cannot load here.
- Very high effort. Not a target; get "immersive" sound from our own virtualizer instead.

E10. Output-quality UI features
- Show the active route, sample rate and format from dumpsys.
- Show or force the A2DP codec (LDAC 990 kbps and so on). Forcing needs BLUETOOTH_PRIVILEGED, so a priv-app.
- No bit-perfect, no aptX Adaptive, no LE Audio.

### Hybrids worth considering
- H1 (recommended): C (own engine, own MVP DSP) plus E1 (volume listener), with D's public effects as a fallback when the engine is off. B-style GPL blocks (JamesDSP convolver) can be added later only if you accept GPL.
- H2: our frontend driving a privately installed software Dolby DAP as one more "engine" or profile source. It has the same legal limits as A5 and cannot be published.
- H3: before building, audition RootlessJamesDSP in rootless mode, or RV4A/ResonanceFX with a tested recovery path, to learn which features you actually value.

### Comparison

| Option | Bass / immersive / profiles | Own frontend? | Effort (weeks, est.) | System risk | Android 17 evidence | Publishable |
|---|---|---|---|---|---|---|
| A1 RV4A as-is | Strong / strong (surround, DDC, HRTF crossfeed) / yes | No (Kotlin app) | <1 to evaluate | Medium (patches all configs) | None; one A15 32-bit HIDL report | GPL-3 app; DDC files unclear |
| A2 ResonanceFX as-is | Strong / strong (HRTF, XTC) / yes | No | <1 to evaluate | Medium | One "engine not registered" report | GPL-3+ |
| A3 JamesDSP official | Strong / medium / yes | No | <1 | Medium (global hidden_api_policy) | Unknown | GPL |
| A4 V4A RE | Strong / medium / yes | App protocol readable | <1 | Medium (bootloop report, older version) | Mixed | No (unlicensed driver) |
| A5 Dolby port | Good / best-known virtualizer / Dolby profiles | Possible (LunarisDolby protocol) | 3 to 6, uncertain | High (VINTF, sepolicy, spoofing) | DerpFest 17 vili ROM build works; modules unconfirmed | No |
| B Fork JamesDSP/RV4A | Strong / strong / ours | Yes | 4 to 8 | Medium | Unknown | Only as GPL |
| C Own engine | MVP good, full strong / grows over time / ours | Yes | 4 to 6 MVP; months full | Medium (HAL restarts on crash) | Mechanism in AOSP main; untested | Yes (MIT) |
| D Public API | Medium / weak / ours | Yes | 1 to 3 | None | Libraries loaded; session 0 untested | Yes |
| E1 Volume listener restore | Subtle speaker tuning | n/a | <1 | Low | Same-device ROM precedent | Config only |
| E3 MiSound revival | OEM speaker and headphone FX | Needs reverse-engineered IDs | 2 to 4 spike | Low to medium | Reported not working off MIUI | No |
| E4 hwdap | Dolby on ADSP | Yes | 6+ | High | None | No |
| E9 Spatializer | System toggle | System UI | Very high | High | Removed as broken on vili ROM | n/a |
| E5 Amp gain | +2 dB | n/a | Trivial | Speaker damage | n/a | Do not |

## 4. Frontend choices and control plumbing

### Frontend shapes
| Shape | Good for | Limits |
|---|---|---|
| Module WebUI + root CLI + action.sh | Profile editing, status, recovery; same as static_battery and keybox modules; root in every call; can be pinned to the home screen with KsuWebUIPin | Runs only while open in the manager's WebView; no tile, notification or audio APIs; each `ksu.exec` starts a new root shell (debounce sliders); the sync `exec` returns stdout only (use the callback form for exit code and stderr); no `moduleInfo()`; `ksu.io()` and `ksu.pm()` are APatch-only (added Dec 2026); localStorage is wiped if the manager is uninstalled |
| Regular Java app | Full UI, QS tile, `AudioDeviceCallback`, `getAudioDevicesForAttributes(USAGE_MEDIA)` (API 33+, no permission), content-type rules (anonymized configs keep usage and content type) | Anonymized playback configs (no uid, session or device IDs); BT address needs BLUETOOTH_CONNECT; must use su to write engine config; needs a specialUse FGS to live in the background |
| Priv-app shipped by the module | MODIFY_AUDIO_ROUTING gives event-driven per-app rules; `persistent=true` is honored only for system apps, so no FGS notification is needed; privapp allowlist is not enforced here (still ship the XML) | Updates go through the module; a crashing persistent app is restarted repeatedly; depends on Hybrid Mount overlaying `/system/priv-app` |
| Root daemon (service.sh, native or app_process as uid 0) | Automation with no app | Hidden APIs fragile across updates; avoid dumpsys polling |
| System Spatializer UI | Free system toggle | Not viable here (E9) |

Notes that apply to every shape:
- The WebUI can launch a detached root daemon through `exec` (setsid), so "no background work" applies to the page, not to what it can start.
- `ksu.spawn` concatenates arguments raw into a shell string, so the CLI must quote and validate everything.
- Never load remote JS into the WebUI, because every script on the page has root.
- Android 17 background audio hardening (developer.android.com/about/versions/17/changes/bg-audio) silently ignores `setStreamVolume`, `adjustStreamVolume` and similar calls from background apps without a while-in-use FGS. AudioEffect is not on that list, but any volume-changing feature is affected.
- `dumpsys audio`'s per-player list shows uid, session, usage and content type but not package names, so per-app parsing needs a uid-to-package lookup.

### Control plumbing
1. Config file plus inotify in `/data/vendor/audio/<id>/` (recommended).
   - A low-priority helper thread in the effect library watches the directory (IN_MOVED_TO, IN_CLOSE_WRITE), parses `state.conf` off the audio thread, swaps in new coefficients atomically, and the RT thread ramps over 20 to 50 ms.
   - Frontends write as root:
     - Create the directory at install time.
     - Write a temp file inside the same directory, so it inherits the `vendor_audio_data_file` label. A `mv` from elsewhere keeps the wrong label.
     - Chown it to audioserver:audio, or make it readable by uid 1041 / gid 1005 (root-created files default to root:root 0600).
     - Rename it into place.
   - Include a version field and a CRC. Keep a 0.5 s mtime poll as a fallback in case a future policy drops the watch rule.
   - The engine writes back a `status` file (active device, sample rate, profile, clip counter, heartbeat) that both UIs read.
   - It works the same from WebUI, CLI, Tasker (`su -c '<cli> profile movie'`) and the app (through su), and survives app death.
   - No SELinux patch and no hidden APIs are needed.
2. `vendor.audio.<id>.*` properties for small toggles (bypass, profile index). The HAL can read them; values are limited to 92 bytes.
3. `AudioEffect.setParameter` from an app: optional, for live preview only.
   - Small numeric params work with no bypass via `setParameter(int[],short[])`.
   - Large blobs and reads need one of:
     - HiddenApiBypass (Apache-2.0).
     - `settings put global hidden_api_blacklist_exemptions` (untested here).
     - A priv-app with `usesNonSdkApi` or a sysconfig hidden-API whitelist entry, installed systemlessly.
     - targetSdk 28 or lower for `command()` (whether such an APK still installs on Android 17 is unverified).
     - Global `hidden_api_policy=1`, which weakens the whole system. Avoid it.
   - This is the only way to drive adopted engines (JamesDSP, RV4A, V4A RE), so with those a WebUI needs an app or root helper holding the effect handle.
4. A Unix socket inside the HAL or a middleman daemon: needs extra sepolicy and adds risk. Only worth it for real-time spectrum display, and mmap of a file in `/data/vendor/audio` is already allowed for meters.

Recommendation: ship v1 with WebUI + CLI + action.sh over plumbing 1. Add the Java app in phase 2 as a module-installed priv-app: tile, route listener for per-headphone AutoEQ, per-app and content rules. One canonical store, `/data/adb/<id>/profiles/*.json`, is compiled by the CLI only into `state.conf`, which avoids schema drift between the two UIs. Keep the WebUI as the recovery surface if the app breaks.

## 5. Feature catalog and proposed profiles

CPU figures are measured where stated (aarch64 build, one A55 core at maximum clock); the rest are estimates. The armv7 build will be somewhat slower.

| Feature | Algorithm | Notes |
|---|---|---|
| Parametric EQ | RBJ biquads (peak, shelves, HP/LP), float DF2T or TPT-SVF; 5 to 16 bands, ±12 dB, Q 0.3 to 10 | Measured under 1%. Auto preamp = minus the largest boost. Interpolate or crossfade coefficients to avoid zipper noise |
| Graphic EQ | 10 octave peaks, 31 Hz to 16 kHz, least-squares gain solve for band interaction | Same cost as PEQ |
| Linear-phase FIR EQ | Partitioned FFT convolution | 4096 taps is about 43 ms latency plus pre-ringing; music only |
| Bass, shelf | Low shelf 80 to 120 Hz, +3 to +8 dB, Q about 0.7 | Headphones only; on speakers it mostly eats headroom (inference) |
| Bass, dynamic | LR4 split at about 120 to 150 Hz, compression on the low band | About 0.5% (estimate) |
| Bass, virtual (psychoacoustic) | Extract band below speaker cutoff, NLD harmonics (rectifier, Chebyshev or tanh), band-pass, envelope follow, high-pass the original | Measured about 0.7%. Phase-vocoder variant is cleaner at a few %. MaxxBass patent US 5,930,373 (1997 priority) probably expired around 2017 (inferred, not legally checked) |
| Loudness compensation | ISO 226 contour difference as about 100 Hz and 10 kHz shelves, scaled by volume below a reference index | Postprocess instances get real stream volume via the volume indication flag; a session-0 engine gets only master volume, so the frontend must push the index (`cmd audio get-stream-volume 3`, 0 to 30) |
| Multiband compressor + limiter | 3 to 4 LR4 bands (about 120 Hz, 1 kHz, 5 kHz), 2 to 4:1; lookahead limiter 1 to 5 ms, ceiling -1 dBFS | 1 to 3% (estimate). Pumping, lookahead latency |
| Stereo width | M/S, side +0 to +4 dB above about 250 Hz (bass stays mono) | Negligible CPU. Reduce in portrait (top/bottom speakers) |
| Crossfeed (headphones) | bs2b: 700 Hz/4.5 dB default, 700/6.0 Chu Moy, 650/9.5 Jan Meier | Negligible CPU. Library is GPLv2/MIT dual |
| HRTF virtualizer | Stereo to virtual speakers at ±30° (4 HRIRs) plus early reflections; optional upmix | Measured 3 to 4% vectorized direct, about 15% scalar; FFT partitioning is cheaper. SADIE II (Apache-2.0) and HUTUBS (CC BY 4.0) verified; MIT KEMAR, ARI, CIPIC licenses unverified. No head tracking here |
| Convolution (room/IR) | Partitioned FFT, user-imported IRs, resampled at load | 3 to 10% for a 2 to 3 s true-stereo IR (estimate). Prefer user import (IR licenses vary) |
| Speaker crosstalk cancellation | XTC for the two speakers | Narrow sweet spot. ResonanceFX and MiSound offer it |
| Surround upmix | Passive matrix, or STFT primary/ambient extraction | Multichannel sources are already downmixed to stereo before global effects, so there is no discrete 5.1 to recover |
| Exciter / clarity | HPF 3 to 6 kHz, asymmetric soft clip, HPF, mix 5 to 15% | Under 1%. Harshness, BT codec artifacts |
| Dialogue enhancer | Mid emphasis 1 to 4 kHz, side cut; optionally speech detection gating | 0.5 to 5% |
| Volume leveler (Night) | Slow K-weighted AGC to about -18 LUFS, max +12 dB | Under 1% |
| AutoEQ | Import ParametricEQ.txt into biquads | AutoEq code is MIT (pushed 2026-12-23); check redistribution terms of measurement data before bundling a database |
| Speaker correction | Measure with a calibrated external USB mic (REW-style) | Internal mics are unreliable; no "unprocessed" source is declared in the policy XML. `misound_res_spk.bin` is proprietary |

### Profiles
Profiles store intent (bass amount, width, room, dialogue, dynamics). A per-output adapter turns intent into DSP. This mirrors Dolby DAX (profile x IEQ x endpoint tuning) and V4A's Headset, Speaker, BT and USB tabs.

| Profile | Speaker | Headphones | Notes |
|---|---|---|---|
| Balanced (default) | Light virtual bass, width +1.5 dB in landscape, HPF, limiter | Device correction (AutoEQ) on, flat taste EQ, bs2b off by default | Loudness comp 50%, limiter -1 dBFS |
| Bass | Strong virtual bass (harmonics 2 to 4x, cutoff about 150 to 250 Hz, to set by measurement), HPF about 120 to 150 Hz, limiter, no big shelf | Low shelf +6 dB at 105 Hz, optional +2 dB at 45 Hz, dynamic bass, preamp -6 dB | BT: as headphones plus 1 to 2 dB more headroom |
| Immersive / Movie | M/S width +3 dB above 250 Hz (landscape), dialogue +3 dB, medium virtual bass | HRTF virtual speakers at ±30° plus small room (10 to 15% wet), dialogue +3 dB, 2:1 compression | Keep latency under 20 ms for lip sync |
| Vocal / Podcast | -2 dB at 250 Hz, +3 dB at 2.5 to 3.5 kHz, leveler, bass -2 dB | Same | Optional de-ess at 7 kHz |
| Gaming | +2 to 3 dB at 2 to 5 kHz, -2 dB below 60 Hz, no reverb or crossfeed | Same, HRTF off by default | Low-latency (FAST/MMAP) game audio bypasses software effects; say so in the UI |
| Night | Leveler, MBC 3 to 4:1 from -30 dBFS, bass -4 dB, dialogue +3 dB, limiter -3 dBFS | Same | |
| Loud / Outdoor | Hard MBC and limiter, HPF about 200 Hz, clarity on | n/a | Speaker only |
| Custom 1 to 3 | Copy from any | Copy from any | |
| Bypass / Pure | Engine processing off | Same | Inference: an internal bypass probably leaves AudioFlinger seeing an enabled effect, so compress offload stays off; true offload needs the effect disabled through a handle or the module off |

### Per-output defaults
- Built-in speakers: Balanced-speaker (HPF, speaker EQ, virtual bass, limiter; no crossfeed or HRTF).
- USB DAC or passive USB-C analog adapter: Balanced-headphone (AutoEQ if a model is set, shelf bass, limiter).
- BT A2DP: Balanced-headphone plus extra headroom and no added-latency blocks. Watch for headsets doing their own EQ or spatial processing (double processing).
- Unknown BT speaker or car: Balanced without HRTF or crossfeed.
- HDMI or cast: Bypass.
- Type-level switching lives in the engine (DEVICE_IND). Per-model mapping (AutoEQ for a specific headphone) needs the app or a daemon (productName from AudioDeviceInfo; BT address needs BLUETOOTH_CONNECT).

## 6. Recommended plan

### Phase 0: decisions and de-risking tests (1 to 2 weeks)
These tests involve writing a test module and rebooting, so they belong to the build stage, after you approve. Suggested order:

1. Audition (no module): install RootlessJamesDSP in rootless mode and try JamesDSP presets on speaker and headphones to decide which features matter. Optional: RV4A or ResonanceFX, but only after test 2.
2. Recovery drill: confirm how to disable a Hybrid Mount module when audio is broken:
   - from the manager;
   - by creating `/data/adb/modules/<id>/disable` via su from Termux or adb;
   - and whether OverlayFS mounts persist in safe mode (reported for KSU in ViPERFX_RE #27).
   An effect crash only restarts audio, but a bad mount or config can be stickier.
3. Attach test with no custom code: a test module that overlays the sku_lahaina `audio_effects.xml` (labeled `vendor_configs_file`), adding the existing `dynamics_processing` effect to `<postprocess><stream type="music">`.
   - Play Spotify and YT Music.
   - Check `dumpsys media.audio_flinger` for effect chains on their sessions and which thread they use (deep_buffer, primary FAST, offload or direct).
   - Check that offload tracks get moved to PCM.
   - Add the stock `music_helper` entries at the same time (E1).
4. Load test: a passthrough 32-bit `.so` built with Termux clang (RUNPATH stripped, no 64-bit division), labeled `vendor_file`, in `/vendor/lib/soundfx`.
   - Confirm it appears in `lshal debug android.hardware.audio.effect@7.0::IEffectsFactory/default`.
   - Confirm the mounted file is non-empty (KSU magic mount has been seen leaving 0-byte placeholders, so check with `-s`) and that the overlay is in place before the HAL starts.
5. Control-plane test: give the passthrough library an inotify thread that reads `/data/vendor/audio/<id>/state.conf` and writes `status`, and drive it from a throwaway WebUI button.
6. Session-0 test with public DynamicsProcessing: decides whether option D or "legacy mode" is viable at all here.
7. Bluetooth and USB: with a headset connected, confirm the effect runs on the A2DP thread and see which EFFECT_CMD_SET_DEVICE bits arrive.
8. Toolchain: settle a source for armv7 compiler-rt builtins (NDK sysroot) so the engine does not depend on LIBC_PRIVATE imports.

### Phase 1: MVP (4 to 6 weeks)
- Engine:
  - armv7 C library with its own UUID.
  - Attached via the music postprocess entry.
  - Float stereo at 44.1 and 48 kHz.
  - Blocks: DEVICE_IND switching, volume indication, preamp and auto headroom, 10-band PEQ, shelf plus virtual bass, M/S width, bs2b, lookahead limiter, loudness compensation.
  - Status file with a clip counter.
- Module:
  - Patch the sku_lahaina copy, and `/vendor/etc` for safety, with correct labels.
  - Create `/data/vendor/audio/<id>` with the right owner.
  - Ship E1.
  - Detect and warn about JamesDSP, RV4A, V4A RE and MusicFX double-processing.
- Frontend:
  - WebUI: profile list and editor, per-output table, AutoEQ paste-in, engine health, export and import.
  - CLI: `profile X | bypass on|off | status | compile`.
  - action.sh to cycle profiles.

### Phase 2: app (3 to 4 weeks)
- A plain-Java priv-app installed by the module with a privapp-permissions XML (MODIFY_AUDIO_ROUTING, QUERY_AUDIO_STATE).
- QS tile, route listener with per-headphone AutoEQ, per-app and per-content rules (writing through su into the same store), and optionally live preview over `setParameter(int[],short[])`.

### Phase 3: full feature set (months)
- HRTF virtualizer (SADIE II), convolver with IR import, multiband compressor and leveler, dialogue enhancer, exciter, AutoEQ database search, meters via the status file or mmap, A/B compare.
- Speaker calibration wizard with an external USB mic.
- Decide here whether to write the convolver ourselves or take JamesDSP's (GPL).

### Optional private tracks
- Software Dolby following the DerpFest 17 Sony DAX3 layout, if you accept blobs.
- A MiSound experiment (E3), framed as a test that may well fail.

## 7. Risks and dead ends

Do not:
- Raise CS35L41 amp gain or touch the protection firmware or delta files: risk of permanent speaker damage for about 2 dB, and the voice-speaker paths share these settings.
- Edit the ACDB files: no tooling, breaks calls and mic processing.
- Try a custom ADSP module: OEM signing is required.
- Expect system bit-perfect USB (AIDL-only), aptX Adaptive or LE Audio, or Opus over A2DP.
- Use reiryuki-style prop spoofing on this setup: `ro.product.*` changes can break playintegrityfix and tricky_store and other apps.
- Publish any Dolby, MiSound or Xiaomi blob: active DMCA enforcement, including in late 2026.
- Use the legacy V4A 2.7.2.1 driver (closed, Magisk installer, libstdc++, setenforce 0).
- Set global `hidden_api_policy=1` (what the JamesDSP installer does) when a narrower route exists.

Known failure modes to design around:
- Module files left as `system_file`: the HAL silently skips the library or config while audioserver logs "failed to create Fx".
- A malformed sku XML makes the HAL fall back to another file.
- An effect crash, or a crash loop, restarts audio repeatedly. A boot watchdog like RV4A's (set the config aside after repeated audioserver crashes) is worth copying.
- Large parameter transfers can fail on HIDL (V4A RE #76), so chunk payloads.
- Double processing with MusicFX, the V4A app's session receiver, Wavelet, or a JamesDSP-UUID module. Never also attach on session 0 while the postprocess entry is active.
- Calls (DIRECT|VOIP_RX) are never processed. Keep the engine off voice paths regardless.
- Headphone gain changes: hearing risk and clipping.
- A persistent priv-app that crashes at boot gets restarted repeatedly; keep the module-disable path.
- If privapp enforcement is ever turned on, a missing allowlist breaks boot.
- A future switch to an AIDL effect HAL would stop the library from loading.
- Hybrid Mount overlays may survive safe mode; know your manual disable path before testing.

## 8. Open questions (answered by the decision above)
1. Licensing: is GPL acceptable? It is needed to reuse JamesDSP, RV4A or ResonanceFX code. Otherwise everything is written from scratch and stays MIT.
2. Release: private use only, or public like your other modules? This decides Dolby and MiSound, bundled AutoEQ data, HRIR datasets and IRs.
3. Scope: speakers only, or headphones too? Which ones: passive USB-C analog adapter, USB DAC, Bluetooth?
4. Are proprietary Dolby blobs acceptable for a private build? Are you willing to try the uncertain MiSound experiment?
5. Battery trade-off: is losing compress offload while the engine is enabled acceptable?
6. Frontend: is WebUI-first fine, with the app later? Do you want per-app profiles (needs the priv-app)?
7. Do you have, or will you get, a calibrated USB measurement mic for speaker tuning and setting the virtual-bass cutoff?
8. Should the module disable or warn about MusicFX and the installed V4A app to avoid double processing?
9. Time budget: MVP only, or the full HRTF and convolver set?

## 9. Uncertainties needing device tests
- Whether a `<postprocess>` music effect is created for Spotify and YT Music sessions on this ROM, and which thread those apps use.
- Whether a third-party 32-bit library loads from a Hybrid Mount overlay, whether the overlay is in place before `vendor.audio-hal` starts, and whether 0-byte placeholders occur.
- Whether the vendor-namespace linker accepts `__aeabi_*@LIBC_PRIVATE` imports long-term, or the build must bundle builtins. The library has not been tested loading in the HAL.
- Whether session-0 effects process audio here (A17 Pixel reports say often not; different stack).
- Whether software effects audibly apply over A2DP, and what DEVICE_IND bits arrive.
- Whether the offload bundle works for public EQ, BassBoost and Virtualizer.
- Whether `hidden_api_blacklist_exemptions` is honored on this build, and whether a targetSdk-28 APK still installs on Android 17.
- Whether the CS35L41 protection firmware and Cirrus calibration are active at runtime (no tinymix to read them).
- Whether the HAL swaps speaker L/R on rotation.
- MiSound: the control path (`misoundstate` setter, props), the parameter IDs, protocol compatibility with this HAL, and whether it does anything off MIUI.
- Dolby: whether libhwdap works end to end with the present ADSP module, and whether a software DAP module (rather than a ROM build) works on APatch with Hybrid Mount.
- The audible effect of restoring `music_helper`.
- CPU of the armv7 build; the figures above are aarch64 at maximum clock, and the share of a core rises with the screen off.
- Whether the ROM keeps the HIDL 7.0 effect HAL in future updates.
- License status of JamesDSP (GPL-2-only vs later) and the origin of its embedded IR data.

Key sources:
- [JamesDSPManager](https://github.com/james34602/JamesDSPManager), [RootlessJamesDSP](https://github.com/timschneeb/RootlessJamesDSP), [RootlessViPER4Android](https://github.com/alienware377/RootlessViPER4Android), [ResonanceFX](https://github.com/xeloria/ResonanceFX)
- [ViPERFX_RE fork](https://github.com/likelikeslike/ViPERFX_RE), [LineageOS AudioFX](https://github.com/LineageOS/android_packages_apps_AudioFX), [LunarisDolby](https://github.com/crdroidandroid/android_packages_apps_LunarisDolby), [reiryuki Mi-Sound K40](https://github.com/reiryuki/Mi-Sound-Redmi-K40-Magisk-Module)
- AOSP [AudioFlinger.cpp](https://android.googlesource.com/platform/frameworks/av/+/refs/heads/main/services/audioflinger/AudioFlinger.cpp), [Threads.cpp](https://android.googlesource.com/platform/frameworks/av/+/refs/heads/main/services/audioflinger/Threads.cpp), [AudioPolicyEffects.cpp](https://android.googlesource.com/platform/frameworks/av/+/refs/heads/main/services/audiopolicy/service/AudioPolicyEffects.cpp), [audio_config.h](https://android.googlesource.com/platform/system/media/+/refs/heads/main/audio/include/system/audio_config.h)
- [APatch WebViewInterface.kt](https://github.com/bmax121/APatch/blob/main/app/src/main/java/me/bmax/apatch/ui/webui/WebViewInterface.kt), [Spatial audio docs](https://source.android.com/docs/core/audio/spatial), [Dolby DMCA 2022](https://github.com/github/dmca/blob/master/2022/08/2022-08-23-dolby.md)