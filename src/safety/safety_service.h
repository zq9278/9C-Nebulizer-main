#ifndef SRC_SAFETY_SAFETY_SERVICE_H_
#define SRC_SAFETY_SAFETY_SERVICE_H_

#include <stdbool.h>

#include <nebulizer/fault_codes.h>

typedef enum {
	SAFETY_PAUSE_NONE = 0,
	SAFETY_PAUSE_MANUAL = 1,
	SAFETY_PAUSE_HEARTBEAT_TIMEOUT = 2,
	SAFETY_PAUSE_COVER_OPEN = 3,
	SAFETY_PAUSE_MIST_LOW_WATER = 4,
	SAFETY_PAUSE_DEBUG_RELEASE = 5,
	SAFETY_PAUSE_OUTLET_BLOCKED = 6,
} safety_pause_reason_t;

/* safety_service_poll() 的返回结果。 */
struct safety_result {
	bool pause_requested;
	bool resume_requested;
	safety_pause_reason_t pause_reason;
	fault_code_t fault;
};

/* 初始化安全服务内部的锁和防抖 work。 */
int safety_service_init(void);

/* Clear automatic recovery latches only after PAUSED -> running is accepted. */
void safety_service_acknowledge_resume(void);

/* 周期轮询安全条件，并返回本轮应触发的安全动作。 */
struct safety_result safety_service_poll(void);

/* 一旦决定进入安全态，统一关闭执行器并在必要时记录故障码。 */
void safety_service_enter_safe_state(fault_code_t reason);

#endif /* SRC_SAFETY_SAFETY_SERVICE_H_ */
