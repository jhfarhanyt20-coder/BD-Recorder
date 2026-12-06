# BD Recorder

A lightweight game and screen recorder for Windows 10/11, in the spirit of
NVIDIA ShadowPlay, made for low-end PCs and working on any PC. Press a hotkey:
recording starts. Press it again: the MP4 is saved. Pure C++ / Win32 /
Direct3D 11 / Media Foundation / GDI+: ~500 KB app, ~700 KB installer, no
runtime, no FFmpeg, no dependencies. Part of the **BD Gaming Suite** (with BD DPI).

**Download:** [latest BD-Recorder-Setup.exe](https://github.com/jhfarhanyt20-coder/BD-Recorder/releases/latest/download/BD-Recorder-Setup.exe)
· [all releases](https://github.com/jhfarhanyt20-coder/BD-Recorder/releases)

## Install / uninstall

- Run `BD-Recorder-Setup.exe` → **Install** (per-user, no admin). Installs to
  `%LOCALAPPDATA%\Programs\BD Recorder`, adds Start menu / desktop shortcuts and
  (optionally) starts with Windows in the tray.
- Uninstall from **Settings → Apps → BD Recorder**, or `uninstall.exe` in the
  install folder. It removes the program, shortcuts, startup entry, uninstall
  entry and its settings/logs (`%APPDATA%\BD Recorder`). **Your recordings are
  never deleted.**
- Silent: `BD-Recorder-Setup.exe /silent` (an update keeps your choices),
  `/silent /run` (install, then start; used by the in-app updater),
  `uninstall.exe /silent`.

## Using it

| Hotkey (default) | What it does |
|---|---|
| **Alt+F9** | Start / stop recording |
| **Alt+Shift+F10** | Instant Replay on / off |
| **Alt+F10** | Save the last N seconds (Instant Replay) |
| **Alt+F12** | Screenshot (PNG) |
| **Alt+F8** | Mute / unmute the microphone |

Every hotkey can be changed to **any key or combination**, including a single
key such as F2 or F5 (Hotkeys tab: click a box, press the key; Esc cancels,
Backspace clears). Defaults avoid plain F-keys because BlueStacks / Free Fire
keymaps often use them. If a game swallows hotkeys, turn on **Use the keyboard
hook**: it listens to keys without taking them away from the game (it is
installed again whenever another window comes to the front, so an emulator's
own hook cannot get ahead of it).

**Games / emulators that run as administrator** (BlueStacks / MSI App Player
often has "Run as administrator" set): Windows does not let a normal program
see keys while an admin window is in front, so hotkeys do nothing there.
BD Recorder notices this and says so. Fix: **General → Run as administrator**
(one Windows prompt). With "Start with Windows" on, it then starts through a
Task Scheduler logon task with highest privileges, so there is no prompt at
every logon. Turning the option off removes the task again.

- **Output:** MP4 (H.264 + AAC 48 kHz stereo). Plays on phones, uploads to
  YouTube / Facebook, opens in any editor (CapCut, Premiere, DaVinci…).
  The picture is the full screen as it is: same shape as your monitor, nothing
  cropped. Default folder `Videos\BD Recorder`, name `BD-Rec_<date>_<time>.mp4`
  (pattern tokens `{date} {time} {YYYY} {MM} {DD} {hh} {mm} {ss} {app}`).
- **Source:** the whole monitor (pick which one) or one window (for example the
  BlueStacks window, found again by its program each time).
- **Sound:** PC sound (WASAPI loopback) and/or a microphone, each with its own
  volume. On Windows 10 2004+ the PC sound is "everything except BD Recorder
  itself" (process loopback), so its start / stop / save sounds never end up in
  the video. The mic can be muted with a hotkey while recording.
- **Clean up my voice** (Audio, on by default when the mic is on): built in, no
  other software. A mains-hum remover (8 narrow notches on 50 or 60 Hz and its
  harmonics, the frequency found automatically), an 80 Hz 4th-order high-pass
  (rumble), spectral noise reduction that learns
  the steady background (fan, AC, hiss; Low / Medium / High = about −4 / −16 /
  −28 dB), a gate between words, a compressor that evens out loud and quiet
  speech, +11 dB make-up and a limiter (never clips).
  **Noise reduction: Low / Medium / High.** Hum (exactly 49.9 Hz on the
  developer's mic) goes from −25.6 to −74 dB. What software cannot remove is a
  noisy mic's own hiss *inside* the voice frequencies while you talk: lower
  Windows' "Microphone Boost", speak closer to the mic, or use a quieter mic.
  (0.0.8 tried an AI denoiser, RNNoise; on this mic it did not help that and
  cost CPU, so it was removed in 0.0.9.) 21 ms delay, compensated,
  so the voice stays in sync. Cost: 0.16 % of an i5-4570 (measured).
- **Feedback:** short sounds, BD Recorder's own small notification card in the
  bottom-right corner (gone after 1 s; problems stay 3 s), optional tiny "REC 00:12"
  overlay (a separate click-through window, never injected into the game, and
  excluded from the recording itself on Windows 10 2004+). The tray icon turns red.
- **Logs:** `log.txt` and `perf.log` live in `Logs` inside the video folder (or a
  folder chosen in Output), never in AppData/Temp, so PC cleaners keep them. Any
  stall is written down with its time and cause.
- **Performance log** (General): every 2 s, BD Recorder's CPU %, GPU 3D % (the
  game), GPU video-encode %, BD Recorder's own GPU %, frames, dropped, late, queue
  → `perf.log` in the Logs folder. The Home tab shows the same numbers live.

### Presets: Low / Medium / High / Custom

On first start BD Recorder looks at the PC and picks a preset (**Auto**):

| PC | Auto picks | Picture |
|---|---|---|
| No hardware encoder | Low | ≤ 720p, 30 FPS (software would be heavy) |
| Integrated GPU, < 8 CPU threads (e.g. i5-4570 + HD 4600) | Low | 720p 60 FPS, VBR ~7.5 Mbps, fastest encoder effort |
| Integrated GPU, 8+ threads, or a card with 2–5 GB | Medium | 1080p 60 FPS, VBR ~15 Mbps |
| Card with 6 GB+ and 8+ threads | High | up to 1440p 60 FPS, VBR ~20–35 Mbps |

Never above the screen's own resolution, never more FPS than the screen shows.
**Custom**: resolution (native / 1080p / 900p / 720p / 540p), FPS (24–144),
rate control (CBR / VBR / CQP), bitrate or QP, keyframe interval, encoder
effort, and which hardware encoder (Intel Quick Sync / NVIDIA NVENC / AMD).

### Instant Replay

Like ShadowPlay: while it is on, the last 15–120 s (default 30) are kept in RAM
as **already encoded** packets. Saving writes them into an MP4 — nothing is
encoded twice, a clip always starts on a keyframe. RAM use is shown in the tab
(30 s at 7.5 Mbps ≈ 27 MB). While it is on, the GPU works exactly as if
recording; starting a real recording then costs nothing extra.

## Updates

General → **Check for updates** reads the public GitHub release list (and once
every 6 hours in the background). When a newer version exists, **Update now**
downloads `BD-Recorder-Setup.exe` and runs it silently; the new version starts.
Unlike BD DPI, the recorder never locks itself: updates are only offered.

## How it works

```
Desktop Duplication (whole monitor)  or  Windows.Graphics.Capture (one window)
        │  GPU texture (BGRA), never copied to system memory
        ▼
ID3D11VideoProcessor: scale + BGRA → NV12 (+ mouse pointer blended)   ← GPU
        ▼
Media Foundation hardware H.264 encoder (Quick Sync / NVENC / AMF),
fed D3D11 textures through IMFDXGIDeviceManager — no readback
        ▼
encoded packets ──► MP4 file (sink writer, pass-through)
               └──► Instant Replay ring buffer (RAM)
WASAPI loopback + mic → mix → AAC (Media Foundation) ──┘
```

- One D3D11 device (on the GPU that shows the monitor) for capture, scaling and
  the encoder; multithread protection on. No shaders, no `Map()` of frames.
- Three video threads, so a game that keeps the GPU busy never breaks the
  timing: the **capture** thread grabs and converts screen images (it may be
  slowed by the game), the **clock** thread (MMCSS "Capture", high-resolution
  waitable timer, no busy loop) sends the newest image every frame — the last
  one again if nothing changed, and the missed ones after a system stall — so
  the file is a steady 60 FPS with no time gaps, and a **feeder** thread hands
  frames to the hardware encoder. Desktop Duplication never waits inside
  `AcquireNextFrame` (that would hold the shared D3D11 lock and stall the encoder).
  A pool of 12 NV12 textures and a 48-frame encoder queue ride out GPU-heavy
  moments; Media Foundation tells us when the encoder is done with each texture.
- The encoder is event-driven (async MFT): rate control, bitrate, GOP
  (default 2 s), 0 B-frames, low-latency mode via `ICodecAPI`.
- Audio packets carry the QPC time they were captured; samples are placed on
  the same clock as the video, so picture and sound stay together after silence,
  device hiccups and clock drift.
- The UI thread does nothing while recording except a 0.5 s status refresh.
- BD Recorder never changes Windows settings. The only system entry is the
  optional "Start with Windows" (HKCU Run key).

## Measured on the development PC

i5-4570 (4 cores / 4 threads), Intel HD Graphics 4600 only, 16 GB dual-channel
DDR3, 1366×768 @ 60 Hz, Windows 10 21H2. Full details: `docs/benchmarks.md`.

| | Result |
|---|---|
| BD Recorder CPU while recording 720p60 (desktop) | 0.18–1.05 % of the whole CPU |
| BD Recorder CPU idle in the tray (not recording) | 0.000 % over 20 s, 16 MB RAM |
| Frames | exactly 60.00 FPS in the file, 0 dropped, 0 timestamp gaps |
| Free Fire in BlueStacks, 60 s while playing (0.0.3) | 60.00 FPS, 0 gaps, 0 dropped, 2.3 % CPU |
| A/V sync (flash + beep test, 18 events) | +8 ms average (−28 … +22 ms) |
| **Game FPS loss** | **not measured yet** — needs a session with BlueStacks + Free Fire |

## Limits (honest)

- **0 % impact is impossible on an integrated GPU.** The same GPU (e.g. HD 4600)
  renders the game and does the capture copy and the scaling. The hardware
  encoder itself is a separate block of the chip, so the cost is small, but not
  zero. Expect a few percent fewer game FPS on weak iGPUs; the performance log
  shows the real numbers on your PC.
- **Exclusive fullscreen** games and **protected video** (Netflix, some
  players) can record black. Windowed or borderless windowed works best.
- **No hardware encoder** (very old GPU or missing driver): BD Recorder refuses
  to start and tells you to update the graphics driver. A software encoder is
  not used, because it would load the CPU heavily during games.
- When the game keeps the GPU at 100 %, an integrated GPU's encoder slows down
  (on Haswell part of Quick Sync shares the game's execution units). BD Recorder
  then encodes only changed frames, so the video keeps the real movement, but
  some frames can be missing in those moments. Capping the game at the monitor's
  refresh rate (e.g. BlueStacks 90 → 60 FPS on a 60 Hz screen) frees about a
  third of the GPU and avoids it.
- Desktop capture cannot record more FPS than the monitor shows (60 Hz screen →
  60 FPS max), even if the game runs at 90.
- Window capture on Windows 10 shows a thin yellow border around the window
  (drawn by Windows; it is not in the video). Windows 11 hides it.
- Rotated monitors are recorded unrotated; HDR is recorded as SDR.

## Build from source

Visual Studio Build Tools (MSVC x64) and the Windows SDK, nothing else.

```
build.bat     → build\BDRecorder.exe, dist\BD-Recorder-Setup.exe,
                build\bdrec-cli.exe (engine test), build\mp4_verify.exe, build\avsync_flash.exe
test.bat      → unit tests (settings, presets, hotkeys, file names, geometry, H.264, replay ring)
tools\probe\build-probe.bat → build\encoder_probe.exe (PC check: encoders, capture, GPU NV12, audio)
```

Measuring: `bdrec-cli -t 300` records 5 minutes and prints frames / dropped /
CPU every second; `mp4_verify file.mp4` checks frames, gaps, keyframes and
sound; `avsync_flash 20` + `mp4_verify file.mp4 --sync` measures A/V sync.

Releases: push a tag `v<version>` matching `src/version.h`; GitHub Actions runs
the tests, builds and publishes `BD-Recorder-Setup.exe`. Versions go up one
step at a time: 0.0.1, 0.0.2 … 0.0.100, then 0.1.0, 0.1.1 … 0.1.100, then 0.2.0;
after x.100.100 comes (x+1).0.0. The CI refuses any other number.

## License

Copyright (c) 2026 Jamil Hussain (JH Farhan), BDCoder AI. All rights reserved.
