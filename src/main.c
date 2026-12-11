#include <platform/runtime.h>
#include <platform/hardware.h>
#include <platform/log.h>
#include <src/app/app_events.h>
#include <src/app/app_init.h>
#include <src/app/app_tasks.h>
#include <nebulizer/app_config.h>
#include <nebulizer/boot_layout.h>

int main(void)
{
#if defined(NEBULIZER_BOOT_LAYOUT) && NEBULIZER_BOOT_LAYOUT
	SCB->VTOR = NB_APP_BASE;
	__DSB();
	__ISB();
#endif
	if (board_hardware_init() != 0) {
		runtime_panic("hardware_init", 0);
	}

	platform_log_init();
	LOG_INF("9C Nebulizer bare-metal boot");
	app_events_init();

	int ret = app_init();
	if (ret != 0) {
		runtime_panic("app_init", ret);
	}

	app_runtime_start();
	board_watchdog_init(APP_WATCHDOG_TIMEOUT_MS);

	/*
	 * 裸机确定性主循环：插电设备不进入 __WFI() 睡眠，避免 STM32G070 睡眠期间
	 * 门控 AHB/APB 总线导致 DAPLink/SWD 后台读邮箱或烧录识别错位。
	 */
	for (;;) {
		app_loop_step();
		(void)app_loop_has_immediate_work();
	}
}
