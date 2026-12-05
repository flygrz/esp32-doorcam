# ESP32 Doorcam Implementation Plan

## Implemented baseline

- [x] Elecrow AW9523 board power and backlight
- [x] ST7789 preview and CST816S corrected touch toggle
- [x] Initially-off display and configurable inactivity timeout
- [x] GC2145 native UXGA (1600 x 1200) RGB565 capture
- [x] Motion detection with SD-configurable sensitivity, debounce, and global
  lighting rejection
- [x] Aspect-preserving preview in SD-selectable `crop` or `fit` mode
- [x] MJPEG AVI writing, finalization, and `idx1` index
- [x] Optional 16 kHz mono WAV sidecar implementation
- [x] ESP-to-Pi TCP upload-client implementation
- [x] Minimal token-protected Pi receiver with atomic output rename

These are implementation milestones, not completed acceptance tests.
Hardware startup, touch, live preview, motion wake, SD mount, AVI finalization,
and SD configuration migration have been exercised. Audio-enabled builds,
Wi-Fi upload, long-duration stability, power-loss recovery, and Pi/SMB
integration still require end-to-end qualification.

## Goal

Build a dependable unattended door camera without an ESP-hosted web server.
The first hardware target is the Elecrow GC2145 board. Both GC2145 and OV2640
use the same DVP pin map and UXGA RGB565 pipeline. The installed module is
selected and verified at runtime through `camera_model=auto|gc2145|ov2640`.

## Architecture decisions

### Firmware

The ESP32 firmware owns:

- camera capture in RGB565;
- motion analysis;
- touch and display state;
- event recording to SD;
- an SD-backed upload candidate scan and retry scheduler;
- Wi-Fi recovery and transfer to a Raspberry Pi receiver.

The Raspberry Pi companion owns:

- receiving finalized event files;
- token validation, byte-count validation, and atomic rename;
- optional AVI/WAV remux to MP4 with FFmpeg;
- moving finalized files to the Samba share atomically.

This is preferable to direct SMB on the ESP32 because SMB client libraries for
this platform are immature, memory-heavy, and difficult to retry safely. The
ESP32 sends files; it does not expose an HTTP, file, or streaming server.

### Recording format

Record video as MJPEG AVI:

- GC2145 frames are RGB565 and are converted to JPEG before each write;
- files are appended with bounded RAM;
- interrupted files are currently incomplete and require manual recovery;
- the format does not require on-device H.264 encoding.

If audio is enabled, capture PCM to a separate WAV sidecar during the same
event. The Pi remuxes AVI plus WAV into one MP4. If audio is disabled, it still
transcodes or copies the MJPEG as appropriate. Keeping video and audio separate
on the ESP avoids real-time muxing complexity and leaves the SD write path
deterministic.

### Motion and person detection

The initial trigger is frame-difference motion detection on downsampled
grayscale frames, with:

- an adaptive background model;
- configurable sensitivity;
- a dead-band and minimum changed-pixel count;
- a short debounce interval;
- [implemented] SD-configurable pixel difference sensitivity;
- [implemented] three-frame debounce and adaptive background;
- [implemented] rejection of same-direction global brightness changes.

ROI, explicit hysteresis thresholds, and person filtering are not implemented.

This detects motion reliably but does not prove that the motion is a person.
After the camera/display/storage baseline works, add an optional on-device
person classifier if ESP-DL/TinyML profiling shows adequate accuracy and frame
rate. Keep motion detection as the guaranteed fallback. The classifier is a
positive filter, not a dependency for the event state machine.

## Event state machine

```text
ARMED
  -> motion -> ACTIVE
ACTIVE
  -> motion -> reset inactivity timer
  -> configurable no-motion timeout -> FINALIZE
FINALIZE
  -> close AVI/WAV -> QUEUED
QUEUED
  -> upload accepted -> ARMED
  -> network error -> retry with backoff; remain ARMED for new events
```

Display policy:

- AUTO_OFF: touch toggles the display on; a new qualifying motion event also
  turns it on.
- AUTO_ON: motion or manual-on keeps it on; it turns off after the configured
  inactivity timeout without qualifying motion.
- MANUAL_OFF: a touch turns it off immediately and suppresses automatic wake
  at the current score. A sufficiently larger subsequent score may wake it.
- A fresh, stronger motion score after a manual-off action may wake the display
  again.

Recording starts after the accepted motion debounce. There is no post-roll
state, pre-trigger ring buffer, or post-trigger frame grace period yet.

