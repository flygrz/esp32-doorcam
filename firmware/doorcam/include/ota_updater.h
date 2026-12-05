#pragma once

#include <stdint.h>

void startOtaUpdater(bool *recordingActive, bool enabled, const char *ssid,
                     const char *password, const char *host, uint16_t port,
                     const char *token);
bool isOtaInProgress();
