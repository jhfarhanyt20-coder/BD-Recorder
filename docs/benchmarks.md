# BD Recorder – measurements

All numbers are measured on the target PC (i5-4570, HD Graphics 4600, Windows 10 21H2, 1366×768 @ 60 Hz).
Nothing here is estimated. Tools: `build\bdrec-cli.exe` (engine + CPU meter) and `build\mp4_verify.exe` (file check).

## M1 – video engine, desktop only (no game running)

Desktop Duplication → ID3D11VideoProcessor (NV12, GPU) → Intel Quick Sync H.264 (D3D11 textures, no readback) → MP4.

| Test | Output | Frames | FPS in file | Timestamp gaps | Dropped | Keyframes | Bitrate | BD Recorder CPU (whole CPU, Task Manager style) |
|---|---|---|---|---|---|---|---|---|
| Auto preset (= Low here), 15 s, video playing on screen | 1280×720 @ 60, VBR 7.5 Mbps | 903 | 60.00 | 0 | 0 | every 120 frames (2 s) | 6.39 Mbps | **0.18 %** |
| Custom native CQP 23, 10 s, mostly still desktop | 1366×768 @ 60 | 601 | 60.00 | 0 | 0 | every 120 frames | 0.69 Mbps | **1.56 %** (10 s run, includes start-up) |

- Max encoder input queue: 5 (of 16) at 720p, 3 at native. No frame was dropped.
- Repeated frames are expected: when the screen does not change, the last image is sent again with a new timestamp (constant 60 FPS file).
- A frame from each file was decoded and checked by eye: correct colours (BT.709 limited range), correct scaling, sharp text at native size.

## Still to measure (needs the game)

- BlueStacks + Free Fire: 5 min without recording vs 5 min recording – average FPS, 1 % lows, BD Recorder CPU %.
- GPU cost: the HD 4600 renders the game and also runs capture, scaling and the encoder, so some FPS loss is expected. It will be reported as measured.
- Average FPS / 1 % lows need a frame-time logger (e.g. Intel PresentMon); until one is approved, only BlueStacks' own FPS counter can be read.
