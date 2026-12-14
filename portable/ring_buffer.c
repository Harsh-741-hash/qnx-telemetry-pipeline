#include "ring_buffer.h"

#include <limits.h>
#include <string.h>

int ring_buf_init(ring_buf_t *rb, void *storage, size_t capacity, size_t elem_size)
{
    if (rb == NULL || storage == NULL || capacity == 0U || elem_size == 0U) {
        return -1;
    }
    if (capacity > (SIZE_MAX / elem_size)) {
        return -1;
    }

    rb->storage      = (uint8_t *)storage;
    rb->elem_size    = elem_size;
    rb->capacity     = capacity;
    rb->head         = 0U;
    rb->tail         = 0U;
    rb->count        = 0U;
    rb->total_pushed = 0ULL;
    rb->overflows    = 0ULL;

    return 0;
}

void ring_buf_reset(ring_buf_t *rb)
{
    if (rb == NULL) {
        return;
    }

    rb->head         = 0U;
    rb->tail         = 0U;
    rb->count        = 0U;
    rb->total_pushed = 0ULL;
    rb->overflows    = 0ULL;
}

int ring_buf_push(ring_buf_t *rb, const void *elem)
{
    int ret = 0;

    if (rb == NULL || rb->storage == NULL || elem == NULL ||
        rb->capacity == 0U || rb->elem_size == 0U) {
        return -1;
    }

    memcpy(&rb->storage[rb->head * rb->elem_size], elem, rb->elem_size);
    rb->head = (rb->head + 1U) % rb->capacity;
    rb->total_pushed++;

    if (rb->count == rb->capacity) {
        rb->tail = (rb->tail + 1U) % rb->capacity;
        rb->overflows++;
        ret = 1;
    } else {
        rb->count++;
    }

    return ret;
}

int ring_buf_pop(ring_buf_t *rb, void *out_elem)
{
    if (rb == NULL || rb->storage == NULL || out_elem == NULL ||
        rb->count == 0U || rb->capacity == 0U || rb->elem_size == 0U) {
        return -1;
    }

    memcpy(out_elem, &rb->storage[rb->tail * rb->elem_size], rb->elem_size);
    rb->tail = (rb->tail + 1U) % rb->capacity;
    rb->count--;

    return 0;
}

int ring_buf_peek(const ring_buf_t *rb, size_t index_from_oldest, void *out_elem)
{
    size_t dist_to_end;
    size_t idx;

    if (rb == NULL || rb->storage == NULL || out_elem == NULL ||
        rb->capacity == 0U || rb->elem_size == 0U ||
        index_from_oldest >= rb->count) {
        return -1;
    }

    dist_to_end = rb->capacity - rb->tail;
    if (index_from_oldest < dist_to_end) {
        idx = rb->tail + index_from_oldest;
    } else {
        idx = index_from_oldest - dist_to_end;
    }

    memcpy(out_elem, &rb->storage[idx * rb->elem_size], rb->elem_size);
    return 0;
}

size_t ring_buf_count(const ring_buf_t *rb)
{
    return (rb != NULL) ? rb->count : 0U;
}

size_t ring_buf_capacity(const ring_buf_t *rb)
{
    return (rb != NULL) ? rb->capacity : 0U;
}

uint64_t ring_buf_overflows(const ring_buf_t *rb)
{
    return (rb != NULL) ? rb->overflows : 0ULL;
}

bool ring_buf_is_full(const ring_buf_t *rb)
{
    return (rb != NULL) && (rb->capacity > 0U) && (rb->count == rb->capacity);
}

bool ring_buf_is_empty(const ring_buf_t *rb)
{
    return (rb == NULL) || (rb->count == 0U);
}
