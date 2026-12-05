# BD Recorder – measurements

All numbers are measured on the target PC (i5-4570, HD Graphics 4600, Windows 10 21H2, 1366×768 @ 60 Hz).
Nothing here is estimated. Tools: `build\bdrec-cli.exe` (engine + CPU meter), `build\mp4_verify.exe` (file check),
`build\avsync_flash.exe` (A/V sync signal).

## Video engine, desktop only (no game running)

Desktop Duplication → ID3D11VideoProcessor (NV12, GPU) → Intel Quick Sync H.264 (D3D11 textures, no readback) → MP4.

| Test | Output | Frames | FPS in file | Timestamp gaps | Dropped | Keyframes | Bitrate | BD Recorder CPU (whole CPU) |
|---|---|---|---|---|---|---|---|---|
| Auto preset (= Low here), 15 s, video playing, no audio | 1280×720 @ 60, VBR 7.5 Mbps | 903 | 60.00 | 0 | 0 | every 120 frames (2 s) | 6.39 Mbps | **0.18 %** |
| Custom native CQP 23, 10 s, still desktop, no audio | 1366×768 @ 60 | 601 | 60.00 | 0 | 0 | every 120 frames | 0.69 Mbps | 1.56 % (includes start-up) |
| Auto + PC sound, 12 s | 1280×720 @ 60 + AAC | 720 | 60.00 | 0 | 0 | every 120 frames | – | **0.29 %** |
| Auto + PC sound, A/V sync test, 23 s | 1280×720 @ 60 + AAC | 1381 | 60.00 | 0 | 0 | every 120 frames | – | 0.75–1.05 % |

- Repeated frames are expected: when the screen does not change, the last image is sent again (constant 60 FPS file).
- Frames decoded and checked by eye: correct colours (BT.709 limited range), correct scaling, sharp text,
  mouse pointer drawn.

## A/V sync

`avsync_flash 20` flashes a white square and plays a 1 kHz beep at the same moment once a second; the recording is
then analysed by `mp4_verify --sync` (white-flash detection on the video, Goertzel 1 kHz detector on the audio).

| Run | Pairs | Average | Range |
|---|---|---|---|
| Timeline-placed audio (QPC timestamps from WASAPI) | 15 | **+8 ms** | −28 … +22 ms |

+ means the sound comes slightly after the picture. The video side is quantised to 16.7 ms frames, so ±17 ms
is the measurement's own resolution. Target was ±40 ms: met.
(An earlier version placed audio by arrival time and measured about −36 ms; fixed.)

## App (tray, hotkeys)

| Check | Result |
|---|---|
| Alt+F9 record 5.8 s → stop | MP4 348 frames, 60.00 FPS, 0 gaps, sound present |
| Instant Replay on, Alt+F10 after ~8 s | MP4 7.8 s, 470 frames, 60.00 FPS, 0 gaps, starts on a keyframe, sound present |
| Alt+F12 | PNG of the monitor (with pointer) |
| Install / uninstall (silent) | files, shortcuts, Run key, uninstall entry created and fully removed; recordings kept |
| App size | BDRecorder.exe ~500 KB, BD-Recorder-Setup.exe ~690 KB |
| Idle in the tray, not recording (20 s) | 0.000 % CPU, 15.8 MB RAM |

## Free Fire in BlueStacks (MSI App Player), 0.0.2 → 0.0.3

The user's own 4 min 24 s recording with 0.0.2 showed short hitches in GPU-heavy moments:
59.45 FPS in the file, 66 timestamp gaps (~145 frames), 136 dropped, 87 late ticks, largest gap 133 ms.
Stage timings measured in game: grabbing the screen up to 39 ms and handing a frame to the encoder up to 28 ms,
both on the thread that keeps the clock.

0.0.3 fix: three video threads (capture / clock / encoder feeder), Desktop Duplication never waits inside
`AcquireNextFrame` (that holds the shared D3D11 lock and stalled the encoder), missed ticks are filled with the
last image, deeper buffers (encoder queue 48, 12 GPU images).

| 60 s while playing (GPU 3D 42–59 %) | 0.0.2 engine | 0.0.3 engine |
|---|---|---|
| FPS in the file | 59.45 (user's 4 min file) | **60.00** |
| Timestamp gaps | 66 | **0** |
| Dropped / late ticks | 136 / 87 | **0 / 0** |
| Clock wake worst | – | 2.3 ms |
| Encoder hand-off worst | 27.7 ms | **2.5 ms** |
| BD Recorder CPU | 0.3–2.4 % | 2.3 % |

The one-second capture loss in the user's file came from a Windows admin prompt (UAC secure desktop), which no
program may record; the recorder continued by itself.

## Still to measure (needs the game)

- BlueStacks + Free Fire: 5 min without recording vs 5 min recording – average FPS, 1 % lows, BD Recorder CPU %.
  The app's **Performance log** (General tab) writes CPU / GPU 3D / GPU encode / own GPU / dropped frames every 2 s
  to `%APPDATA%\BD Recorder\perf.log` during that test.
- Average FPS and 1 % lows need a frame-time logger (e.g. Intel PresentMon); not installed without permission.
  Until then, BlueStacks' own FPS counter is the reference.
