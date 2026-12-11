#include <platform/log.h>
#include <platform/runtime.h>
#include <platform/hardware.h>
#include <stdarg.h>
#include <string.h>

#define LOG_RING_SIZE 1024U
#define LOG_LINE_MAX  160U

static uint8_t log_ring[LOG_RING_SIZE];
static size_t log_head;
static size_t log_tail;
static size_t log_used;
static bool log_ready;
volatile uint32_t platform_log_dropped;

/* Only integer/string formats are used by firmware diagnostics. This bounded
 * formatter avoids libc FILE state, allocation and shared reentrancy state. */
static size_t log_format(char *out, size_t capacity, const char *format, va_list args)
{
	size_t used = 0U;
#define PUT(c) do { if (used + 1U < capacity) out[used++] = (c); } while (0)
	while (*format) {
		if (*format != '%') { PUT(*format++); continue; }
		++format;
		unsigned width = 0U;
		char pad = ' ';
		if (*format == '0') { pad = '0'; ++format; }
		while (*format >= '0' && *format <= '9') {
			width = MIN(16U, width * 10U + (unsigned)(*format++ - '0'));
		}
		char spec = *format;
		if (!spec) break;
		++format;
		if (spec == '%') { PUT('%'); continue; }
		if (spec == 's') {
			const char *text = va_arg(args, const char *);
			if (!text) text = "(null)";
			while (*text) { PUT(*text++); }
			continue;
		}
		if (spec == 'c') { PUT((char)va_arg(args, int)); continue; }
		if (spec != 'd' && spec != 'i' && spec != 'u' && spec != 'x' && spec != 'X') {
			PUT('?'); continue;
		}
		uint32_t value;
		bool negative = false;
		if (spec == 'd' || spec == 'i') {
			int signed_value = va_arg(args, int);
			negative = signed_value < 0;
			value = negative ? 0U - (uint32_t)signed_value : (uint32_t)signed_value;
		} else {
			value = va_arg(args, unsigned int);
		}
		unsigned base = (spec == 'x' || spec == 'X') ? 16U : 10U;
		const char *digits = spec == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
		char reverse[11];
		unsigned length = 0U;
		do { reverse[length++] = digits[value % base]; value /= base; } while (value);
		unsigned total = length + (negative ? 1U : 0U);
		if (negative && pad == '0') PUT('-');
		while (total++ < width) PUT(pad);
		if (negative && pad != '0') PUT('-');
		while (length) PUT(reverse[--length]);
	}
	out[used] = '\0';
#undef PUT
	return used;
}

void platform_log_init(void)
{
	log_head = 0U;
	log_tail = 0U;
	log_used = 0U;
	log_ready = true;
}

void platform_log(const char *level, const char *format, ...)
{
	char line[LOG_LINE_MAX];
	size_t len;

	if (!log_ready || __get_IPSR()) {
		return;
	}

	line[0] = level[0];
	line[1] = ' ';
	va_list args;
	va_start(args, format);
	len = 2U + log_format(line + 2, sizeof(line) - 4U, format, args);
	va_end(args);
	line[len++] = '\r';
	line[len++] = '\n';

	if (len > (LOG_RING_SIZE - log_used)) {
		platform_log_dropped++;
		return;
	}

	for (size_t i = 0U; i < len; ++i) {
		log_ring[log_head] = (uint8_t)line[i];
		if (++log_head >= LOG_RING_SIZE) {
			log_head = 0U;
		}
	}
	log_used += len;
}

bool platform_log_has_pending(void)
{
	return log_used > 0U;
}

/* 非阻塞排空调试日志：仅在 USART2 TXE 就绪时写入字节，绝不阻塞主循环。 */
void platform_log_poll(void)
{
	USART_TypeDef *uart = board_debug_uart.Instance;

	if (!log_ready || (uart == NULL)) {
		return;
	}

	while ((log_used > 0U) && ((uart->ISR & USART_ISR_TXE_TXFNF) != 0U)) {
		uart->TDR = log_ring[log_tail];
		if (++log_tail >= LOG_RING_SIZE) {
			log_tail = 0U;
		}
		log_used--;
	}
}