## Firmware task boundaries

The planned task separation has only been implemented for upload. Camera,
motion, display, recording, and coordination currently execute sequentially in
the Arduino loop. This reduces race complexity but blocks on JPEG encoding, SD
writing, and preview rendering and must be profiled before production use.

1. Camera task: acquire RGB565 frames and convert only the recording path to
   JPEG.
2. Motion task: downsample and evaluate the current frame.
3. Display/touch task: scale RGB565 directly for preview and process touch.
4. Recorder task: append JPEG frames to the active AVI and optional PCM to WAV.
5. Coordinator task: own the event state machine and timers.
6. Upload task: transfer finalized files; never block camera acquisition.
7. Diagnostics task: serial logging, heap/PSRAM, SD failures, dropped frames.

Critical invariants:

- the same camera frame is not changed before all consumers finish;
- only the recorder task writes the active event;
- [implemented] upload scans `.avi` and `.wav` files; [deviation] a manifest
  does not yet distinguish finalized files from interrupted events;
- reboot recovery moving incomplete files to quarantine and preventing partial
  retransmission is not implemented;
- upload runs in a separate task, but Wi-Fi/SD concurrency still requires
  long-duration testing.

## Phased implementation

### Phase 1: Board bring-up

- [x] Pin Arduino core 3.2.0 as required by Elecrow.
- [x] Verify embedded 8 MB PSRAM, 16 MB flash, serial, reset, and power.
- [x] Bring up the AW9523 I/O expander.
- [x] Bring up TFT/touch and correct mirrored touch X coordinates.
- [x] Verify backlight off/on.
- [ ] Verify fill-light control.
- [partial] Mount SD and create/read/write files; sustained-write test pending.
- [x] Initialize GC2145 and verify actual native UXGA dimensions.
- [ ] Add a hardware self-test command over serial.

Phase status: **partial / development milestone reached**. A 30-minute soak,
fill-light check, sustained SD throughput test, and heap/leak qualification
remain.

### Phase 2: Capture and display

- - [deviation] Use RGB565 output and direct nearest-neighbor scaling.
- [x] Runtime camera model selection and PID verification for GC2145/OV2640.
- [x] Aspect-preserving SD-selectable `crop` and `fit` preview modes.
- [partial] One-time frame dimensions are logged; dropped-frame counters remain.

Phase status: **partial**. GC2145 preview, repeated cold boot, orientation, and
manual display transitions work in bench testing. OV2640 hardware validation
and long-run frame-rate/dropped-frame measurements remain outstanding.

### Phase 3: Motion and display state

- [x] Adaptive background subtraction, three-frame debounce, and
  SD-configurable sensitivity.
- [x] Global-light rejection with SD-configurable coverage percentage.
- [ ] Configurable ROI.
- [x] Configurable inactivity timeout (default 30 seconds).
- [x] Manual touch toggle; a stronger score can wake after manual off.
- [partial] Bench-tested motion wake and light rejection; formal daylight,
  darkness, shadow, and false-positive matrices remain.

Phase status: **partial / functional baseline**. Core behavior works;
acceptance testing across lighting and approach scenarios remains.

### Phase 4: SD recording

- [deviation] Sequential `event-N.avi` names are allocated by scanning existing
  files; no synchronized wall-clock time or NVS counter yet.
- [x] MJPEG AVI writer with valid timing, RIFF sizes, and `idx1`.
- [x] UXGA JPEG conversion from native RGB565 frames.
- [partial] Finalization on inactivity and short playback checks.
- [ ] Storage-space policy and configurable retention/deletion.
- [ ] Incomplete-file quarantine/recovery and power-loss tests.
- [partial] Write errors are logged, but error paths do not yet abort/finalize
  deterministically.

Phase status: **partial**. New AVI files have been finalized and playback
tested. Multi-minute throughput, power-loss recovery, and preview-starvation
measurements remain.

### Phase 5: Optional audio

- [x] `DOORCAM_AUDIO_ENABLED` build-time option.
- [x] 16 kHz mono 16-bit PDM microphone and WAV sidecar implementation.
- [x] Matching event stem for AVI/WAV.
- [ ] Verify an audio-enabled flash and A/V synchronization.
- [ ] Profile combined PSRAM/heap and SD load.

Phase status: **implementation partial, unverified**. The default audio-disabled
firmware compiles; audio-enabled hardware/timing validation remains.

