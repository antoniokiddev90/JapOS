# Audio and power

Phase 6 adds a userland audio stack on top of the existing `/dev/ac97`
device, clean power commands, and kernel syscall 541 for
poweroff/halt/reboot. Init starts `audiod` when `services.audio=yes`,
using `audio.volume` and `audio.muted` from `/etc/japos.conf`.

## Audio architecture

```
/dev/ac97  (ac97.jmod, s16le stereo 48 kHz, write = PCM, read = status)
    ^
    | 4096-byte periods, codec volume pinned to 100%
audiod     (userland/utils/audiod.c, IPC service "audiod")
    ^  IPC messages: HELLO / PCM / control / status
    |
apps and tools through <sys/audio.h>  (volume, mixer, aplay, sound app)
```

`audiod` owns the device. Each playback client gets a ring of 16384 frames
(about 341 ms). Every period (1024 frames, 21.3 ms) the daemon sums all
client rings, applies per-client gain and mute, then master volume and
mute, clamps to s16, and writes exactly one 4096-byte period to
`/dev/ac97`. Master volume therefore scales the actual samples; it is not
a label. The codec mixer is pinned to 100% by the daemon at startup so the
software master percent is the single source of truth, and the value is
queryable at any time (`volume`, `mixer`, `jap_audio_status`).

If `/dev/ac97` is missing (no AC97 hardware, module not loaded, or
`audiod --null`), the daemon still runs as an explicit null sink: status
reports `hardware=0`, clients are accepted and paced in real time, samples
are mixed and discarded (or captured, see below), and tools print that
there is no hardware. The daemon retries opening the device every 2 s, so
loading `ac97.jmod` after the daemon starts works. A device write error
drops back to the null sink and retries the same way.

Master volume and mute persist in `/etc/audiod.conf`
(`master_percent=`, `muted=`), rewritten on every change. Default is 80%.

### Capture (verifying the mix)

`audiod --capture FILE` writes the exact mixed s16le stereo 48 kHz stream
it sends to the device (post client gain, post master volume, post mute)
to FILE. This is the conferible test path: play a tone at master 50%,
mute, then 100%, and the captured peaks halve, vanish, and double.
`aplay --null --out OUT.wav --volume N FILE.wav` renders one file offline
with volume N applied to the samples, no daemon or hardware needed.

## Commands

| Command | What it does |
| --- | --- |
| `audiod [--daemonize] [--foreground] [--null] [--capture FILE] [--volume N]` | Mixer daemon. Foreground by default. Second instance exits with "already running". SIGTERM/SIGINT stop it cleanly and print frame counters. |
| `volume` / `volume status` | Master percent, mute, output (hardware or null sink), clients, counters. |
| `volume <0-100>` / `volume +N` / `volume -N` | Set or adjust master volume. |
| `volume mute` / `unmute` / `toggle` | Master mute. |
| `volume test [Hz] [ms]` | Test tone through the mixer (default 440 Hz, 700 ms). |
| `volume --hw status` / `--hw <0-100>` / `--hw mute` / `--hw unmute` | Talk to the AC97 codec mixer directly, bypassing audiod (diagnostics). |
| `mixer [list]` | Master state plus every client: id, name, gain, mute, queued, dropped, kind. |
| `mixer master <0-100>`, `mixer mute`, `mixer unmute` | Master control. |
| `mixer client <id> gain <0-200>`, `mixer client <id> mute/unmute` | Per-client control. |
| `aplay FILE.wav` | Play WAV (PCM 8/16/24/32-bit or float32, mono/stereo, any rate, resampled to 48 kHz) through audiod. |
| `aplay --raw [--rate HZ] [--channels 1\|2] FILE` | Play raw s16le PCM (`-` for stdin). |
| `aplay --tone HZ [--seconds N] [--gain N]` | Generated tone. |
| `aplay --device FILE.wav` | Write straight to `/dev/ac97`, bypassing the mixer (single writer, gain applied in aplay). |
| `aplay --null --out OUT.wav [--volume N] FILE.wav` | Offline render with volume applied. |
| `power status` | `power.*` config plus which actions this kernel supports. |
| `power button [--yes] [--dry-run]` | Perform the configured `power.power_button` action. |
| `power shutdown\|poweroff\|reboot\|halt [--yes] [--dry-run]` | Same as the standalone commands. |
| `shutdown`, `poweroff`, `reboot` | Sync, confirm, request the action. Flags: `--yes`, `--dry-run`, `-r` reboot, `-h` halt, `-P` poweroff, `now`. |

