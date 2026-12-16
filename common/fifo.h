/*
 * common/fifo.h
 *
 * Single-producer / single-consumer byte ring buffer, independent of any MCU
 * or RTOS.
 *
 * Contract:
 *   - capacity must be a non-zero power of two;
 *   - storage is supplied by the caller (no heap, no malloc);
 *   - exactly one context calls fifo_push() and exactly one context calls
 *     fifo_pop(). They may be main/ISR, ISR/main or two threads/RTOS tasks.
 *     The producer owns head, the consumer owns tail; no lock is required for
 *     this SPSC use. Serialize externally if a direction has several writers
 *     or readers;
 *   - head/tail are monotonic uint32_t indices. used = head - tail (mod 2^32),
 *     and the slot is index & (capacity - 1). Never wrap head/tail back to 0
 *     at the end of the storage; natural uint32_t wrap still yields correct
 *     distances for power-of-two capacities;
 *   - fifo_used()/fifo_free() are advisory snapshots and may be stale when
 *     called concurrently with the other side of the ring;
 *   - the caller's storage should be volatile because it is shared between
 *     contexts; the indices are volatile for the same reason.
 */

#ifndef FIFO_H
#define FIFO_H

#include <stdint.h>

typedef struct
{
    volatile uint8_t *buffer;
    uint32_t capacity;
    volatile uint32_t head;   /* producer index */
    volatile uint32_t tail;   /* consumer index */
} fifo_t;

/* Reset both indices. The caller must ensure nobody is using the FIFO. */
void fifo_init(fifo_t *fifo, volatile uint8_t *buffer, uint32_t capacity);

/* Advisory occupancy: number of bytes currently stored. */
uint32_t fifo_used(const fifo_t *fifo);

/* Advisory free space: capacity - used. */
uint32_t fifo_free(const fifo_t *fifo);

/* Producer side: store one byte. Returns 1 on success, 0 when full. */
uint32_t fifo_push(fifo_t *fifo, uint8_t value);

/* Consumer side: take one byte. Returns 1 on success, 0 when empty. */
uint32_t fifo_pop(fifo_t *fifo, uint8_t *value);

#endif /* FIFO_H */
