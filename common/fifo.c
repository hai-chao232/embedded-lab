/*
 * common/fifo.c
 *
 * Single-producer / single-consumer byte ring buffer. See fifo.h for the
 * contract, including the power-of-two capacity requirement.
 */

#include "fifo.h"

void fifo_init(fifo_t *fifo, volatile uint8_t *buffer, uint32_t capacity)
{
    fifo->buffer = buffer;
    fifo->capacity = capacity;
    fifo->head = 0U;
    fifo->tail = 0U;
}

uint32_t fifo_used(const fifo_t *fifo)
{
    return fifo->head - fifo->tail;
}

uint32_t fifo_free(const fifo_t *fifo)
{
    return fifo->capacity - fifo_used(fifo);
}

uint32_t fifo_push(fifo_t *fifo, uint8_t value)
{
    uint32_t head = fifo->head;
    uint32_t tail = fifo->tail;

    if ((head - tail) >= fifo->capacity)
    {
        return 0U;
    }

    fifo->buffer[head & (fifo->capacity - 1U)] = value;
    fifo->head = head + 1U;
    return 1U;
}

uint32_t fifo_pop(fifo_t *fifo, uint8_t *value)
{
    uint32_t tail = fifo->tail;
    uint32_t head = fifo->head;

    if (head == tail)
    {
        return 0U;
    }

    *value = fifo->buffer[tail & (fifo->capacity - 1U)];
    fifo->tail = tail + 1U;
    return 1U;
}

uint32_t fifo_consume(fifo_t *fifo, uint32_t count)
{
    uint32_t used = fifo_used(fifo);

    if (count > used)
    {
        count = used;
    }

    fifo->tail += count;
    return count;
}
