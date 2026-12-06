# ESP32 Doorcam

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

Firmware and Raspberry Pi companion plan for the Elecrow ESP32-S3 AI camera
board. The camera acts as a local, headless door camera: motion wakes the
display, recordings are spooled to SD, and completed events are uploaded to a
Raspberry Pi for storage in a Samba share.

## Project status

The current firmware implements the first working doorcam milestone on the
Elecrow hardware:

- starts with the display backlight off;
- captures GC2145 frames at native UXGA resolution (1600×1200);
- detects motion and wakes the display;
- records motion-active video as MJPEG AVI on the SD card;
- turns the display off after 30 seconds without motion;
- supports manual display toggle by touch with corrected horizontal
  coordinates;
- can record optional 16 kHz mono PCM audio as a WAV sidecar;
- can upload finalized files to a Raspberry Pi TCP receiver.

Motion sensitivity is loaded from `/doorcam/config.txt` on the SD card. The
file is created automatically at first boot:

```ini
motion_sensitivity=70
motion_timeout_ms=30000
global_light_rejection_percent=70
display_mode=crop
camera_model=auto
camera_rotation=0
display_rotation=180
```

Higher values require a larger luminance change and therefore make detection
less sensitive. Valid values are `1` to `255`; reboot after editing the file.
`motion_timeout_ms` controls the no-motion delay before recording and display
stop. Valid values are `1000` to `300000` milliseconds.
`global_light_rejection_percent` ignores a same-direction brightness change
when at least this percentage of the frame changes together. Valid values are
`50` to `100`; lower values reject lighting changes more aggressively.
`display_mode` controls preview framing only: `crop` fills the portrait display
without distortion by center-cropping the sides, while `fit` shows the full
landscape image with black letterboxing.
`camera_model` selects the expected installed sensor: `auto`, `gc2145`, or
`ov2640`. Change it in the SD config, physically fit the matching module, and
reboot. An explicit model fails camera initialization clearly if the detected
sensor PID does not match.
`camera_rotation` accepts `0` or `180`; when enabled in the sensor, both live
display and recorded video are rotated. The current default is `0` for
stability with the OV2640.
`display_rotation` independently accepts `0` or `180` and only rotates the
preview buffer, leaving recorded-video orientation unchanged. Its default is
`180`. Existing configurations containing both values at 180 are migrated to
camera 180/display 0 to avoid double rotation.

The remaining camera-selection, remuxing, provisioning, and hardening work is
tracked in [the implementation plan](docs/PLAN.md).

## Target hardware

- Elecrow AI Camera Development Board, model SAD00006D
- ESP32-S3R8, 8 MB PSRAM, 16 MB flash
- GC2145 and OV2640 camera modules (runtime-selectable firmware)
- 1.83-inch 320 x 240 capacitive-touch TFT
- MicroSD slot, MEMS microphone, Wi-Fi 4

The manufacturer currently specifies ESP32 Arduino core 3.2.0 for this board.
Do not assume the camera connector or example pin map is compatible with every
other ESP32-S3 camera board.

To mount the module on a door's peephole following 3D printable parts can be used:

- https://makerworld.com/de/models/3753266-peephole-camera-case-for-mounting-on-door
- https://makerworld.com/de/models/3751885-peephole-replacement-with-camera-sensor-support

It is recommended to either connect a camera module with at least 75mm flex cable or use an extension.

## Requirements

1. Detect motion or an approaching person.
2. Enable the display and show a live camera feed while an event is active.
3. Turn the display off after 30 seconds without motion.
4. Allow a touch to toggle the display immediately.
5. Record motion-active footage to SD.
6. Transfer finalized footage to a network share without running a web server
   on the ESP32.
7. Make audio recording a configuration option.
8. Keep all credentials out of Git.

## Repository layout

```text
.
|-- docs/
|   `-- PLAN.md
|-- firmware/
|   `-- doorcam/
|       |-- main.cpp
|       |-- app_config.h.example
|       `-- include/
|-- .vscode/
|-- platformio.ini
`-- secrets.ini.example
```

## Development

The Arduino framework, board package, and libraries are managed by PlatformIO
inside VS Code. Install the recommended **PlatformIO IDE** extension, open this
folder, copy `secrets.ini.example` to `secrets.ini`, and then use one of the
PlatformIO tasks in VS Code:

- `PlatformIO: Build`
- `PlatformIO: Upload`
- `PlatformIO: Monitor`

`secrets.ini` and local `app_config.h` contain deployment-specific values and
are ignored by Git.

### USB flashing and recovery

Use PlatformIO's normal upload task for ordinary development:

