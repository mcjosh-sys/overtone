# Phase 0 results

Date: 2026-12-27. Device: Xiaomi 11T Pro (vili), Infinity X Android 17, APatch.
All tests used live bind mounts in the global mount namespace (`tools/spike.sh`), not
a module, so nothing persisted and a reboot would have undone everything.

## Summary

The recommended architecture works on this phone end to end:

| Test | Result |
|---|---|
| Build a 32-bit effect library on the phone | Pass |
| Effect HAL loads it from an overlaid `/vendor/lib/soundfx` | Pass |
| `<postprocess>` music entry attaches it to music sessions | Pass (MediaPlayer, YouTube Music); Spotify not yet checked |
| Config file + inotify control channel from the HAL | Pass, no SELinux denials |
| Live parameter change | Pass (-12 dB measured exactly) |
| Recovery back to stock | Pass |

## Details

### Toolchain
- Termux clang 21 targets ARM32, but Termux ships no ARM32 sysroot or compiler-rt
  builtins. Both are target files, so `tools/fetch-ndk-sysroot.py` pulls them out of the
  official NDK r27c zip with HTTP range requests (11.8 MB fetched instead of 664 MB).
- `engine/build.sh` links with `-nostdlib`, explicit crt objects and the builtins
  archive. Result: ELF32 ARM, about 12 KB, `NEEDED` libc/libm/liblog only, only `AELI`
  exported, no Termux RUNPATH, no `LIBC_PRIVATE` imports.
- `engine/tests/run.sh` runs the host tests twice: an aarch64 build with ASan/UBSan, and
  an armeabi-v7a build with the engine's exact flags. The phone runs 32-bit processes,
  so the second build checks the HAL's codegen directly.

### Loading
- The effect factory (`android.hardware.audio.service`, 32-bit, `hal_audio_default`)
  loaded `libovertone.so` from a bind mount over `/vendor/lib/soundfx`. Labels used:
  directory `vendor_file` (root:2000 0755), libraries `vendor_file` (root:root 0644),
  XML `vendor_configs_file`.
- Check: `lshal debug android.hardware.audio.effect@7.0::IEffectsFactory/default`
  lists the library, UUID and flags.
- The stock config already logs `Error querying effect 7d1580bd-... on lib
  offload_bundle` (its `hw_acc` entry). That error predates us and is harmless.

### Attaching
- A `<stream type="music"><apply effect="overtone"/></stream>` entry in
  `/vendor/etc/audio/sku_lahaina/audio_effects.xml` makes audioserver create one
  instance per music session when it starts playing. No app is involved.
- Observed with a MediaPlayer track (Termux:API): deep-buffer thread `AudioOut_15`,
  48 kHz float, 1920-frame (40 ms) blocks, separate input/output buffers with
  `EFFECT_BUFFER_ACCESS_ACCUMULATE`, device `0x2` (speaker), stream volume through
  `EFFECT_FLAG_VOLUME_IND` (0.435 at media volume 25/30).
- The session's audio is mixed into the chain input buffer with the track volume
  already applied. A -40 dBFS file measured -47.2 dBFS at volume 0.435 (-7.2 dB).
- Effect HAL timing for pass-through + meters: 0.16 to 0.27 ms per 40 ms block,
  HIDL overhead included.

### Control channel
- The HAL's control thread watches `/data/vendor/audio/overtone`
  (audioserver:audio 0770, `vendor_audio_data_file`), reloads `state.conf` when it's
  replaced, and writes `status` when a frontend touches `ping` or instances change.
  No SELinux denials.
- Setting `gain_db=-12` while playing moved the output meter from -47.2 to -59.2 dB
  within a second, without restarting audio. `enabled=0` gave output = input.

### Bug found and fixed during the spike
- The first control loop rewrote the status file on every wakeup. Its own writes
  (temp file + rename in the watched directory) woke it again, so it spun at 100% of
  a core. It also inherited nice -16 from the HAL's binder threads. The symptom was
  peak meters reading silence: the read-and-reset meter was being reset thousands of
  times a second.
- Fixes: the thread now sleeps in `poll()` with no timeout and wakes only on
  `state.conf`, `ping` or instance changes (eventfd). It drops itself to nice 10.
  Meters are a 20 dB/s peak hold that readers load without resetting. Measured
  after the fix: 0.0% CPU and 0 s of CPU time while idle.

### Recovery
- `spike.sh down` lazily unmounts both paths and restarts audio. A plain `umount` of
  the library directory fails with EBUSY while the HAL has libraries mapped. After
  teardown the factory no longer lists the effect, the config is stock, the HAL has no
  mapping of the library, and playback has no effect chain.
- Audio restart method: `stop audioserver; start audioserver`. audioserver's
  `stopped` trigger restarts the HAL cleanly, without the audioserver/HAL `onrestart`
  chain.

### YouTube Music
- YouTube Music plays on the same deep-buffer thread (not offloaded). Bringing the
  engine up mid-song (audio restart) attached an instance to its session when
  playback resumed; real music flowed through at -4 to -6 dBFS peak, output equal to
  input at unity.
- At the time, WhatsApp held `AUDIO_MODE_IN_COMMUNICATION` with Bluetooth earphones
  connected, so media was routed to the headset's SCO (hands-free) link. The engine
  received device `0x20` (`BLUETOOTH_SCO_HEADSET`) and volume 1.0 (the headset owns
  volume on that route). Phase 1 should give SCO its own light profile: the link is
  narrow-band, so heavy processing is wasted there.

## Still to verify
- Spotify: thread and attachment (expected to match YouTube Music).
- USB: whether the effect runs on that thread, and which `EFFECT_CMD_SET_DEVICE`
  value arrives. SCO is confirmed (above). A2DP is confirmed (2026-12-27, Phase 1
  engine): YouTube Music and a MediaPlayer tone ran on io 77 with `dev=0x80`, class
  `bluetooth`, volume 1.0 (absolute volume: the headset applies it, so loudness
  compensation sees full volume), and a `[bluetooth]` section's -6 dB measured -6.0 dB.
- The Hybrid Mount module overlay, as opposed to bind mounts. This belongs to the
  module stage: overlay labels, files present before the HAL starts, no 0-byte
  placeholders.
- Restoring the stock `music_helper` volume-listener entries (option E1).
