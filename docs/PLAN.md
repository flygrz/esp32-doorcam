# ESP32 Doorcam Implementation Plan

## Implemented baseline

- [x] Elecrow AW9523 board power and backlight
- [x] ST7789 preview and CST816S corrected touch toggle
- [x] Initially-off display and 30-second inactivity policy
- [x] GC2145 RGB565 capture with motion analysis
- [x] MJPEG AVI writing to SD
- [x] Optional 16 kHz mono WAV sidecar
- [x] Configurable ESP-to-Pi TCP upload client
- [x] Minimal authenticated Pi receiver

Remaining work includes sustained recording qualification, automatic retries
and queue recovery, Pi-side FFmpeg remuxing, runtime configuration, and the
OV2640 profile.

## Goal

Build a dependable unattended door camera without an ESP-hosted web server.
The first hardware target is the Elecrow GC2145 board. Support for OV2640 is a
compile-time and configuration boundary, not a one-off branch.

## Architecture decisions

### Firmware

The ESP32 firmware owns:

- camera capture;
- motion analysis;
- touch and display state;
- event recording to SD;
- a persistent upload queue;
- Wi-Fi recovery and transfer to a Raspberry Pi receiver.

The Raspberry Pi companion owns:

- receiving finalized event files;
- integrity validation and idempotent upload handling;
- optional AVI/WAV remux to MP4 with FFmpeg;
- moving finalized files to the Samba share atomically.

This is preferable to direct SMB on the ESP32 because SMB client libraries for
this platform are immature, memory-heavy, and difficult to retry safely. The
ESP32 sends files; it does not expose an HTTP, file, or streaming server.

### Recording format

Record video as MJPEG AVI:

- each camera frame is already JPEG;
- files can be appended with bounded RAM;
- partial files are understandable and recoverable;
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
- configurable detection region to ignore roads or moving foliage;
- hysteresis so small light changes do not continuously retrigger.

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
  -> 30 s no motion -> POSTROLL
POSTROLL
  -> write final JPEGs
  -> finalize recording -> QUEUED
QUEUED
  -> upload accepted -> ARMED
  -> network error -> retry with backoff; remain ARMED for new events