```sh
pio run -e doorcam
pio run -e doorcam -t upload --upload-port COM8
pio device monitor --port COM8 --baud 115200
```

The port name is host-specific. Replace `COM8` with the port shown by
`pio device list` (for example, `COM7` on another Windows machine or a
`/dev/ttyUSB*` device on Linux).

An ESP32-S3 application flash is **not** a single flat image written at offset
`0x0`. PlatformIO normally writes the following four generated images in one
transaction:

| Offset | Image | Generated by the build |
| --- | --- | --- |
| `0x0000` | second-stage bootloader | `.pio/build/doorcam/bootloader.bin` |
| `0x8000` | partition table | `.pio/build/doorcam/partitions.bin` |
| `0xe000` | boot/application selector | Arduino `boot_app0.bin` |
| `0x10000` | doorcam application for `ota_0` | `.pio/build/doorcam/firmware.bin` |

Do not flash `.pio/build/doorcam/firmware.bin` at `0x0`. That file contains only
the application payload and must start in the application slot at `0x10000`.
Writing it at `0x0` overwrites the bootloader and produces repeated ROM
watchdog resets before normal serial application output appears.

The first flash must install the complete image layout. Subsequent OTA updates
write only the application image into the inactive A/B slot selected by the
partition table. The OTA endpoint therefore serves `firmware.bin` as an
application image, not as a complete USB factory flash.

If automatic entry into the serial bootloader fails, hold **BOOT**, tap
**RESET**, release **RESET**, wait one second, and then release **BOOT**. Use
the normal PlatformIO upload task after entering that state. For emergency
recovery, this is the equivalent explicit command for the pinned Arduino
installation on this repository:

```sh
python "$HOME/.platformio/packages/tool-esptoolpy/esptool.py" \
  --chip esp32s3 --port <serial-port> --baud 115200 --before no_reset \
  --after hard_reset write_flash --flash_mode dio --flash_freq 80m \
  --flash_size 16MB \
  0x0 .pio/build/doorcam/bootloader.bin \
  0x8000 .pio/build/doorcam/partitions.bin \
  0xe000 "$HOME/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin" \
  0x10000 .pio/build/doorcam/firmware.bin
```

On Windows, substitute the Python/esptool and package paths under
`%USERPROFILE%\.platformio` and the detected COM port. Keep the flash mode and
offsets unless `board_build.flash_mode`, `board_upload.flash_size`, or the
partition table are deliberately changed in `platformio.ini`; update this
table and the recovery command together. Treat a fully displayed
`Hash of data verified` result as mandatory. If the CH340 port disappears
during transfer, reconnect it, re-enter bootloader mode, and rerun the complete
four-image command rather than resuming an incomplete transfer.

## Optional audio and Pi upload

Copy `firmware/doorcam/app_config.h.example` to
`firmware/doorcam/app_config.h`. Audio and upload are disabled by default.

Set `DOORCAM_AUDIO_ENABLED` to `1` to write `event-N.wav` beside each AVI.
Set `DOORCAM_UPLOAD_ENABLED` to `1` and provide Wi-Fi, receiver host, and token
values to send finalized files to the Pi. The ESP32 is a client and does not
host a web server.

The deployment receiver listens on TCP port `23456`, verifies SHA-256, stages
complete events, remuxes with FFmpeg, and publishes directly under a configured
SMB share in daily folders (`YYYYMMDD`). Hostnames, addresses, share names,
credentials, and tokens are deployment-specific and must remain in ignored
local configuration.

The receiver command is:

```sh
python3 tools/receiver.py \
  --token-file /etc/esp32-doorcam/token \
  --staging /var/lib/esp32-doorcam/incoming \
  --smb-output /mnt/<share-mount>/<camera-directory>
```

`/mnt/nas-multimedia/raspicam` in the supplied examples is a
deployment-specific default. Change the local mount point and directory to
match the Samba share used by the deployment. Keep the
`receiver.py --smb-output`, systemd unit path, `RequiresMountsFor`,
`ReadWritePaths`, deployment script mount variable, and the matching `/etc/fstab`
entry consistent; these values are deployment configuration rather than
firmware requirements.

Use [tools/deploy-pi.sh](tools/deploy-pi.sh) for the idempotent Pi setup or
install [tools/receiver.service.example](tools/receiver.service.example)
manually. Credentials belong only in `/etc/esp32-doorcam/token` and
`/etc/esp32-doorcam/cifs.creds`, never in Git.

## OTA firmware updates

