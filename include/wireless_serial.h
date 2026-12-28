#ifndef LIT5V_WIRELESS_SERIAL_H
#define LIT5V_WIRELESS_SERIAL_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WIRELESS_SERIAL_PORT 4243

#if defined(LIT5V_ENABLE_OTA) && !PICO_RP2040

/**
 * @brief Initialize lockless SPSC ring buffers before launching Core 1.
 *
 * Must be called on Core 0 before multicore_launch_core1() so Core 1 can
 * safely queue log messages immediately upon startup without racing.
 */
void wireless_serial_init_rings(void);

/**
 * @brief Initialize wireless serial bridge on Core 0.
 *
 * Initializes CYW43 Wi-Fi on Core 0 (required by Pico SDK), connects to Wi-Fi,
 * and starts the port 4243 raw lwIP TCP server.
 *
 * @return true on success, false if initialization failed.
 */
bool wireless_serial_init(void);

/**
 * @brief Service Wi-Fi events and I/O bridging on Core 0.
 *
 * Polls cyw43_arch, drains tx_ring to USB CDC and TCP, and drains
 * USB CDC into rx_ring for Core 1.
 */
void wireless_serial_poll(void);

/**
 * @brief Write bytes from Core 0 to the wireless serial client (non-blocking).
 *
 * Pushes data into the SPSC telemetry ring buffer. If the buffer is full,
 * excess bytes are dropped; Core 0 never blocks.
 *
 * @param buf Data buffer to write.
 * @param len Number of bytes to write.
 * @return Number of bytes actually queued.
 */
size_t wireless_serial_write(const char *buf, size_t len);

/**
 * @brief Write a null-terminated string to the wireless serial client (non-blocking).
 */
size_t wireless_serial_write_str(const char *str);

/**
 * @brief Formatted print to wireless serial client + USB CDC (non-blocking).
 */
int wireless_serial_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));

/**
 * @brief Read bytes received from the wireless serial client (Core 0 non-blocking).
 *
 * Drains bytes from the SPSC CLI Rx ring buffer populated by Core 1.
 *
 * @param buf Destination buffer.
 * @param max_len Maximum bytes to read.
 * @return Number of bytes actually read.
 */
size_t wireless_serial_read(char *buf, size_t max_len);

/**
 * @brief Read a single character from wireless serial (non-blocking).
 *
 * @return Character value (0-255), or PICO_ERROR_TIMEOUT if empty.
 */
int wireless_serial_getchar(void);

/**
 * @brief Returns true if an active TCP client is connected to port 4243.
 */
bool wireless_serial_is_connected(void);

/**
 * @brief Returns true if Core 1 is connected to Wi-Fi.
 */
bool wireless_serial_is_wifi_connected(void);

/**
 * @brief Get the local IP address string (e.g. "192.168.1.24").
 */
const char *wireless_serial_get_ip(void);

/**
 * @brief Gracefully stop Core 1 and deinitialize wireless serial.
 */
void wireless_serial_stop(void);

#else // Stubs for non-wireless builds (RP2040, Pico 2 without Wi-Fi)

static inline void wireless_serial_init_rings(void) {}
static inline bool wireless_serial_init(void) { return false; }
static inline void wireless_serial_stop(void) {}
static inline size_t wireless_serial_write(const char *buf, size_t len) { (void)buf; (void)len; return 0; }
static inline size_t wireless_serial_write_str(const char *str) { (void)str; return 0; }
#define wireless_serial_printf(...) printf(__VA_ARGS__)
static inline size_t wireless_serial_read(char *buf, size_t max_len) { (void)buf; (void)max_len; return 0; }
static inline int wireless_serial_getchar(void) { return -1; }
static inline bool wireless_serial_is_connected(void) { return false; }
static inline bool wireless_serial_is_wifi_connected(void) { return false; }
static inline const char *wireless_serial_get_ip(void) { return "0.0.0.0"; }

#endif // LIT5V_ENABLE_OTA && !PICO_RP2040

#ifdef __cplusplus
}
#endif

#endif // LIT5V_WIRELESS_SERIAL_H
