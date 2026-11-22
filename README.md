# ESP32 Doorcam

Firmware and Raspberry Pi companion plan for the Elecrow ESP32-S3 AI camera
board. The camera acts as a local, headless door camera: motion wakes the
display, recordings are spooled to SD, and completed events are uploaded to a
Raspberry Pi for storage in a Samba share.

## Project status

Hardware bring-up is in progress. The current firmware is an Elecrow-specific
display/touch smoke test: it powers the board through the AW9523, initializes
the ST7789 display and CST816S touch controller, and draws a visible test
screen. Camera, recording, motion, and transfer features are implemented
incrementally as described in [the implementation plan](docs/PLAN.md).

## Target hardware

- Elecrow AI Camera Development Board, model SAD00006D
- ESP32-S3R8, 8 MB PSRAM, 16 MB flash
- 2 MP GC2145 camera, initially
- OV2640 replacement camera, later
- 1.83-inch 320 x 240 capacitive-touch TFT
- MicroSD slot, MEMS microphone, Wi-Fi 4

The manufacturer currently specifies ESP32 Arduino core 3.2.0 for this board.
Do not assume the camera connector or example pin map is compatible with every
other ESP32-S3 camera board.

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
|       |-- doorcam.ino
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

## Safety and privacy

This is an entrance-monitoring device. Restrict access to the camera, Pi
receiver, Samba share, and stored recordings. Audio capture can have stricter
privacy or legal requirements than video capture; keep it disabled unless it
is intentional and permitted in the installation location.

## Hardware references

- [Elecrow product wiki](https://www.elecrow.com/wiki/AI-Camera-Development-Board-Vision-Sensor-Board-Powered-By-ESP32.html)
- [Elecrow hardware and factory examples](https://github.com/Elecrow-RD/AI_Camera_Development_Board_Vision_Sensor_Board_Powered_By_ESP32)

