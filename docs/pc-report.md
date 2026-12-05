# BD Recorder – PC report (Step 0 / M0)

Checked on 2026-12-05 on the target PC. Raw probe output: [probe-output.txt](probe-output.txt).
Re-run with `tools\probe\build-probe.bat` then `build\encoder_probe.exe` after every milestone, driver or Windows change.

## Hardware and software found

| Item | Result | Matters because |
|---|---|---|
| Windows | 10 Pro 21H2, build 19044.1320, 64-bit | Desktop Duplication (Win 8+) ✅, Windows.Graphics.Capture (1903+) ✅ |
| CPU | Intel Core i5-4570 (Haswell), 4 cores / 4 threads, 3.2 GHz | No hyper-threading: every busy thread competes with the game |
| GPU | Intel HD Graphics 4600 only (no dedicated GPU), driver 20.19.15.5171 (Nov 2020, the last Intel driver for this GPU), D3D feature level 11.0 | Same GPU renders the game and does capture + scaling → 0 % impact is impossible |
| Hardware encoder | **Intel Quick Sync Video H.264 Encoder MFT** (VEN_8086), async, D3D11-aware, accepts our D3D11 device (zero-copy), NV12 input, High profile 720p60 OK | The whole low-CPU plan rests on this ✅ |
| HEVC encoder | none (Haswell has no HEVC hardware) | H.264 only; HEVC option hidden on this PC |
| Software fallback | Microsoft "H264 Encoder MFT" present | Only offered with a CPU warning, never chosen silently |
| ICodecAPI | rate control, bitrate, GOP, B-frames, low-latency, QP, quality-vs-speed all supported | Every quality setting in the plan can be applied |
| GPU convert | ID3D11VideoProcessor: BGRA in ✅, NV12 out ✅, scaling ✅ | Scale + colour convert stays on the GPU |
| RAM | 16 GB (15 GB usable), 2 × 8 GB DDR3-1600, ChannelA + ChannelB = **dual channel** | Good for the iGPU; a 30–120 s replay buffer (≈ 30–120 MB) is no problem |
| Display | **1 monitor, 1366×768 @ 60 Hz** (not 1080p) | Native capture is 1366×768; nothing above 60 FPS can be captured from the desktop |
| Disks | C: Kingsand A300 120 GB SSD – **only 16.7 GB free**; D: and E: on Seagate 320 GB HDD – 97.7 / 85.5 GB free | `Videos` is on C: and would fill quickly (≈ 3.6 GB per hour at 8 Mbps); HDD is fast enough for these bitrates |
| Audio out (loopback) | Speakers (USB Audio Device), 48 kHz, 2 ch, float | AAC 48 kHz stereo, no resampling needed |
| Microphone | Microphone (USB Audio Device), 48 kHz, 1 ch, float | Mono mic upmixed to stereo in the mixer |
| Toolchain | Visual Studio Build Tools 2026 (v18.12, MSVC x64), Windows SDK 10.0.26100.0, git, gh | Same as BD DPI – nothing to install |
| BlueStacks | BlueStacks 5.9.300 (MSI edition), renderer **OpenGL** (`graphics_renderer="gl"`), max FPS 90, FPS display on | GL window: Desktop Duplication works in windowed/borderless; WGC window capture also works for GL windows |
| Desktop Duplication test | started on DISPLAY1, frames BGRA8, 0 timeouts | Capture path works on this PC |

## What this changes in the plan

1. **The screen is 1366×768, not 1080p.** "1080p60" from the plan would mean up-scaling (more GPU work, bigger files, no extra detail). Recording at native 1366×768 or 1280×720 is the honest choice here.
2. **60 FPS is the ceiling.** Free Fire runs at ~90 FPS inside BlueStacks, but the monitor shows 60 Hz, so Desktop Duplication gives at most 60 new frames per second. 60 FPS recording is the maximum that makes sense.
3. **Default output folder should not be on C:** (16.7 GB free on a 120 GB SSD). Proposed default: `D:\BD Recorder` (HDD, 97.7 GB free). 8–12 Mbps is ~1–1.5 MB/s, far below what the HDD can write.
4. **H.264 only** – no HEVC hardware on Haswell.
5. **Game-FPS measurement:** BlueStacks' own FPS counter is on, but it cannot log averages or 1 % lows. For `docs/benchmarks.md` a frame-time logger is needed (e.g. Intel PresentMon, free, MIT). It will be asked for before installing; until then FPS is read from BlueStacks' counter and reported as such.

## Proposed defaults (from these results)

| Preset | Resolution | FPS | Rate control | Bitrate | Keyframe | B-frames |
|---|---|---|---|---|---|---|
| **Low-end (default here)** | 1280×720 | 60 | VBR | 8 Mbps | 2 s | 0 |
| Balanced | native 1366×768 | 60 | VBR | 12 Mbps | 2 s | 0 |
| Quality | native 1366×768 | 60 | CQP (QP 22) | – | 2 s | 0 |
| Custom | any | 30/60/custom | any | any | any | any |

- 1280×720 is 16-aligned (clean for the encoder), the standard YouTube/Facebook size, and ~12 % fewer pixels than native, which lowers the shared-GPU load of the scaler/encoder.
- Encoder: Intel Quick Sync (auto). Software encoder only by explicit choice, with a warning.
- Audio: system sound on (USB speakers loopback), mic off by default, AAC 48 kHz stereo 160 kbps.
- Capture: Desktop Duplication of DISPLAY1 by default; window capture (WGC) for the BlueStacks window as an option.
- Hotkeys: Alt+F9 record, Alt+F10 replay save, Alt+F12 screenshot.

## Notes

- Desktop Duplication counted 128 "frames" in 1 s on a 60 Hz screen: that count includes mouse-pointer-only updates (no new image). The recorder will pace with a waitable timer at the target FPS and repeat the last frame when nothing changed, as planned.
- Intel driver 20.19.15.5171 is the final driver Intel released for HD 4600; there is nothing newer to install.
