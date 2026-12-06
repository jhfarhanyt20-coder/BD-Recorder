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

## 0.0.4: GPU fully busy (gpu_load tool, HD 4600 at 100 %)

The user's five game videos with 0.0.3 had no small hitches any more, but four 3–4 s holes at Free Fire round
changes, and the game screen sometimes looked stuck after starting a recording. Reproduced with `gpu_load`
(a pixel-shader load that keeps the HD 4600 at 100 %):

| GPU priority of BD Recorder's work | load FPS loss while recording | recording FPS |
|---|---|---|
| 0 | 6.6 % | 21.8 |
| −2 | 6.9 % | 24.1 |
| −4 | 7.6 % | 25.6 |

Priority does not help: on Haswell part of Quick Sync runs on the same execution units the game uses, so at
100 % GPU the encoder slows down whatever the priority. Kept at 0.

Fix: while the encoder is behind, unchanged-screen ticks are not encoded (players keep the last frame):

| 25 s at 100 % GPU | 0.0.3 | 0.0.4 |
|---|---|---|
| New images in the file | 36 | **355** |
| Dropped | 1177 | **10** |

Medium load (`gpu_load 40 120`): 0 dropped. Logs (`log.txt`, `perf.log`) now go to `Logs` in the video folder
(or a folder chosen in Output), and the log names every stall: "Encoder could not keep up for N ms",
"Clock thread was held up N ms", "GPU convert took N ms".

Advice for HD 4600-class PCs: cap the game at the monitor's refresh rate (BlueStacks 90 → 60 FPS on a 60 Hz
screen); the extra frames are never shown but cost about a third of the GPU.

## 0.0.5: mic voice cleanup

`testsoice_test.cpp` (synthetic) and a live test with the user's USB mic:

| | Result |
|---|---|
| Steady noise alone, Low / Medium / High | −2…−4 / −14…−16 / −26…−28 dB |
| Voice-like signal vs noise between words | 20.6 → 30.8 dB |
| Loud input | never above 0.93 (no clipping) |
| Delay | 21.3 ms (compensated: the mic is read 1024 samples ahead) |
| CPU (60 s of audio processed) | 317 ms → **0.13 % of the whole i5-4570** |
| User's USB mic, 15 s of room noise only | background −22.6 dB raw → **−41.7 dB** cleaned |

## 0.0.6: BD Recorder's own sounds left out

The user's first mic recording with 0.0.5 (22.8 s): 60.00 FPS, 0 dropped, background −42.7 dB, voice −11…−26 dB,
no clipping in the voice; the only 9 clipped samples were BD Recorder's own start beep at 0.03 s.
0.0.6 records PC sound with process loopback excluding BD Recorder (Windows 10 2004+):

| Test | Result |
|---|---|
| Tone played by the recording process itself | not in the file (digital silence) |
| Beeps from another program | all recorded; A/V sync +12 ms (+1 … +18) |

## 0.0.7: mains hum ("গুম") removed

`spectrum` on the user's raw USB mic, nobody speaking: a 50 Hz hum at **+2 dB** (louder than speech) with odd
harmonics 150 / 250 / 350 Hz (−22 / −28 / −33 dB) — electrical mains hum — plus broadband hiss −30…−38 dB.
0.0.6 left 50 Hz at −28 dB and boosted the harmonics during speech. 0.0.7 adds 8 narrow notches (2.9 Hz wide
at 50 Hz … 5.7 Hz at 400 Hz) on 50 or 60 Hz, detected automatically, and an 80 Hz 4th-order high-pass.

Same 10 s of the user's raw mic, cleaned offline (`voice_offline`, Medium):

| Background band | raw | 0.0.6 | 0.0.7 |
|---|---|---|---|
| 20–60 Hz (hum) | +4 dB | −26 dB | **−61 dB** |
| 120–250 Hz (harmonics) | −20 | −34 | **−53** |
| 1–2 kHz (hiss) | −30 | −47 | **−52** |
| 8–16 kHz (hiss) | −38 | −52 | **−57** |

Voice band (250–500 Hz, loud parts) unchanged (+3 dB both). Synthetic tests: hum vs voice −52.8 dB (50 Hz),
−50.5 dB (60 Hz), both detected correctly. Live pipeline: 50 Hz +2 → −47 dB, quietest parts −70 dB, no
clipping. CPU 0.16 % of the i5-4570.

## 0.0.8: AI noise reduction (RNNoise)

After 0.0.7 the user (rear USB port, Medium) still heard a little noise *while speaking*: between words the
recording was −57 … −68 dB, but classic spectral reduction cannot separate noise that sits in the voice's own
frequencies. Added RNNoise v0.1.1 (Xiph, BSD-3; VLAs → `_alloca` for MSVC) as noise-reduction mode "AI", with a
gate driven by its voice detector, and flush-to-zero for the audio thread (denormals had doubled its cost).

`voice_eval` — real speech (Windows TTS, 13.6 s, active speech −12 dBFS) + 12 s of the user's raw USB mic noise:

| Mode | Noise between words | Delay vs read-ahead | CPU (i5-4570, whole CPU) |
|---|---|---|---|
| none | −22.3 dB | – | – |
| Medium | −42.6 dB | 1024 / 1024 | 0.20 % |
| High | −43.6 dB | 1024 / 1024 | 0.19 % |
| **AI** | **−63.6 dB** | 960 / 960 | **0.53 %** (0.84 % on the heaviest synthetic input) |

Live, the user's mic in AI mode, nobody talking: digital silence; whole recorder 1.28 % CPU with video.
App size 794 KB. The files mix / medium / high / ai .wav were given to the user to compare by ear.

## 0.0.9: AI mode removed again

The user's test with 0.0.8 AI: the noise heard *with* the voice was still there, and CPU was higher. Analysis of
that recording (`humscan`, 0.05 Hz steps): the hum is exactly 49.90 Hz, −25.6 dB in the raw mic and −74.0 dB in
the video — removed. What remains is the mic's own broadband hiss inside the voice band (raw mic noise ≈ −22 dB
RMS, very high), which neither the spectral reduction nor RNNoise can separate from the voice. As agreed with
the user ("if it does not help and costs CPU, drop it"), RNNoise was removed: app 794 KB → 589 KB, voice chain
back to 0.17 % CPU. Advice: lower Windows' Microphone Boost, speak closer, or a quieter mic.

## Still to measure (needs the game)

- BlueStacks + Free Fire: 5 min without recording vs 5 min recording – average FPS, 1 % lows, BD Recorder CPU %.
  The app's **Performance log** (General tab) writes CPU / GPU 3D / GPU encode / own GPU / dropped frames every 2 s
  to `%APPDATA%\BD Recorder\perf.log` during that test.
- Average FPS and 1 % lows need a frame-time logger (e.g. Intel PresentMon); not installed without permission.
  Until then, BlueStacks' own FPS counter is the reference.
