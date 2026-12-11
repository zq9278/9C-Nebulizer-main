#ifndef PLATFORM_RUNTIME_H
#define PLATFORM_RUNTIME_H

#include <errno.h>
#include <platform/util.h>
#include "stm32g0xx_hal.h"

static inline uint32_t runtime_now_ms(void)
{
	return HAL_GetTick();
}

static inline uint32_t runtime_irq_save(void)
{
	uint32_t key = __get_PRIMASK();
	__disable_irq();
	return key;
}

static inline void runtime_irq_restore(uint32_t key)
{
	__set_PRIMASK(key);
}

void runtime_watchdog_feed(void);

static inline void runtime_delay_ms(uint32_t ms)
{
	uint32_t start = runtime_now_ms();
	while ((uint32_t)(runtime_now_ms() - start) < ms) {
		runtime_watchdog_feed();
		__WFI();
	}
}

static inline void runtime_wfi(void)
{
	__WFI();
}

void runtime_panic(const char *file, int line) __attribute__((noreturn));

#define RUNTIME_ASSERT(cond) \
	do { \
		if (!(cond)) { \
			runtime_panic(__FILE__, __LINE__); \
		} \
	} while (0)

#endif