### Phase 6: Pi receiver and Samba delivery

- [x] Raspberry Pi TCP receiver; no ESP HTTP/web server.
- [x] Shared-token request header and per-file SHA-256 verification.
- [x] Event `.done` marker prevents processing before all files arrive.
- [x] ESP retries failures and queues only marker-complete events.
- [x] Receiver stages temporary files and atomically renames output.
- [x] FFmpeg remuxes AVI plus optional WAV into MP4.
- [x] Pi mounts a configured SMB share and publishes to date folders
  (`YYYYMMDD`).
- [x] `cifs-utils`, boot mount, receiver token file, and systemd service are
  installed and enabled on the deployment Pi.
- [partial] ESP upload protocol, Pi checksum acceptance, FFmpeg conversion, and
  SMB publication were tested independently.
- [ ] Real ESP-generated event uploaded through every stage after inactivity.
- [ ] Resume/protocol idempotency, duplicate, corruption, restart, retention,
  and long-file acceptance tests.

Phase status: **deployment complete / end-to-end event qualification pending**.
The service is active and enabled, the CIFS share is writable, and a synthetic
AVI was converted and published successfully. Continuous motion prevented a
real ESP event from reaching finalization during deployment validation.

### Phase 7: OV2640 profile and person detector

Phase status: **OV2640 profile implemented, hardware validation pending;
person detector not started**.

- Confirm connector compatibility, physical mounting, lens view, and
  electrical support.
- [x] Add a runtime-selectable `OV2640` profile with detected PID verification.
- Repeat camera, motion, and recording qualification.
- Prototype a quantized person model only if measured performance remains
  within the latency and memory budgets.

Acceptance: switching camera type requires a documented configuration value,
not pin edits scattered through firmware.

### Phase 8: Reliability and deployment

Phase status: **partial; OTA foundation implemented**.

- [x] Pull OTA updater using the existing A/B 6.25 MB app slots.
- [x] Pi-hosted authenticated firmware manifest/binary service.
- [x] Version, byte-size, and SHA-256 validation before slot activation.
- [x] Updates deferred while recording is active.
- [x] Startup validation and rollback cancellation for a pending OTA image.
- [x] Green onboard RGB LED animation during OTA download and write.
- [x] Remote diagnostics control polling with persisted SD enable/disable.
- [x] Authenticated periodic diagnostic log upload to the Pi.
- [ ] Remote diagnostics end-to-end validation across reboot.
- [x] SD-local diagnostics log with 256 KiB rotation and offline snapshots.
- [x] Camera probe failure reporting and five-second re-probe recovery.
- [x] Orange onboard RGB blink while camera probing is failing.

Current diagnostics evidence: display remained off because the installed
camera repeatedly returned SCCB probe error `0x105`; Wi-Fi, SD, display
touch control, and the diagnostic pipeline were healthy. Reseat/replace the
OV2640 ribbon/module; the firmware will recover automatically once the sensor
starts answering.
- [ ] HTTPS/pinned certificate for transport authentication.
- [ ] End-to-end bad-image and rollback fault-injection tests.

Deployment evidence: the OTA-capable firmware uses about 1.22 MB, the Pi
serves an authenticated manifest and binary, valid credentials return HTTP 200,
unauthenticated access returns HTTP 401, and a release 0.1.1 package was
published. The initial USB bootstrap firmware was installed; a complete
manifest-driven slot switch still needs a clean idle boot for final observation.

- Provisioning procedure that never commits Wi-Fi/Samba/receiver secrets.
- Watchdog, brownout reason, storage health, and reboot telemetry in logs.
- Configurable log verbosity and event metadata.
- Factory reset and safe defaults.
- End-to-end power-loss and 24-hour tests.
- Troubleshooting guide and hardware bill of materials.

## Configuration contract

- Build-time secrets and feature switches belong in
  `firmware/doorcam/app_config.h`, copied from `app_config.h.example`.
- Runtime motion/display tuning belongs in `/doorcam/config.txt` on the SD card.
  Missing keys are appended during boot and invalid values fall back to
  compiled defaults.
- `secrets.ini` remains a placeholder; no build-time import is currently wired.

Build-time OTA settings:

- `DOORCAM_FIRMWARE_VERSION`;
- `DOORCAM_OTA_PORT`;
- `DOORCAM_OTA_CHECK_INTERVAL_MS`.
- `DOORCAM_REMOTE_LOG_INTERVAL_MS`;
- `DOORCAM_REMOTE_CONTROL_INTERVAL_MS`.

