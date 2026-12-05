#pragma once

#include <stdint.h>

void startRemoteDiagnostics(bool *recordingActive, bool *enabled, bool available,
                            bool *sdEnabled,
                            const char *host, uint16_t port,
                            const char *device, const char *token,
                            bool *displayActive, bool *cameraActive,
                            bool *sdActive, bool *motionReady,
                            uint16_t *motionScore,
                            uint32_t *lastCameraFrame);
void remoteDiagnostic(const char *level, const char *message);
