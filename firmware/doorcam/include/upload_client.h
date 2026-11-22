#pragma once

#include <stdint.h>

void startUploadClient(bool *isRecording, bool enabled, const char *ssid,
                       const char *password, const char *host, uint16_t port,
                       const char *id, const char *token);
