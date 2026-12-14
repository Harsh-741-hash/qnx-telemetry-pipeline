#ifndef PORTABLE_RING_BUFFER_H
#define PORTABLE_RING_BUFFER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t *storage;
    size_t   elem_size;
    size_t   capacity;
    size_t   head;
    size_t   tail;
    size_t   count;
    uint64_t total_pushed;
    uint64_t overflows;
} ring_buf_t;

int      ring_buf_init(ring_buf_t *rb, void *storage, size_t capacity, size_t elem_size);
void     ring_buf_reset(ring_buf_t *rb);
int      ring_buf_push(ring_buf_t *rb, const void *elem);
int      ring_buf_pop(ring_buf_t *rb, void *out_elem);
int      ring_buf_peek(const ring_buf_t *rb, size_t index_from_oldest, void *out_elem);
size_t   ring_buf_count(const ring_buf_t *rb);
size_t   ring_buf_capacity(const ring_buf_t *rb);
uint64_t ring_buf_overflows(const ring_buf_t *rb);
bool     ring_buf_is_full(const ring_buf_t *rb);
bool     ring_buf_is_empty(const ring_buf_t *rb);

#endif /* PORTABLE_RING_BUFFER_H */
