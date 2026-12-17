#pragma once
/* Firmware update into the inactive slot (docs/protocol.md, "OTA"). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define OTA_MAX_CHUNK 512u
#define OTA_RESPONSE_SIZE 24u

/* Handles one OTA request body and fills the response body. */
void ota_request(const uint8_t *body, size_t len, uint32_t now_ms, uint8_t response[OTA_RESPONSE_SIZE]);
/* Reboots shortly after a finished transfer; drops a transfer that stalled. */
void ota_poll(uint32_t now_ms);
bool ota_busy(void);
