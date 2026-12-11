#include "uart_rx_ring.h"
#include <platform/runtime.h>

void uart_rx_ring_init(struct uart_rx_ring *ring, uint8_t *storage, size_t size)
{
	ring->storage = storage;
	ring->storage_size = size;
	ring->head = 0U;
	ring->tail = 0U;
	ring->used = 0U;
}

size_t uart_rx_ring_put(struct uart_rx_ring *ring, const uint8_t *data, size_t len)
{
	uint32_t key = runtime_irq_save();
	size_t free_space = ring->storage_size - ring->used;
	size_t count = (len < free_space) ? len : free_space;
	size_t head = ring->head;
	size_t size = ring->storage_size;

	for (size_t i = 0U; i < count; ++i) {
		ring->storage[head] = data[i];
		if (++head >= size) {
			head = 0U;
		}
	}
	ring->head = head;
	ring->used += count;
	runtime_irq_restore(key);
	return count;
}

size_t uart_rx_ring_get(struct uart_rx_ring *ring, uint8_t *data, size_t len)
{
	uint32_t key = runtime_irq_save();
	size_t count = (len < ring->used) ? len : ring->used;
	size_t tail = ring->tail;
	size_t size = ring->storage_size;

	for (size_t i = 0U; i < count; ++i) {
		data[i] = ring->storage[tail];
		if (++tail >= size) {
			tail = 0U;
		}
	}
	ring->tail = tail;
	ring->used -= count;
	runtime_irq_restore(key);
	return count;
}

size_t uart_rx_ring_size_get(const struct uart_rx_ring *ring)
{
	return ring->used;
}
