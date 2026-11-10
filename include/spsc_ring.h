#ifndef LIT5V_SPSC_RING_H
#define LIT5V_SPSC_RING_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "hardware/sync.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Lockless Single-Producer Single-Consumer (SPSC) Ring Buffer
 *
 * Thread-safe between two independent CPU cores without mutexes or spinlocks.
 * Capacity MUST be a power of two for fast bitwise modulo wrapping.
 */
typedef struct {
    uint8_t *buffer;
    uint32_t capacity;     // Must be power of 2
    uint32_t mask;         // capacity - 1
    volatile uint32_t head; // Producer writes, consumer reads
    volatile uint32_t tail; // Consumer writes, producer reads
} spsc_ring_t;

/**
 * @brief Initialize an SPSC ring buffer.
 *
 * @param ring Pointer to ring buffer structure.
 * @param storage Pre-allocated backing buffer.
 * @param capacity Size of backing buffer in bytes (must be a power of 2).
 * @return true if initialized, false if capacity is not a power of 2.
 */
bool spsc_ring_init(spsc_ring_t *ring, uint8_t *storage, uint32_t capacity);

/**
 * @brief Get number of bytes currently available to read.
 */
static inline uint32_t spsc_ring_available(const spsc_ring_t *ring)
{
    uint32_t head = ring->head;
    uint32_t tail = ring->tail;
    return head - tail;
}

/**
 * @brief Get number of bytes of free space available to write.
 */
static inline uint32_t spsc_ring_space(const spsc_ring_t *ring)
{
    return ring->capacity - spsc_ring_available(ring);
}

/**
 * @brief Write bytes into the ring buffer (Producer only).
 *
 * @param ring Ring buffer pointer.
 * @param data Source buffer.
 * @param len Number of bytes to write.
 * @return Number of bytes actually written (may be less than len if full).
 */
uint32_t spsc_ring_write(spsc_ring_t *ring, const uint8_t *data, uint32_t len);

/**
 * @brief Read bytes from the ring buffer (Consumer only).
 *
 * @param ring Ring buffer pointer.
 * @param data Destination buffer.
 * @param max_len Maximum bytes to read.
 * @return Number of bytes actually read.
 */
uint32_t spsc_ring_read(spsc_ring_t *ring, uint8_t *data, uint32_t max_len);

/**
 * @brief Write a single byte into the ring buffer (Producer only).
 */
static inline bool spsc_ring_write_byte(spsc_ring_t *ring, uint8_t byte)
{
    uint32_t head = ring->head;
    uint32_t tail = ring->tail;

    if ((head - tail) >= ring->capacity) {
        return false; // Full
    }

    ring->buffer[head & ring->mask] = byte;
    __dmb();
    ring->head = head + 1;
    return true;
}

/**
 * @brief Read a single byte from the ring buffer (Consumer only).
 */
static inline bool spsc_ring_read_byte(spsc_ring_t *ring, uint8_t *byte_out)
{
    uint32_t head = ring->head;
    uint32_t tail = ring->tail;

    if (head == tail) {
        return false; // Empty
    }

    *byte_out = ring->buffer[tail & ring->mask];
    __dmb();
    ring->tail = tail + 1;
    return true;
}

#ifdef __cplusplus
}
#endif

#endif // LIT5V_SPSC_RING_H
