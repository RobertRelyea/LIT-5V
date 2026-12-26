#ifndef OTA_UPDATER_H
#define OTA_UPDATER_H

#include <stdbool.h>

#define OTA_TCP_PORT 4242
#define LIT5V_FIRMWARE_VERSION "1.14"

/**
 * Confirm the currently running firmware image to the RP2350 bootrom
 * (clears Try-Before-You-Buy pending flag if set and logs active partition).
 * Safe no-op on non-OTA builds.
 */
void ota_confirm_boot_image(void);

/**
 * Enter blocking Over-The-Air (OTA) firmware update mode:
 *  1. Safely halts platter, tonearm transport, and cueing lift motors.
 *  2. Initializes the CYW43439 Wi-Fi radio and connects to WIFI_SSID.
 *  3. Queries the RP2350 bootrom for the inactive A/B target partition.
 *  4. Listens on TCP port 4242 for UF2 blocks from tools/ota_upload.py.
 *  5. Reboots into the newly written partition on completion, or shuts down
 *     Wi-Fi and returns false if aborted via the STOP button or on error.
 */
bool ota_run_server(void);

/**
 * Request entering OTA update server mode (can be called from any core).
 */
void ota_request_server(void);

/**
 * Check if OTA update mode has been requested.
 */
bool ota_is_requested(void);

#endif // OTA_UPDATER_H
