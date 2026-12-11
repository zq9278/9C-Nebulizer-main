#ifndef TEST_RUNTIME_H
#define TEST_RUNTIME_H

/* Bare-metal host test runtime stub with controllable millisecond clock. */
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

#ifdef TEST_RUNTIME_CLOCK
extern uint32_t test_runtime_ms;
static inline uint32_t runtime_now_ms(void) { return test_runtime_ms; }
static inline void runtime_delay_ms(uint32_t ms) { test_runtime_ms += ms; }
#else
static inline uint32_t runtime_now_ms(void) { return 0U; }
static inline void runtime_delay_ms(uint32_t ms) { (void)ms; }
#endif

static inline uint32_t runtime_irq_save(void) { return 0U; }
static inline void runtime_irq_restore(uint32_t key) { (void)key; }
static inline void runtime_wfi(void) {}
static inline void runtime_watchdog_feed(void) {}
#define RUNTIME_ASSERT(cond) assert(cond)

#endif
