# Overtone configuration and CLI reference

This is the contract between the engine, the CLI, the WebUI and the module scripts.
Change it here first, then in the code.

## Files and paths

| Path | Owner | What |
|---|---|---|
| `/data/adb/modules/overtone/` | module | Installed module (`$MODDIR`) |
| `$MODDIR/common/overtone.sh` | module | The CLI. Also on `PATH` as `overtone` (`/system/bin/overtone`) |
| `$MODDIR/profiles/<id>.conf` | module | Built-in profiles (read-only) |
| `/data/adb/overtone/profiles/<id>.conf` | user | User profiles. A user file with a built-in's id overrides that built-in |
| `/data/adb/overtone/assign.conf` | user | Which profile each output uses, plus the global switch |
| `/data/vendor/audio/overtone/state.conf` | CLI | Compiled engine config. Generated; never edit by hand |
| `/data/vendor/audio/overtone/status` | engine | Live engine status, written on request |
| `/data/vendor/audio/overtone/ping` | frontends | Touch it to make the engine write `status` |

`/data/vendor/audio/overtone` is `audioserver:audio 0770`, label `vendor_audio_data_file`.
Files the CLI writes there are created in the same directory, `chown 1041:1005`, mode
`0640`, then renamed into place, so they keep the right label and the engine sees one
atomic replace.

## Output classes

The engine picks settings by the output device AudioFlinger reports
(`EFFECT_CMD_SET_DEVICE`):

| Class | Devices | UI label |
|---|---|---|
| `speaker` | built-in speaker (also the default before any device is reported) | Speaker |
| `headphone` | wired headset/headphone, USB headset/DAC, USB accessory, line out | Wired & USB |
| `bluetooth` | A2DP, LE Audio headset/speaker, hearing aid | Bluetooth |
| `sco` | Bluetooth SCO (hands-free/call link; media goes here while an app holds call mode) | Bluetooth hands-free |
| `other` | HDMI, remote submix (cast, screen recording), anything else | HDMI & other |

## Settings keys

Used in profiles and in `state.conf`. All optional; a missing key takes its default,
which is neutral. Values out of range are clamped. Unknown keys are ignored, so newer
frontends don't break older engines. Within a block, a later line overrides an earlier
one.

| Key | Values | Default | Meaning |
|---|---|---|---|
| `bypass` | `0` / `1` | `0` | Pass audio through untouched |
| `preamp` | dB, -24 to 12 | `0` | Input gain |
| `auto_preamp` | `0` / `1` | `1` | Lower the input by half the largest boost (EQ, bass shelf) to keep headroom |
| `hpf` | Hz, `0` or 20 to 400 | `0` | High-pass filter, 24 dB/oct. Protects small speakers from bass they can't play |
| `eq1` … `eq10` | `TYPE FREQ GAIN Q` | none | Parametric bands. TYPE is `peak`, `lowshelf`, `highshelf`, `lowpass` or `highpass`; FREQ 20 to 20000 Hz; GAIN -15 to 15 dB (ignored for pass filters); Q 0.1 to 10 (default 0.707). `eqN=off` removes the band, e.g. in a class section to drop a band the base keys set |
| `bass` | `off`, `shelf`, `virtual`, `both` | `off` | Bass enhancement mode |
| `bass_freq` | Hz, 40 to 250 | `100` | Shelf corner frequency |
| `bass_gain` | dB, 0 to 12 | `0` | Shelf boost |
| `vb_cutoff` | Hz, 60 to 300 | `150` | Virtual bass: content below this is re-created as harmonics the speaker can play |
| `vb_amount` | %, 0 to 100 | `0` | Virtual bass level |
| `width` | %, 0 to 200 | `100` | Stereo width. 100 = unchanged, 0 = mono. Above 100, bass below ~200 Hz stays centred |
| `crossfeed` | `off`, `default`, `cmoy`, `jmeier` | `off` | Headphone crossfeed (Bauer stereophonic-to-binaural): 700 Hz/4.5 dB, 700 Hz/6 dB, 650 Hz/9.5 dB |
| `virtualizer` | `off`, `studio`, `room`, `live`, `warm` | `off` | Headphone virtualizer: two virtual speakers in a room, from measured KU100 dummy-head responses (SADIE II). `studio`: the measured, treated listening room, speakers at ±45°. `room`: a synthetic living room, speakers at ±30°. `live`: the same room, more reflective, about 3.5 dB more room sound. `warm`: `live` with the head's own frontal tone (darker, 2 to 5 dB less above 6 kHz) instead of a flat centre. Adds 10.7 ms of latency while on. Runs at 44.1 and 48 kHz; at other rates `crossfeed` applies instead. Headphone outputs only: `[speaker]` and `[other]` ignore it |
| `loudness` | %, 0 to 100 | `0` | Volume-dependent bass and treble lift: more as the volume goes down |
| `limiter` | dBFS, -12 to 0, or `off` | `-1` | Look-ahead peak limiter ceiling (1.5 ms look-ahead) |
| `name` | text | | Display name |
| `profile` | id | | Profile id (set by the CLI in `state.conf`) |

## Profile files

`<id>.conf`, where id matches `[a-z0-9_-]{1,32}`. Keys before the first section header
apply to every output. Optional sections override keys for one output class:

```
name=Bass
description=Deep, punchy low end
bass=shelf
bass_freq=105
bass_gain=6
limiter=-1

[speaker]
# Phone speakers can't play deep bass: synthesize it instead.
bass=virtual
vb_cutoff=180
vb_amount=60
hpf=150
```

