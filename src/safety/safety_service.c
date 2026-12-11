#include "safety_service.h"

#include <stdlib.h>
#include <string.h>

#include <nebulizer/app_config.h>
#include <nebulizer/protocol_ids.h>
#include <platform/board_ids.h>
#include <services/fan/fan_control.h>
#include <services/heat/heat_control.h>
#include <services/mist/mist_service.h>
#include <src/app/app_context.h>
#include <platform/runtime.h>
#include <platform/log.h>

/* 这些标志仅用于抑制重复日志，避免相同故障在周期轮询中刷屏。 */
static struct {
	uint8_t ntc_open_mask;
	uint8_t ntc_short_mask;
	bool mist_fault_logged;
	bool mist_offline_logged;
	bool outlet_overtemp_logged;
	bool heartbeat_timeout_logged;
} safety_log_state;

/*
 * 盖子与缺水恢复锁存状态（裸机主循环串行访问，无需互斥锁）。
 */
static struct {
	uint32_t cover_deadline_ms;
	bool cover_debounce_pending;
	bool cover_raw_closed;
	bool cover_raw_valid;
	bool cover_debounced_closed;
	bool cover_debounced_valid;
	bool cover_change_pending;
	bool cover_pause_latched;
	bool mist_low_water_pause_latched;
} safety_cover_state;

struct cover_state_snapshot {
	bool closed;
	bool changed;
	bool pause_latched;
};

static void safety_service_cover_debounce_poll(void)
{
	if (!safety_cover_state.cover_debounce_pending ||
	    (int32_t)(runtime_now_ms() - safety_cover_state.cover_deadline_ms) < 0) {
		return;
	}

	safety_cover_state.cover_debounce_pending = false;
	if (!safety_cover_state.cover_raw_valid) {
		return;
	}

	if ((!safety_cover_state.cover_debounced_valid) ||
	    (safety_cover_state.cover_debounced_closed != safety_cover_state.cover_raw_closed)) {
		safety_cover_state.cover_debounced_closed = safety_cover_state.cover_raw_closed;
		safety_cover_state.cover_debounced_valid = true;
		safety_cover_state.cover_change_pending = true;
	}
}

static void safety_service_cover_sample_raw(bool cover_closed)
{
	if (!safety_cover_state.cover_raw_valid) {
		safety_cover_state.cover_raw_closed = cover_closed;
		safety_cover_state.cover_raw_valid = true;
		safety_cover_state.cover_debounced_closed = cover_closed;
		safety_cover_state.cover_debounced_valid = true;
		return;
	}

	if (safety_cover_state.cover_raw_closed != cover_closed) {
		safety_cover_state.cover_raw_closed = cover_closed;
		safety_cover_state.cover_deadline_ms = runtime_now_ms() + APP_COVER_DEBOUNCE_MS;
		safety_cover_state.cover_debounce_pending = true;
	}
}

static struct cover_state_snapshot safety_service_cover_snapshot(void)
{
	struct cover_state_snapshot snapshot;

	safety_service_cover_debounce_poll();
	snapshot.closed = safety_cover_state.cover_debounced_closed;
	snapshot.changed = safety_cover_state.cover_change_pending;
	snapshot.pause_latched = safety_cover_state.cover_pause_latched;
	safety_cover_state.cover_change_pending = false;
	return snapshot;
}

static void safety_service_clear_latches(void)
{
	safety_cover_state.cover_pause_latched = false;
	safety_cover_state.mist_low_water_pause_latched = false;
}

static bool safety_service_is_running(treatment_state_t state)
{
	return (state == TREATMENT_STATE_PREHEATING) ||
	       (state == TREATMENT_STATE_RUNNING_HOT) ||
	       (state == TREATMENT_STATE_RUNNING_COLD);
}

static bool safety_service_is_treatment_session(treatment_state_t state)
{
	return safety_service_is_running(state) || (state == TREATMENT_STATE_PAUSED);
}

/*
 * 统一触发故障停机，并在状态尚未落入 FAULT 或故障码变化时向上报事件。
 */
static void safety_service_raise_fault(struct safety_result *result,
				       const telemetry_status_t *status,
				       fault_code_t fault)
{
	safety_service_enter_safe_state(fault);
	if ((status->fault != fault) || (status->state != TREATMENT_STATE_FAULT)) {
		result->fault = fault;
	}
}

int safety_service_init(void)
{
	memset(&safety_cover_state, 0, sizeof(safety_cover_state));
	memset(&safety_log_state, 0, sizeof(safety_log_state));
	return 0;
}

void safety_service_enter_safe_state(fault_code_t reason)
{
	heat_control_stop();
	mist_service_request_stop();
	fan_control_stop();
	if (reason == FAULT_NONE) {
		return;
	}

	app_context_set_fault(reason);
}

struct safety_result safety_service_poll(void)
{
	struct safety_result result = { 0 };
	telemetry_status_t status;
	uint32_t now_ms = runtime_now_ms();
	struct cover_state_snapshot cover;
	bool heartbeat_ok;
	bool running;
	bool in_session;

	app_context_get_status(&status);
	safety_service_cover_sample_raw(status.sensors.cover_closed);
	cover = safety_service_cover_snapshot();

	if (status.state == TREATMENT_STATE_BOOT) {
		safety_service_clear_latches();
		return result;
	}

	heartbeat_ok = app_context_heartbeat_alive(now_ms);
	running = safety_service_is_running(status.state);
	in_session = safety_service_is_treatment_session(status.state);