Implemented runtime settings:

- `motion_sensitivity`;
- `motion_timeout_ms`;
- `global_light_rejection_percent`;
- `display_mode` (`crop` or `fit`).
- `camera_model` (`auto`, `gc2145`, or `ov2640`).
- `camera_rotation` (`0` or `180`, applied to capture, preview, and recording).
- `display_rotation` (`0` or `180`, preview-only panel orientation).
- `remote_logging` (`0` or `1`).
- `sd_logging` (`0` or `1`).

Open configuration work includes ROI, frame size/quality, display brightness,
storage retention, event limits, and runtime Wi-Fi/receiver provisioning.

## Known hardware pins

These values come from Elecrow's V1.0 examples and must be verified against the
physical board revision during Phase 1:

| Function | Pins |
| --- | --- |
| Main I2C SDA/SCL | 16 / 15 |
| Camera XCLK | 39 |
| Camera SCCB SDA/SCL | 41 / 40 |
| Camera D0-D7 | 20, 18, 17, 19, 21, 47, 38, 46 |
| Camera VSYNC/HREF/PCLK | 42 / 45 / 48 |
| SD SCK/MISO/MOSI | 7 / 6 / 8 |
| SD CS | No GPIO CS; grounded/non-GPIO path confirmed by schematic/factory code |
| Microphone CLK/DOUT | 1 / 2 |
| Speaker BCLK/LRC/DOUT | 5 / 4 / 3 |

## Library strategy

PlatformIO is the reproducible VS Code Arduino environment. The project pins
Arduino core 3.2.0 through the matching pioarduino release and uses
registry-pinned LovyanGFX, Adafruit AW9523, and Adafruit BusIO. The small
Elecrow power/display configuration is implemented locally.

Avoid importing the full factory application or its cloud features. Import only
the hardware drivers needed by this local-only project.

## Risks and mitigations

| Risk | Mitigation |
| --- | --- |
| Display shares peripherals/resources with camera and SD | Keep preview synchronous; profile interaction under sustained native capture |
| Native RGB565 conversion overwhelms CPU/PSRAM/SD | Keep one camera buffer, cap event length, tune JPEG quality, measure sustained throughput |
| Automatic exposure looks like motion | Adaptive background, global-light rejection, minimum changed-pixel ratio, debounce |
| Upload consumes CPU/network memory needed by camera | Separate task, low priority, small chunks, pause/resume transfer |
| Direct SMB is unreliable on ESP32 | Use the Pi receiver and Samba locally on the Pi |
| Audio causes timing or I²S conflicts | Sidecar WAV, optional build switch, dedicated timing task |
| Power loss leaves invalid files | [open] Add finalized manifest, quarantine incomplete events, and receiver checksum |
| GC2145 and OV2640 differ in image behavior | Isolated sensor profiles and per-camera calibration |

## Milestone deliverables

1. [x] Buildable Arduino/VS Code workspace with pinned dependencies.
2. [x] Hardware smoke-test firmware.
3. [partial] Live preview and motion-driven display.
4. [partial] Playable SD recordings; robust file lifecycle remains open.
5. [partial] Audio implementation; synchronization/remux remains open.
6. [partial] ESP/Pi upload prototype; Samba delivery remains open.
7. [partial] Runtime-selectable OV2640 profile; hardware qualification pending.
8. [ ] Optional person-classification model behind a feature flag.

## Verification matrix

Document measured results for:

- boot time and camera initialization failure rate;
- live-preview and recording FPS;
- PSRAM peak usage and stack high-water marks;
- SD sustained write speed and dropped writes;
- false positives/negatives for approach scenarios;
- display-off-to-feed latency;
- touch debounce and accidental-touch behavior;
- recovery from 100 network disconnects and 10 power cuts;
- 24/48-hour operation;
- GC2145-to-OV2640 image regression.

Current measured evidence:

- [x] ESP32-S3 reports embedded PSRAM and 16 MB flash;
- [x] GC2145 PID and 1600 x 1200 RGB565 frame size verified;
- [x] SD mount and config creation/reload verified;
- [x] AVI finalization and frame-count/duration playback correction verified;
- [x] touch wake/toggle and color preview verified on hardware;
- [partial] motion wake/light rejection verified by bench behavior and logs;
- [ ] long-duration, FPS, memory, disconnect, and power-cut tests.