Lines starting with `#` are comments. `description` is metadata for the UI. The
profile id `off` is reserved and means bypass.

## assign.conf

```
enabled=1
speaker=balanced
headphone=balanced
bluetooth=balanced
sco=off
other=off
```

## state.conf (compiled; engine input)

The CLI writes it from `assign.conf` and the profiles. Each class section holds that
class's profile: the base keys, then the profile's section for that class (later lines
win):

```
version=1
enabled=1
[speaker]
profile=bass
name=Bass
bass=shelf
...
bass=virtual
[headphone]
...
```

If `state.conf` is missing, or has no section for a class, the engine leaves that
output untouched; a file that fails to parse is ignored (the last good one stays) and
reported in `config_error`.

A class whose profile is `off` (or missing) gets `bypass=1`. `enabled=0` bypasses
everything.

## Engine status

`status` is `key=value` lines:

```
engine=0.1.0
pid=1234
uptime_s=310
config_loads=4
config_error=
enabled=1
inst0=session=12321 io=21 state=active class=bluetooth profile=bass rate=48000 fmt=float dev=0x80 vol=0.435 peak_in_db=-6.1 peak_out_db=-3.2 gr_db=1.5 clips=0 cpu_pct=0.6 vz=room
instances=1
```

Readers ignore keys they don't know; more may be added (the engine also writes
`config_seq`, and `blocks` and `seq` per instance). Peak meters are a peak hold that
falls 20 dB/s. `gr_db` is the limiter's gain
reduction (peak hold, positive dB). `cpu_pct` is the engine's processing time as a
share of real time (one core). `vz` is the virtualizer preset actually running (`off`,
`studio`, `room`, `live`, `warm`): `off` when the profile doesn't ask for it, the engine is bypassed, or
the sample rate has no filters.

## CLI

`overtone <command>`, run as root. Commands with `--json` print exactly one JSON object
on stdout. Exit code 0 on success; on failure, a message on stderr and a non-zero exit.
`doctor` exits 0 even when checks fail (the result is in its output). `cycle` prints
`<class>: <profile name>`.

| Command | Effect |
|---|---|
| `status [--json]` | Module, engine and per-instance state |
| `profiles [--json]` | List profiles |
| `show <id> [--json]` | Print a profile's file |
| `save <id> <base64>` | Write a user profile from base64-encoded file content (max 8 KB), then `apply` |
| `delete <id>` | Delete a user profile (a built-in with that id comes back); assignments using it fall back to `balanced`; then `apply` |
| `use <id> [CLASS\|all]` | Assign a profile (default class: the active output, else `speaker`), then `apply` |
| `on` / `off` | Global switch, then `apply` |
| `apply` | Recompile `state.conf` |
| `cycle` | Next profile for the active output (the Action button) |
| `doctor [--json]` | Diagnostics: install, mounts, engine load, conflicts |
| `safe` | Emergency: put the stock effects config back for this boot and restart audio |
| `restart-audio` | Restart audioserver and the audio HAL (about 3 s of silence) |

### JSON shapes

`status --json`:

```json
{
  "module": {"version": "v0.1.0", "safe_mode": false},
  "engine": {"loaded": true, "version": "0.1.0", "pid": 1234, "uptime_s": 310, "config_error": ""},
  "enabled": true,
  "assign": {"speaker": "balanced", "headphone": "balanced", "bluetooth": "bass", "sco": "off", "other": "off"},
  "active_class": "bluetooth",
  "instances": [
    {"session": 12321, "class": "bluetooth", "profile": "bass", "device": "0x80", "rate": 48000,
     "volume": 0.435, "peak_in_db": -6.1, "peak_out_db": -3.2, "gr_db": 1.5, "clips": 0, "cpu_pct": 0.6,
     "virtualizer": "room"}
  ],
  "warnings": []
}
```

Each instance also has `state` (`active`, `ready` or `uninit`; only `active` ones are
processing audio). `active_class` is the class of the first active instance, or `null`
when nothing plays.
`engine.loaded` is false when the effect HAL hasn't loaded the library (then the other
`engine` fields are `null`).

`profiles --json`:

```json
{"profiles": [
  {"id": "balanced", "name": "Balanced", "description": "...", "builtin": true, "overridden": false}
]}
```

`overridden` is true for a built-in id that has a user file.

`show <id> --json`:

```json
{"id": "bass", "builtin": true, "overridden": false, "content": "name=Bass\n..."}
```

`doctor --json`:

```json
{"checks": [{"name": "Engine loaded", "ok": true, "detail": "listed by the effect factory"}]}
```

## Module internals

Not part of the frontend contract; listed so the pieces can be found.

| Path | What |
|---|---|
| `$MODDIR/stock/<path>` | The effects configs as they were before patching (`overtone safe` bind-mounts them back) |
| `$MODDIR/system/vendor/etc/.../audio_effects.xml` | Patched copies; added lines end in `<!-- overtone -->` |
| `/data/adb/overtone/safe_boot` | Boot id of the boot `overtone safe` ran in; safe mode is on while it matches |
| `/data/adb/overtone/conflicts` | Conflicting modules found at boot or by `doctor` (`status` reads this cache) |
| `/data/adb/overtone/watchdog.log` | Why the boot watchdog disabled the module, if it did |

At boot `service.sh` runs `overtone boot` in the background: it compiles `state.conf`,
refreshes the conflict list and, for three minutes, watches the audio HAL's pid. Three
restarts in that window mean a crash loop: the module disables itself (`disable` flag)
and enters safe mode.
