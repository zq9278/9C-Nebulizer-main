#include <platform/runtime.h>
#include <platform/hardware.h>

volatile const char *runtime_fault_file;
volatile int runtime_fault_line;

void runtime_watchdog_feed(void)
{
	board_watchdog_feed();
}

void runtime_panic(const char *file, int line)
{
	__disable_irq();
	board_emergency_off();
	runtime_fault_file = file;
	runtime_fault_line = line;
	for (;;) {
		__WFI();
	}
}

void HardFault_Handler(void) { runtime_panic("HardFault", 0); }
void NMI_Handler(void) { runtime_panic("NMI", 0); }

void SysTick_Handler(void)
{
	HAL_IncTick();
}

void _init(void) {}
void _fini(void) {}
