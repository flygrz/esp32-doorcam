# Third-Party Notices

The MIT license in `LICENSE` covers original project code in this repository.
Third-party libraries and frameworks keep their own licenses and are not
relicensed by this project.

Direct development/runtime dependencies:

| Dependency | Version used | License | Source |
| --- | --- | --- | --- |
| Arduino-ESP32 | 3.2.0 | LGPL-2.1-or-later / project notices apply | https://github.com/espressif/arduino-esp32 |
| ESP-IDF components | included by Arduino-ESP32 | Apache-2.0 and component-specific licenses | https://github.com/espressif/esp-idf |
| LovyanGFX | 1.2.7 | FreeBSD/BSD-style; package includes additional source notices | https://github.com/lovyan03/LovyanGFX |
| Adafruit AW9523 | 1.0.5 | BSD-3-Clause | https://github.com/adafruit/Adafruit_AW9523 |
| Adafruit BusIO | 1.17.1 | MIT | https://github.com/adafruit/Adafruit_BusIO |

The board pin map and hardware behavior were informed by Elecrow's public
product documentation and examples. That upstream material has no repository
root license file. This project does not vendor Elecrow's full source tree; the
Elecrow references are used for hardware facts and remain subject to their
respective rights.

When distributing firmware binaries, retain the notices required by linked
libraries and framework components. Consult the licenses shipped with the
resolved PlatformIO dependencies for the complete terms.