The 16 MB partition table already provides two 6.25 MB application slots. The
current firmware is roughly 1.29 MB, leaving more than 5 MB headroom per slot.
The ESP remains client-only; the configured Raspberry Pi serves firmware on
port `23500`.

Build and package an OTA release:

```sh
pio run -e doorcam
python3 tools/prepare_ota.py .pio/build/doorcam/firmware.bin 0.2.0 \
  --output /tmp/doorcam-ota
```

Copy `manifest.txt` and `firmware.bin` into the Pi directory configured for
`--firmware-dir` (currently `/var/lib/esp32-doorcam/firmware`).

OTA timing:

1. The OTA task starts during boot.
2. It waits until Wi-Fi is connected and no recording is active.
3. About one second after those conditions are first met, it requests the
   manifest. Thus a reset triggers an immediate check as soon as networking is
   ready; it does not request before Wi-Fi.
4. After that check, the next periodic check is scheduled for six hours later.
5. If a check is due while recording, it is deferred until recording has
   stopped.
6. Once a download has begun, the transfer is allowed to finish; it is not
   cancelled by a motion event that starts afterward.

The manifest is authoritative: if its version differs from the version built
into the ESP, the ESP downloads that image. Keep version values deliberately
ordered and do not publish an older image unless a rollback is intended.

The ESP uses the same private bearer token as event uploads, verifies the
configured byte size and SHA-256, writes to the inactive app slot, and restarts.

The first OTA-capable image must be installed once over USB. Subsequent images
use OTA. Failed writes are aborted; the ESP marks a newly booted image valid
after startup and the A/B layout provides rollback recovery. OTA currently uses
authenticated plain HTTP on the trusted LAN. Use HTTPS with a pinned CA/server
certificate before exposing the update path beyond that network.

Emergency SD fallback: after fallback-capable firmware has been installed, place
a raw `firmware.bin` in the SD card root and reboot. The ESP applies it before
network OTA, then renames it to `/firmware.applied.bin`. This does not work on
older firmware that predates the fallback support.

During an OTA download, the onboard RGB LED blinks green. It switches off on
failure and remains solid green briefly immediately before the successful
restart.

## Remote diagnostics

Remote logging is disabled by default and persisted in `/doorcam/config.txt`:

```ini
remote_logging=0
sd_logging=1
```

To toggle it remotely, write
`/var/lib/esp32-doorcam/remote-diagnostics/control/doorcam-01.txt` on the Pi:

```ini
remote_logging=1
```

The ESP polls the control file every 30 seconds and persists a changed value to
the SD card. While enabled, it uploads periodic boot/Wi-Fi/heap/PSRAM snapshots
and diagnostic events to:

```text
/var/lib/esp32-doorcam/remote-diagnostics/logs/doorcam-01.log
```

Set the control value back to `0` to disable it remotely. Logging pauses during
active recording to avoid competing with camera and SD writes.

`sd_logging=1` writes local diagnostics every 30 seconds to
`/doorcam/diagnostics.log`, rotating the previous file to
`/doorcam/diagnostics.log.old` after 256 KiB. This works without Wi-Fi.
Camera initialization failures are included, and the firmware retries camera
initialization every five seconds so a reseated/fixed module can recover without
power cycling. While the camera probe is failing, the onboard RGB LED blinks
orange every 500 ms and turns off after recovery.

## Safety and privacy

This is an entrance-monitoring device. Restrict access to the camera, Pi
receiver, Samba share, and stored recordings. Audio capture can have stricter
privacy or legal requirements than video capture; keep it disabled unless it
is intentional and permitted in the installation location.

## AI assistance and review

Parts of this project's implementation, documentation, and test scaffolding
were developed with substantial assistance from GitHub Copilot SDK in VS Code.
AI-generated or AI-assisted code can be incorrect, incomplete, or unsuitable
for a particular deployment. Changes require human review and hardware testing;
the repository's tests, OTA validation, and device logs are evidence of those
checks, not a guarantee of safety or fitness for production use.

Anyone reusing, modifying, or deploying this project is responsible for
reviewing the code, validating the hardware and release process, securing the
deployment, and complying with privacy, recording, wireless, surveillance,
and other applicable laws.

## License

Original project code is available under the [MIT License](LICENSE). See
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for dependency and upstream
license information. The MIT grant does not relicense third-party components or
hardware documentation.

## Hardware references

- [Elecrow product wiki](https://www.elecrow.com/wiki/AI-Camera-Development-Board-Vision-Sensor-Board-Powered-By-ESP32.html)
- [Elecrow hardware and factory examples](https://github.com/Elecrow-RD/AI_Camera_Development_Board_Vision_Sensor_Board_Powered_By_ESP32)

