#include "treatment_sm.h"

#include <nebulizer/app_config.h>
#include <platform/board_ids.h>
#include <platform/util.h>

/* 判断一个状态是否属于真正的治疗运行态。 */
static bool treatment_sm_running(treatment_state_t state)
{
	return (state == TREATMENT_STATE_PREHEATING) ||
	       (state == TREATMENT_STATE_RUNNING_HOT) ||
	       (state == TREATMENT_STATE_RUNNING_COLD);
}

static bool treatment_sm_ntc_ok(const sensor_snapshot_t *sensors)
{
	static const enum board_ntc_id safety_ntcs[] = {
		BOARD_NTC_OUTLET1,
		BOARD_NTC_OUTLET2,
		BOARD_NTC_KETTLE,
	};

	for (size_t idx = 0U; idx < ARRAY_SIZE(safety_ntcs); ++idx) {
		size_t i = safety_ntcs[idx];

		if (sensors->ntc_open[i] || sensors->ntc_short[i] ||
		    (sensors->ntc_deci_c[i] <= APP_NTC_OPEN_TEMP_DECI_C)) {
			return false;
		}
	}

	return true;
}

static bool treatment_sm_interlocks_ok(const telemetry_status_t *status)
{
	return status->mist.online &&
	       (status->fault == FAULT_NONE) &&
	       !status->mist.low_water &&
	       !status->mist.safety_locked &&
	       status->sensors.cover_closed &&
	       treatment_sm_ntc_ok(&status->sensors);
}

static bool treatment_sm_preheat_ready(const telemetry_status_t *status)
{
	/* 低温目标（如 35~38°C）按目标 +18°C 提前开雾，避免 25°C 室温下预热硬烧到 60°C 造成初段过冲。 */
	int16_t pot_ready = APP_HEAT_PREHEAT_POT_READY_DECI_C;
	int16_t target_pot_ready = (int16_t)status->config.target_temp_deci_c + 180;

	if (target_pot_ready < pot_ready) {
		pot_ready = target_pot_ready;
	}

	return (status->sensors.ntc_deci_c[BOARD_NTC_OUTLET1] >=
		APP_HEAT_FULL_POWER_BELOW_DECI_C) ||
	       (status->sensors.ntc_deci_c[BOARD_NTC_KETTLE] >= pot_ready);
}

static treatment_state_t treatment_sm_hot_start_state(const telemetry_status_t *status)
{
	return treatment_sm_preheat_ready(status) ?
		TREATMENT_STATE_RUNNING_HOT : TREATMENT_STATE_PREHEATING;
}

static treatment_state_t treatment_sm_stopped_state(const telemetry_status_t *status,
						    treatment_state_t default_state)
{
	if ((status->config.mode == TREATMENT_MODE_HOT) &&
	    status->config.keep_warm_enabled) {
		return TREATMENT_STATE_KEEP_WARM;
	}

	return default_state;
}

/*
 * 治疗状态机核心逻辑。
 *
 * 读这个函数时，你可以把它理解成一张代码化的状态转移表：
 * - 哪些事件在什么状态下有效
 * - 发生后应该切到哪个状态
 * - 哪些前置条件必须满足
 */
treatment_state_t treatment_sm_handle_event(treatment_state_t current,
					    const app_event_t *evt,
					    const telemetry_status_t *status,
					    bool *accepted)
{
	*accepted = true;

	switch (evt->type) {
	case APP_EVT_START:
		if ((current == TREATMENT_STATE_READY) || (current == TREATMENT_STATE_CONFIGURING) ||
		    (current == TREATMENT_STATE_DONE) || (current == TREATMENT_STATE_KEEP_WARM)) {
			if (!treatment_sm_interlocks_ok(status)) {
				*accepted = false;
				return current;
			}

			return (status->config.mode == TREATMENT_MODE_HOT) ?
				treatment_sm_hot_start_state(status) : TREATMENT_STATE_RUNNING_COLD;
		}
		break;

	case APP_EVT_STOP:
		if ((current != TREATMENT_STATE_BOOT) &&
		    (current != TREATMENT_STATE_SELF_TEST) &&
		    (current != TREATMENT_STATE_FAULT) &&
		    (status->fault == FAULT_NONE)) {
			return treatment_sm_stopped_state(status, TREATMENT_STATE_READY);
		}
		break;

	case APP_EVT_TREATMENT_DONE:
		if (((current == TREATMENT_STATE_RUNNING_HOT) ||
		     (current == TREATMENT_STATE_RUNNING_COLD)) &&
		    (status->fault == FAULT_NONE)) {
			return treatment_sm_stopped_state(status, TREATMENT_STATE_DONE);
		}
		break;

	case APP_EVT_PAUSE:
	case APP_EVT_HEARTBEAT_TIMEOUT:
		if (treatment_sm_running(current)) {
			return TREATMENT_STATE_PAUSED;
		}
		break;

	case APP_EVT_RESUME:
		if ((current == TREATMENT_STATE_PAUSED) &&
		    treatment_sm_interlocks_ok(status)) {
			return (status->config.mode == TREATMENT_MODE_HOT) ?
				treatment_sm_hot_start_state(status) : TREATMENT_STATE_RUNNING_COLD;
		}
		break;

	case APP_EVT_PREHEAT_READY:
		if ((current == TREATMENT_STATE_PREHEATING) &&
		    treatment_sm_interlocks_ok(status) &&
		    treatment_sm_preheat_ready(status)) {
			return TREATMENT_STATE_RUNNING_HOT;
		}
		break;

	case APP_EVT_FAULT:
		return TREATMENT_STATE_FAULT;

	case APP_EVT_FAULT_CLEAR:
		if ((current == TREATMENT_STATE_FAULT) || (status->fault != FAULT_NONE)) {
			/* 出雾口堵塞清除故障后停在当前治疗暂停态（保留剩余时间），等待用户手动点击继续。 */
			if ((status->fault == FAULT_OUTLET_BLOCKED) &&
			    (status->remaining_sec > 0U)) {
				return TREATMENT_STATE_PAUSED;
			}
			return status->config.keep_warm_enabled ?
				TREATMENT_STATE_KEEP_WARM : TREATMENT_STATE_READY;
		}
		break;

	case APP_EVT_SET_CONFIG:
		if ((current == TREATMENT_STATE_READY) || (current == TREATMENT_STATE_CONFIGURING)) {
			return TREATMENT_STATE_CONFIGURING;
		}

		*accepted = false;
		return current;

	default:
		break;
	}

	*accepted = false;
	return current;
}
