#pragma once

#include <stdint.h>

void startRemoteDiagnostics(bool *recordingActive, bool *enabled, bool available,
                            const char *host, uint16_t port,
                            const char *device, const char *token);
void remoteDiagnostic(const char *level, const char *message);