All of these are picked up by the existing Makefile wildcards
(`userland/utils/*.c` to `/bin`, `userland/apps/*.c` to `/usr/apps`,
libc headers to `/usr/include`); no Makefile or mkinitrd change is needed
for the binaries themselves.

## Client API: `<sys/audio.h>`

Header-only (static inline) so no libc rebuild ordering is involved.
One `jap_audio_t` per stream; not thread-safe (shared static buffers).

```c
#include <sys/audio.h>

jap_audio_t *a = jap_audio_open("myapp", 0, 100);
if (!a) { /* audiod not running, errno set */ }
jap_audio_write(a, frames, frame_count);
jap_audio_drain(a, 5000);
jap_audio_close(a);
```

- `jap_audio_open(name, flags, gain_percent)` connects to the `audiod`
  IPC service and registers a client. `flags` is 0 for playback or
  `JAP_AUDIO_CONTROL` for control-only clients (volume/mixer style; PCM
  from them is rejected with EPERM). Gain is 0-200%. The returned struct
  exposes `client_id`, `hardware` (0 = null sink), `master_percent`,
  `muted`.
- `jap_audio_write(a, const int16_t *frames, uint32_t frame_count)` takes
  interleaved s16le stereo 48 kHz frames. It chunks to 2048 frames,
  waits for the daemon ACK per chunk, and paces itself when the ring is
  more than half full, so a well-behaved client never overruns. Frames
  the daemon had to drop (ring full) accumulate in `a->dropped_frames`.
- `jap_audio_drain(a, timeout_ms)` waits until this client's ring is
  empty. Closing without draining is also safe: the daemon keeps playing
  the queued ring after disconnect (shown as `name (draining)` in
  `mixer`) until it empties.
- `jap_audio_set_gain(a, 0..200)`, `jap_audio_set_master(a, 0..100)`,
  `jap_audio_set_mute(a, 0|1)`, `jap_audio_flush(a)` (drop own queued
  frames), `jap_audio_set_client_gain(a, id, pct)` and
  `jap_audio_set_client_mute(a, id, 0|1)` for controlling other clients.
- `jap_audio_status(a, &status)` fills `struct jap_audio_status`:
  hardware, rate, master, mute, client table, frames played/dropped,
  periods written, device errors.
- `jap_audio_tone(a, hz, ms, gain_percent)` generates a sine with 10 ms
  fade in/out.
- Direct codec access without the daemon: `jap_audio_hw_set_volume(pct)`,
  `jap_audio_hw_set_mute(0|1)`, `jap_audio_hw_query(buf, cap)` returning
  the driver status line. These open `/dev/ac97` themselves.

Format is fixed: s16le, stereo, 48000 Hz (`JAP_AUDIO_RATE`). Resampling
and format conversion are the client's job (`aplay` shows how).

## IPC protocol (service name `audiod`, IPC_PUBLIC)

Every message is `struct jap_audio_msg` (magic `0x4a415031`, op, flags,
seq, arg0, arg1, length) plus `length` payload bytes, one IPC message per
request and per reply. Ops: HELLO (payload `jap_audio_hello`: name, gain,
flags) -> WELCOME (`jap_audio_welcome`), PCM (arg0 = frames, payload =
frames) -> ACK (arg0 = queued frames, arg1 = dropped total), SET_GAIN /
SET_MASTER / SET_MUTE / SET_CLIENT_GAIN / SET_CLIENT_MUTE / FLUSH -> OK
(arg0 = master, arg1 = muted), GET_STATUS -> STATUS
(`jap_audio_status`), anything else -> ERROR (arg0 = errno). Max 16
clients. A client that disconnects mid-stream leaves its ring draining;
a control client leaves nothing. The daemon is the only writer to
`/dev/ac97` in normal operation; direct writers bypass volume and mixing
by design and are documented as such.