```

Display policy:

- AUTO_OFF: touch toggles the display on; a new qualifying motion event also
  turns it on.
- AUTO_ON: motion or manual-on keeps it on; it turns off after 30 seconds
  without qualifying motion.
- MANUAL_OFF: a touch turns it off immediately and suppresses automatic wake
  until that motion event ends.
- A fresh event after the suppression period may wake the display again.

Recording starts at the first accepted motion event. A pre-trigger ring buffer
of a few seconds is desirable but is introduced only after baseline SD
throughput is measured, because PSRAM and file I/O budgets are limited.

## Firmware task boundaries

Use separate FreeRTOS tasks with bounded queues:

1. Camera task: acquire JPEG frames and fan them out without frame-buffer
   reuse races.
2. Motion task: downsample and evaluate the current frame.
3. Display/touch task: decode or scale JPEG for preview and process touch.
4. Recorder task: append JPEG frames to the active AVI and optional PCM to WAV.
5. Coordinator task: own the event state machine and timers.
6. Upload task: transfer finalized files; never block camera acquisition.
7. Diagnostics task: serial logging, heap/PSRAM, SD failures, dropped frames.

Critical invariants:

- the same camera frame is not changed before all consumers finish;
- only the recorder task writes the active event;
- only finalized closed files enter the upload queue;
- reboot recovery moves incomplete files to a recoverable directory and never
  retransmits a partial file as complete;
- Wi-Fi and upload stalls cannot stop capture or SD recording.

## Phased implementation

### Phase 1: Board bring-up

- Pin the Arduino core at 3.2.0 as required by Elecrow.
- Verify PSRAM, flash, serial, reset, and power.
- Bring up the AW9523 I/O expander.
- Bring up the TFT and touch controller with a static test screen.
- Verify backlight off/on and fill-light control.
- Initialize and stress-test the SD interface with sustained writes.
- Initialize GC2145 at a display-friendly frame size.
- Add a hardware self-test command over serial.

Acceptance: 30-minute soak with live preview, touch, and stable SD writes; no
watchdog resets, heap leaks, or camera errors.

### Phase 2: Capture and display

- Use JPEG camera output and a JPEG decoder for preview.
- Add camera model abstraction with `GC2145` and future `OV2640` profiles.
- Crop/scale for the board's 240 x 320/320 x 240 effective panel orientation.
- Add frame counters and dropped-frame diagnostics.

Acceptance: stable preview, repeatable cold boot, correct orientation, and
clean transition to display off/on.

### Phase 3: Motion and display state

- Add background subtraction, ROI, debounce, and sensitivity configuration.
- Implement the 30-second inactivity timer.
- Add manual touch toggle and motion-event suppression.
- Test daylight, darkness, auto-exposure changes, moving shadows, and display
  wake behavior.

Acceptance: a controlled approach triggers once; no-motion inactivity shuts
down the display; touch toggle is immediate and repeatable.

### Phase 4: SD recording

- Generate UTC/local-ish event filenames from boot time plus synchronized time.
- Add MJPEG AVI writer, per-frame index, and clean finalization.
- Add storage-space policy: low-space threshold, queue retention, and oldest
  completed-event deletion only after explicit policy configuration.
- Add write-error handling and incomplete-file recovery on reboot.

Acceptance: multi-minute clips play in VLC/FFmpeg, survive power loss with a
recoverable partial file, and do not starve the live preview.

### Phase 5: Optional audio

- Configure audio capture at build time from an `AUDIO_CAPTURE_ENABLED`
  setting.
- Capture mono 16-bit PCM WAV at 16 kHz as a first target.
- Keep microphone pin mapping and I²S peripheral isolated from display/camera.
- Write a sidecar WAV with the same event identifier.
- Profile the combined PSRAM/heap and SD load.

Acceptance: audio-enabled and audio-disabled builds both compile; audio can be
disabled without changing the event state machine.

### Phase 6: Pi receiver and Samba delivery

- Implement a small TCP receiver on the Pi, not a server on the ESP32.
- Authenticate with a long per-device shared token and limit it to the LAN.
- Transfer by chunk with event ID, relative filename, byte count, and SHA-256.
- Support resume/idempotency so retries do not create duplicate final events.
- Write into an incoming directory and rename atomically after validation.
- Remux with FFmpeg when needed, then move completed output to the Samba
  mount.
- Retain files on ESP SD until the receiver acknowledges the validated copy.

Acceptance: unplugging/replugging Wi-Fi or restarting either device does not
lose or duplicate a finalized recording; corrupted transfers are rejected.

### Phase 7: OV2640 profile and person detector

- Confirm connector compatibility, physical mounting, lens view, and
  electrical support.
- Add a distinct `OV2640` pin/sensor profile and JPEG settings.
- Repeat camera, motion, and recording qualification.
- Prototype a quantized person model only if measured performance remains
  within the latency and memory budgets.

Acceptance: switching camera type requires a documented configuration value,
not pin edits scattered through firmware.

### Phase 8: Reliability and deployment

- Provisioning procedure that never commits Wi-Fi/Samba/receiver secrets.
- Watchdog, brownout reason, storage health, and reboot telemetry in logs.
- Configurable log verbosity and event metadata.
- Factory reset and safe defaults.
- End-to-end power-loss and 24-hour tests.
- Troubleshooting guide and hardware bill of materials.

## Configuration contract

Build-time configuration belongs in `firmware/doorcam/app_config.h`, copied
from `app_config.h.example`. Runtime secrets can be injected through
`secrets.ini` build flags during development, but the final deployment should
migrate mutable values to a serial provisioning command and NVS.

Expected settings:

- board and camera model;
- frame size and JPEG quality;
- motion sensitivity, ROI, cooldown, and inactivity timeout;
- display brightness and 30-second timeout;
- audio enabled/disabled;
- SD capacity policy;
- Pi receiver host, port, device token, timeout, and retry policy;
- maximum event duration and optional pre/post-roll durations.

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
| SD CS | Controlled by board/expander; verify before implementation |
| Microphone CLK/DOUT | 1 / 2 |
| Speaker BCLK/LRC/DOUT | 5 / 4 / 3 |

## Library strategy

PlatformIO is the reproducible VS Code Arduino environment. Pin all direct
dependencies rather than relying on global Arduino libraries. Elecrow-specific
AW9523, camera, display, SD, and audio drivers must be copied from their
documented upstream source only after checking their license and compatibility
with Arduino core 3.2.0.

Avoid importing the full factory application or its cloud features. Import only
the hardware drivers needed by this local-only project.

## Risks and mitigations

| Risk | Mitigation |
| --- | --- |
| Display uses full-duplex camera SPI/GPIO resources | Freeze and profile the Elecrow display path before combining it with capture |
| Camera JPEG frames overwhelm PSRAM or SD | Bounded frame queue, cap event length, tune JPEG quality, measure sustained throughput |
| Automatic exposure looks like motion | Adaptive background, ignore low changed-pixel ratios, qualify several frames |
| Upload consumes CPU/network memory needed by camera | Separate task, low priority, small chunks, pause/resume transfer |
| Direct SMB is unreliable on ESP32 | Use the Pi receiver and Samba locally on the Pi |
| Audio causes timing or I²S conflicts | Sidecar WAV, optional build switch, dedicated timing task |
| Power loss leaves invalid files | Finalize with checksum, quarantine incomplete events, receiver atomic rename |
| GC2145 and OV2640 differ in image behavior | Isolated sensor profiles and per-camera calibration |

## Milestone deliverables

1. Buildable Arduino/VS Code workspace with pinned dependencies.
2. Hardware smoke-test firmware.
3. Stable live preview and motion-driven display.
4. Playable SD recordings and robust file lifecycle.
5. Optional synchronized audio after Pi remux.
6. Pi receiver uploading to Samba share.
7. OV2640 configuration profile.
8. Optional person-classification model behind a feature flag.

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

