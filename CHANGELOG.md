# Changelog

### v0.1.1 (2026-12-28)
- **Engine:** the biquad filters (EQ, bass shelf, loudness, high-pass) run on NEON with
  fused multiply-add, two filters per pass. The full chain takes about 45% less CPU on
  the little cores the audio thread usually runs on. The installer checks that the CPU has
  NEON with fused multiply-add (any ARMv8 CPU has it).

### v0.1.0 (2026-12-28)
First release.
- **Engine:** Overtone's own audio effect engine (MIT, no vendor blobs) runs inside the
  phone's audio effect HAL and processes music from any app. Chain: preamp with automatic
  headroom, 10-band parametric EQ, bass shelf, loudness compensation, virtual bass, 24 dB/oct
  high-pass, stereo width, headphone crossfeed and a 1.5 ms look-ahead limiter.
- **A profile per output:** speaker, wired/USB, Bluetooth, Bluetooth hands-free, HDMI/other.
  Built-in profiles: Flat, Balanced, Bass, Immersive, Vocal, Gaming, Night and Loud.
- **Control:** WebUI with live meters and a profile editor, the Action button (next profile)
  and the `overtone` command.
- **Safety:** the installer patches the effects config into overlay copies and keeps the
  original; `overtone safe` restores it until reboot; a boot watchdog disables the module if
  the audio service crash-loops.
