#ifndef UART_PORT_H
#define UART_PORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <platform/runtime.h>
#include <platform/hardware.h>
#include <protocols/common/frame_codec.h>
#include "uart_rx_ring.h"

typedef void (*uart_port_rx_notify_t)(void *user_data);

struct uart_port {
	const struct board_device *dev;
	struct uart_rx_ring rx_ring;
	uart_port_rx_notify_t notify;
	void *notify_user_data;
	uint8_t tx_buf[FRAME_CODEC_MAX_FRAME];
	size_t tx_len;
	volatile size_t tx_pos;
	volatile bool tx_busy;
	uint32_t tx_start_ms;
	volatile uint32_t rx_errors;
	volatile uint32_t rx_overflows;
	volatile uint32_t tx_timeouts;
};

int uart_port_init(struct uart_port *port, const struct board_device *dev,
		   uint8_t *rx_storage, size_t rx_storage_size,
		   uart_port_rx_notify_t notify, void *notify_user_data);
bool uart_port_tx_busy(struct uart_port *port);
int uart_port_send_async(struct uart_port *port, const uint8_t *data, size_t len);
size_t uart_port_read(struct uart_port *port, uint8_t *data, size_t len);
size_t uart_port_rx_available(const struct uart_port *port);

#endif