## AC97 driver control frame

`userland/drivers/ac97.c` now also accepts one reserved 16-byte write,
`struct jap_audio_hw_frame` (`magic = "JAPAC97\001"`, op, value), because
the jmod custom-device path has no ioctl channel: op 1 sets codec volume
percent (mapped to the 1.5 dB attenuation steps of NAM registers 0x02
master and 0x18 PCM-out), op 2 sets codec mute (bit 15 of both), op 3
queries. Every control frame makes the driver push a status line to the
read ring, e.g.
`ac97 volume=80 mute=0 rate=48000 bytes=... queued=... playing=1 master=0x0606 pcm=0x0606`.
PCM writes of any other length or content are unchanged. A PCM write of
exactly 16 bytes starting with the magic is reserved and will be treated
as control; `audiod` always writes 4096-byte periods and `aplay --device`
writes 4096-byte chunks except possibly a final partial chunk, which
cannot start with the magic unless the audio data itself does.
Driver default codec volume is 80% (attenuation 6, the previous hardcoded
`0x0606`).

## Power

`shutdown`, `poweroff`, `reboot`, and `power` share `<sys/power.h>`.
Behavior, in order: `--dry-run` prints the exact steps and exits 0;
non-root exits 1 with a clear message; without `--yes` it asks on the
terminal (`[y/N]`, anything but y cancels, exit 1) and refuses outright
when stdin is not a terminal; then it prints, calls `sync()`, and issues
the kernel request. `sync` is also a standalone command. Kernel
`sync()` flushes filesystems and block-device flush callbacks before
poweroff, halt, or reboot.

Syscall 541 `sys_power(cmd)` contract: command 0 queries capabilities
(1 = poweroff, 2 = halt, 4 = reboot) without side effects or root;
1 = poweroff, 2 = halt, 3 = reboot; unknown commands return `-EINVAL`.
Actions require euid 0 or egid 44 (`video`), the narrow privilege used
by the setgid window manager and Sound and Power app after their inline
confirmation. Poweroff parses ACPI FADT/DSDT `_S5_` and writes PM1a/PM1b,
with QEMU/Bochs fallback ports. Halt and reboot stop the other CPUs
first. There is no suspend; `power status` says so instead of pretending.

`power button` performs `power.power_button` (`ask` prompts
shutdown/reboot/cancel on a terminal, `shutdown` and `reboot` act,
`none` does nothing). The WM implements `power.idle_minutes`: after the
configured input idle time it blanks the screen, and keyboard or mouse
input wakes it while swallowing the waking input. Zero disables blanking.

## GUI app

`/usr/apps/sound` ("Sound and Power", `userland/apps/sound.c`) shows
master volume, Volume -/+, Mute, Test tone, live hardware/null-sink
status, and Shut down / Reboot buttons with an inline Confirm/Cancel
step. The start menu also has Sound and Power, Restart, and Shut down;
Restart and Shut down require a second click on the confirm label.

## Validation done

- `tools/test_phase6.py` passes in QEMU: AC97 WAV capture was
  3,796,304 bytes with peak 17999 at master 100% and peak 5399 at
  master 30% for the same tone path, proving the mixer scales samples.
  `mixer`, `volume --hw status`, and `aplay --tone` also ran against
  the emulated codec.
- The same test wrote `power.txt`, ran `sync`, powered off through
  `shutdown --yes`, verified the marker with host `debugfs`, and passed
  host `e2fsck`. A separate `-smp 1 -no-reboot` session wrote
  `reboot.txt`, synced, rebooted, and host-verified the marker.
- Desktop screenshots verified the start menu, Sound and Power window,
  idle blanking with the test-only `JAPOS_UI_IDLE_SECONDS=8` override,
  and wake on keyboard input.
- Host-side mixer checks also measured master 50% peak 9000, mute peak
  0, master 100% peak 18000, two-client mixing, and WAV resampling.
- Suspend is not supported. ACPI power-button events are not exposed by
  the kernel yet; `power button` is the command path for the configured
  action.