	/* 任何非治疗/非暂停态（含 READY/DONE/KEEP_WARM/FAULT）都必须清空恢复锁存。 */
	if (!in_session) {
		safety_service_clear_latches();
	}

	/* Record low water before the cover branch can return early. */
	if (status.mist.low_water && in_session) {
		safety_cover_state.mist_low_water_pause_latched = true;
	}

	if (!heartbeat_ok && running) {
		if (!safety_log_state.heartbeat_timeout_logged) {
			LOG_WRN("host heartbeat timeout");
			safety_log_state.heartbeat_timeout_logged = true;
		}
		safety_service_enter_safe_state(FAULT_NONE);
		result.pause_requested = true;
		return result;
	}
	if (heartbeat_ok) {
		safety_log_state.heartbeat_timeout_logged = false;
	}

	/* Stainless pot water level interlock is temporarily disabled during bring-up. */

	int16_t outlet1_temp = status.sensors.ntc_deci_c[BOARD_NTC_OUTLET1];
	int16_t outlet2_temp = status.sensors.ntc_deci_c[BOARD_NTC_OUTLET2];
	int16_t max_outlet_temp = (outlet1_temp >= outlet2_temp) ? outlet1_temp : outlet2_temp;

	if (max_outlet_temp >= APP_OUTLET_OVER_TEMP_FAULT_DECI_C) {
		if (!safety_log_state.outlet_overtemp_logged) {
			LOG_ERR("outlet over temp: pb11=%d.%dC pb12=%d.%dC",
				outlet1_temp / 10, abs(outlet1_temp % 10),
				outlet2_temp / 10, abs(outlet2_temp % 10));
			safety_log_state.outlet_overtemp_logged = true;
		}

		safety_service_raise_fault(&result, &status, FAULT_OVER_TEMP);
		return result;
	}

	safety_log_state.outlet_overtemp_logged = false;

	if (cover.changed) {
		if (!cover.closed) {
			LOG_WRN("cover open");
		} else {
			LOG_INF("cover closed");
		}
	}

	if (!cover.closed) {
		if (running) {
			safety_cover_state.cover_pause_latched = true;
			safety_service_enter_safe_state(FAULT_NONE);
			result.pause_requested = true;
			return result;
		}

		if (cover.pause_latched) {
			safety_service_enter_safe_state(FAULT_NONE);
		}
	}

	static const enum board_ntc_id safety_ntcs[] = {
		BOARD_NTC_OUTLET1,
		BOARD_NTC_OUTLET2,
		BOARD_NTC_KETTLE,
	};

	for (size_t idx = 0U; idx < ARRAY_SIZE(safety_ntcs); ++idx) {
		size_t i = safety_ntcs[idx];
		uint8_t bit = BIT(i);

		if (status.sensors.ntc_open[i]) {
			if ((safety_log_state.ntc_open_mask & bit) == 0U) {
				LOG_ERR("ntc open: %u", (unsigned int)i);
				safety_log_state.ntc_open_mask |= bit;
			}

			safety_service_raise_fault(&result, &status, FAULT_SENSOR_NTC_OPEN);
			return result;
		}

		safety_log_state.ntc_open_mask &= ~bit;

		if (status.sensors.ntc_short[i]) {
			if ((safety_log_state.ntc_short_mask & bit) == 0U) {
				LOG_ERR("ntc short: %u", (unsigned int)i);
				safety_log_state.ntc_short_mask |= bit;
			}

			safety_service_raise_fault(&result, &status, FAULT_SENSOR_NTC_SHORT);
			return result;
		}

		safety_log_state.ntc_short_mask &= ~bit;
	}

	if (status.mist.low_water && running) {
		LOG_WRN("mist low water, pausing treatment");
		safety_service_enter_safe_state(FAULT_NONE);
		result.pause_requested = true;
		return result;
	}

	if ((status.mist.fault_code != 0U) && (status.mist.fault_code != MIST_FAULT_LOW_WATER) &&
	    in_session) {
		if (!safety_log_state.mist_fault_logged) {
			LOG_ERR("mist board fault: %u", status.mist.fault_code);
			safety_log_state.mist_fault_logged = true;
		}

		safety_service_raise_fault(&result, &status, FAULT_MIST_BOARD_FAULT);
		return result;
	}

	safety_log_state.mist_fault_logged = false;

	if (((status.state == TREATMENT_STATE_READY) ||
	     (status.state == TREATMENT_STATE_CONFIGURING) ||
	     in_session) &&
	    !status.mist.online &&
	    (status.mist.consecutive_failures >= APP_MIST_OFFLINE_FAILURE_THRESHOLD)) {
		if (!safety_log_state.mist_offline_logged) {
			LOG_ERR("mist board offline");
			safety_log_state.mist_offline_logged = true;
		}

		safety_service_raise_fault(&result, &status, FAULT_MIST_BOARD_OFFLINE);
		return result;
	}

	safety_log_state.mist_offline_logged = false;

	/* Closing a lid that was opened during treatment must not resume by
	 * itself. Only the separately latched low-water refill flow may resume. */
	if (safety_cover_state.mist_low_water_pause_latched &&
	    (status.state == TREATMENT_STATE_PAUSED) &&
	    cover.closed && status.sensors.cover_closed &&
	    heartbeat_ok &&
	    (status.fault == FAULT_NONE) && status.mist.online &&
	    !status.mist.low_water && !status.mist.safety_locked &&
	    (status.mist.fault_code == 0U)) {
		result.resume_requested = true;
	}

	return result;
}

void safety_service_acknowledge_resume(void)
{
	safety_service_clear_latches();
	LOG_INF("water/cover interlocks cleared, continuing remaining treatment");
}
