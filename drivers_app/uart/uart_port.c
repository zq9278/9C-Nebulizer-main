#include "uart_port.h"

#include <string.h>

#define UART_PORT_TX_TIMEOUT_MS 100U

static struct uart_port *host_port;
static struct uart_port *mist_port;

static USART_TypeDef *uart_regs(const struct uart_port *port)
{
	UART_HandleTypeDef *handle = port->dev->instance;
	return handle->Instance;
}

int uart_port_init(struct uart_port *port, const struct board_device *dev,
		   uint8_t *rx_storage, size_t rx_storage_size,
		   uart_port_rx_notify_t notify, void *notify_user_data)
{
	if (!port || !board_device_ready(dev) || !rx_storage || !rx_storage_size) {
		return -EINVAL;
	}

	memset(port, 0, sizeof(*port));
	port->dev = dev;
	port->notify = notify;
	port->notify_user_data = notify_user_data;
	uart_rx_ring_init(&port->rx_ring, rx_storage, rx_storage_size);

	USART_TypeDef *uart = uart_regs(port);
	IRQn_Type irq;
	if (uart == USART1) {
		host_port = port;
		irq = USART1_IRQn;
	} else if (uart == USART4) {
		mist_port = port;
		irq = USART3_4_IRQn;
	} else {
		return -EINVAL;
	}

	uart->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF | USART_ICR_PECF;
	uart->CR1 |= USART_CR1_RXNEIE_RXFNEIE;
	uart->CR3 |= USART_CR3_EIE;
	HAL_NVIC_SetPriority(irq, 2, 0);
	HAL_NVIC_EnableIRQ(irq);
	return 0;
}

bool uart_port_tx_busy(struct uart_port *port)
{
	if (!port || !port->tx_busy) {
		return false;
	}

	/* 硬件 TX 超时兜底：若发送卡死超过 100ms，强制中止并释放通道。 */
	if ((uint32_t)(runtime_now_ms() - port->tx_start_ms) >= UART_PORT_TX_TIMEOUT_MS) {
		USART_TypeDef *uart = uart_regs(port);
		uint32_t key = runtime_irq_save();
		uart->CR1 &= ~(USART_CR1_TXEIE_TXFNFIE | USART_CR1_TCIE);
		port->tx_busy = false;
		port->tx_len = 0U;
		port->tx_pos = 0U;
		port->tx_timeouts++;
		runtime_irq_restore(key);
		return false;
	}

	return true;
}

int uart_port_send_async(struct uart_port *port, const uint8_t *data, size_t len)
{
	if (!port || !data || !len || (len > sizeof(port->tx_buf))) {
		return -EINVAL;
	}

	if (uart_port_tx_busy(port)) {
		return -EBUSY;
	}

	memcpy(port->tx_buf, data, len);

	USART_TypeDef *uart = uart_regs(port);
	uint32_t key = runtime_irq_save();
	port->tx_len = len;
	port->tx_pos = 0U;
	port->tx_start_ms = runtime_now_ms();
	port->tx_busy = true;
	uart->ICR = USART_ICR_TCCF;
	uart->CR1 |= USART_CR1_TXEIE_TXFNFIE;
	runtime_irq_restore(key);
	return 0;
}

size_t uart_port_read(struct uart_port *port, uint8_t *data, size_t len)
{
	return uart_rx_ring_get(&port->rx_ring, data, len);
}

size_t uart_port_rx_available(const struct uart_port *port)
{
	return (port != NULL) ? uart_rx_ring_size_get(&port->rx_ring) : 0U;
}

static void uart_port_irq(struct uart_port *port)
{
	if (!port) {
		return;
	}

	USART_TypeDef *uart = uart_regs(port);
	uint32_t status = uart->ISR;

	if (status & (USART_ISR_ORE | USART_ISR_FE | USART_ISR_NE | USART_ISR_PE)) {
		port->rx_errors++;
		uart->ICR = USART_ICR_ORECF | USART_ICR_FECF | USART_ICR_NECF | USART_ICR_PECF;
	}
	if (status & USART_ISR_RXNE_RXFNE) {
		uint8_t byte = (uint8_t)uart->RDR;
		if (uart_rx_ring_put(&port->rx_ring, &byte, 1U) != 1U) {
			port->rx_overflows++;
		}
		if (port->notify) {
			port->notify(port->notify_user_data);
		}
	}
	if ((status & USART_ISR_TXE_TXFNF) && (uart->CR1 & USART_CR1_TXEIE_TXFNFIE) && port->tx_busy) {
		uart->TDR = port->tx_buf[port->tx_pos++];
		if (port->tx_pos >= port->tx_len) {
			uart->CR1 &= ~USART_CR1_TXEIE_TXFNFIE;
			uart->CR1 |= USART_CR1_TCIE;
		}
	}
	/* Read TC again after filling TDR; the old status may have contained TC. */
	if ((uart->ISR & USART_ISR_TC) && (uart->CR1 & USART_CR1_TCIE)) {
		uart->CR1 &= ~USART_CR1_TCIE;
		uart->ICR = USART_ICR_TCCF;
		port->tx_busy = false;
	}
}

void USART1_IRQHandler(void) { uart_port_irq(host_port); }
void USART3_4_IRQHandler(void) { uart_port_irq(mist_port); }
