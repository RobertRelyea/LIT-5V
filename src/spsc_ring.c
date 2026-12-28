#include "spsc_ring.h"
#include <string.h>

static inline bool is_power_of_two(uint32_t val)
{
    return (val != 0) && ((val & (val - 1)) == 0);
}

bool spsc_ring_init(spsc_ring_t *ring, uint8_t *storage, uint32_t capacity)
{
    if (!ring || !storage || !is_power_of_two(capacity)) {
        return false;
    }

    ring->buffer = storage;
    ring->capacity = capacity;
    ring->mask = capacity - 1;
    ring->head = 0;
    ring->tail = 0;
    __dmb();
    return true;
}

uint32_t spsc_ring_write(spsc_ring_t *ring, const uint8_t *data, uint32_t len)
{
    if (!ring || !data || len == 0) return 0;

    uint32_t head = ring->head;
    uint32_t tail = ring->tail;
    uint32_t available_space = ring->capacity - (head - tail);

    if (available_space == 0) return 0;

    uint32_t to_write = (len < available_space) ? len : available_space;
    uint32_t idx = head & ring->mask;
    uint32_t first_chunk = ring->capacity - idx;

    if (to_write <= first_chunk) {
        memcpy(&ring->buffer[idx], data, to_write);
    } else {
        memcpy(&ring->buffer[idx], data, first_chunk);
        memcpy(&ring->buffer[0], &data[first_chunk], to_write - first_chunk);
    }

    __dmb();
    ring->head = head + to_write;
    return to_write;
}

uint32_t spsc_ring_read(spsc_ring_t *ring, uint8_t *data, uint32_t max_len)
{
    if (!ring || !data || max_len == 0) return 0;

    uint32_t head = ring->head;
    uint32_t tail = ring->tail;
    uint32_t available_data = head - tail;

    if (available_data == 0) return 0;

    uint32_t to_read = (max_len < available_data) ? max_len : available_data;
    uint32_t idx = tail & ring->mask;
    uint32_t first_chunk = ring->capacity - idx;

    if (to_read <= first_chunk) {
        memcpy(data, &ring->buffer[idx], to_read);
    } else {
        memcpy(data, &ring->buffer[idx], first_chunk);
        memcpy(&data[first_chunk], &ring->buffer[0], to_read - first_chunk);
    }

    __dmb();
    ring->tail = tail + to_read;
    return to_read;
}
