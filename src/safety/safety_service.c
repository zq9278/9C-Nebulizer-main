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
	bool fan_stall_logged;
	bool outlet_blocked_logged;
} safety_log_state;

/*
 * 风机停转/断线保护、PA4 转速堵口检测与热力学堵水兜底状态。
 */
#define SAFETY_THERMAL_HIST_LEN 21U /* 20 秒滑窗（1 秒 1 点 + 当前点） */

static struct {
	uint8_t last_fan_pct;
	uint32_t stall_blank_until_ms;
	uint32_t block_blank_until_ms;
	bool stall_pending;
	uint32_t stall_since_ms;
	bool block_rpm_pending;
	uint32_t block_rpm_since_ms;

	bool ambient_valid;
	int16_t ambient_deci_c;
	bool hot_active;
	uint32_t hot_start_ms;
	uint32_t last_hist_sample_ms;
	int16_t outlet_hist[SAFETY_THERMAL_HIST_LEN];
	uint8_t hist_head;
	uint8_t hist_count;
	bool block_thermal_pending;
	uint32_t block_thermal_since_ms;
} safety_airflow_state;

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

static void safety_airflow_reset_fan(void)
{
	safety_airflow_state.last_fan_pct = 0U;
	safety_airflow_state.stall_pending = false;
	safety_airflow_state.block_rpm_pending = false;
}

static void safety_airflow_reset_thermal(void)
{
	safety_airflow_state.hot_active = false;
	safety_airflow_state.hist_head = 0U;
	safety_airflow_state.hist_count = 0U;
	safety_airflow_state.block_thermal_pending = false;
}

static uint16_t safety_fan_block_threshold_rpm(uint8_t fan_pct)
{
	if (fan_pct <= FAN_LEVEL_LOW_PERCENT) {
		return APP_FAN_BLOCK_LOW_THR_RPM;
	}
	if (fan_pct <= FAN_LEVEL_MID_PERCENT) {
		uint32_t span = FAN_LEVEL_MID_PERCENT - FAN_LEVEL_LOW_PERCENT;
		uint32_t delta = APP_FAN_BLOCK_MID_THR_RPM - APP_FAN_BLOCK_LOW_THR_RPM;

		return (uint16_t)(APP_FAN_BLOCK_LOW_THR_RPM +
				  ((uint32_t)(fan_pct - FAN_LEVEL_LOW_PERCENT) * delta) / span);
	}
	if (fan_pct <= FAN_LEVEL_HIGH_PERCENT) {
		uint32_t span = FAN_LEVEL_HIGH_PERCENT - FAN_LEVEL_MID_PERCENT;
		uint32_t delta = APP_FAN_BLOCK_HIGH_THR_RPM - APP_FAN_BLOCK_MID_THR_RPM;

		return (uint16_t)(APP_FAN_BLOCK_MID_THR_RPM +
				  ((uint32_t)(fan_pct - FAN_LEVEL_MID_PERCENT) * delta) / span);
	}

	return (uint16_t)(APP_FAN_BLOCK_HIGH_THR_RPM +
			  (uint32_t)(fan_pct - FAN_LEVEL_HIGH_PERCENT) *
			  APP_FAN_BLOCK_BOOST_SLOPE_RPM_PER_PCT);
}

static fault_code_t safety_service_check_airflow(const telemetry_status_t *status,
						 uint32_t now_ms,
						 bool running)
{
	int16_t pb11 = status->sensors.ntc_deci_c[BOARD_NTC_OUTLET1];
	int16_t pa5 = status->sensors.ntc_deci_c[BOARD_NTC_KETTLE];

	/* 冷机待机/预热初段记录室温基准，供热力学堵水兜底判据计算传热效率。 */
	if ((status->state != TREATMENT_STATE_RUNNING_HOT) &&
	    (pa5 < 450) &&
	    (pb11 >= APP_HEAT_AMBIENT_MIN_DECI_C) &&
	    (pb11 <= APP_HEAT_AMBIENT_MAX_DECI_C)) {
		safety_airflow_state.ambient_deci_c = pb11;
		safety_airflow_state.ambient_valid = true;
	}

	/* 仅在正式治疗/预热运行且非维护模式时监测；维护模式下允许上位机做堵口转速标定。 */
	if (!running || status->maintenance.active) {
		safety_airflow_reset_fan();
		safety_airflow_reset_thermal();
		safety_log_state.fan_stall_logged = false;
		safety_log_state.outlet_blocked_logged = false;
		return FAULT_NONE;
	}

	uint8_t fan_pct = status->fan_diag.output_percent;
	uint16_t fan_rpm = status->sensors.fan_rpm;

	if (fan_pct < FAN_LEVEL_LOW_PERCENT) {
		safety_airflow_reset_fan();
	} else {
		if (safety_airflow_state.last_fan_pct == 0U) {
			/* 风机刚从 0% 起转：屏蔽起转爬坡期 */
			safety_airflow_state.stall_blank_until_ms = now_ms + APP_FAN_STARTUP_GRACE_MS;
			safety_airflow_state.block_blank_until_ms = now_ms + APP_FAN_BLOCK_STEP_BLANK_MS;
			safety_airflow_state.stall_pending = false;
			safety_airflow_state.block_rpm_pending = false;
		} else if (fan_pct != safety_airflow_state.last_fan_pct) {
			/* 任何升/降档或降温加速切换：叶轮惯性过渡需数秒，统一屏蔽堵口高转速判据防误报 */
			safety_airflow_state.block_blank_until_ms = now_ms + APP_FAN_BLOCK_STEP_BLANK_MS;
			safety_airflow_state.block_rpm_pending = false;
		}
		safety_airflow_state.last_fan_pct = fan_pct;

		/* 1. PA4 风机停转 / 断线保护 */
		if ((int32_t)(now_ms - safety_airflow_state.stall_blank_until_ms) >= 0) {
			if (fan_rpm < APP_FAN_STALL_MIN_RPM) {
				if (!safety_airflow_state.stall_pending) {
					safety_airflow_state.stall_pending = true;
					safety_airflow_state.stall_since_ms = now_ms;
				} else if ((uint32_t)(now_ms - safety_airflow_state.stall_since_ms) >=
					   APP_FAN_STALL_DEBOUNCE_MS) {
					if (!safety_log_state.fan_stall_logged) {
						LOG_ERR("fan stall/disconnected: pwm=%u%% rpm=%u",
							(unsigned int)fan_pct,
							(unsigned int)fan_rpm);
						safety_log_state.fan_stall_logged = true;
					}
					return FAULT_FAN_STALL;
				}
			} else {
				safety_airflow_state.stall_pending = false;
			}
		}

		/* 2. PA4 转速堵口检测（离心风机堵死卸荷转速飙升） */
#if APP_FAN_BLOCK_DETECT_ENABLED
		if (status->fan_diag.boost_permille > 0U) {
			/* 风机 PID 主动超温降温加速期间（出口超温、PWM 动态抖动）暂停转速堵口判定，退回基础档后再消隐 5s。 */
			safety_airflow_state.block_blank_until_ms = now_ms + APP_FAN_BLOCK_STEP_BLANK_MS;
			safety_airflow_state.block_rpm_pending = false;
		} else if ((fan_pct <= APP_FAN_BLOCK_MAX_PWM_PCT) &&
			   ((int32_t)(now_ms - safety_airflow_state.block_blank_until_ms) >= 0)) {
			uint16_t thr_rpm = safety_fan_block_threshold_rpm(fan_pct);

			if (fan_rpm >= thr_rpm) {
				if (!safety_airflow_state.block_rpm_pending) {
					safety_airflow_state.block_rpm_pending = true;
					safety_airflow_state.block_rpm_since_ms = now_ms;
				} else if ((uint32_t)(now_ms - safety_airflow_state.block_rpm_since_ms) >=
					   APP_FAN_BLOCK_RPM_DEBOUNCE_MS) {
					if (!safety_log_state.outlet_blocked_logged) {
						LOG_ERR("outlet blocked (fan rpm): pwm=%u%% rpm=%u thr=%u",
							(unsigned int)fan_pct,
							(unsigned int)fan_rpm,
							(unsigned int)thr_rpm);
						safety_log_state.outlet_blocked_logged = true;
					}
					return FAULT_OUTLET_BLOCKED;
				}
			} else {
				safety_airflow_state.block_rpm_pending = false;
			}
		}
#endif
	}

	/* 3. 热力学堵水兜底判据（仅热雾正式治疗且开雾开风时生效，防半堵或风扇老化漏报） */
	if ((status->state != TREATMENT_STATE_RUNNING_HOT) ||
	    (status->config.mist_level == MIST_LEVEL_UI_OFF) ||
	    (status->config.air_level == AIR_LEVEL_OFF)) {
		safety_airflow_reset_thermal();
		return FAULT_NONE;
	}

	if (!safety_airflow_state.hot_active) {
		safety_airflow_state.hot_active = true;
		safety_airflow_state.hot_start_ms = now_ms;
		safety_airflow_state.last_hist_sample_ms = now_ms;
		safety_airflow_state.outlet_hist[0] = pb11;
		safety_airflow_state.hist_head = 1U;
		safety_airflow_state.hist_count = 1U;
		safety_airflow_state.block_thermal_pending = false;
		if (!safety_airflow_state.ambient_valid) {
			int16_t fallback_amb = pb11;

			if (fallback_amb < APP_HEAT_AMBIENT_MIN_DECI_C) {
				fallback_amb = APP_HEAT_AMBIENT_MIN_DECI_C;
			} else if (fallback_amb > APP_HEAT_AMBIENT_MAX_DECI_C) {
				fallback_amb = APP_HEAT_AMBIENT_DEFAULT_DECI_C;
			}
			safety_airflow_state.ambient_deci_c = fallback_amb;
			safety_airflow_state.ambient_valid = true;
		}
		return FAULT_NONE;
	}

	if ((uint32_t)(now_ms - safety_airflow_state.last_hist_sample_ms) >= 1000U) {
		safety_airflow_state.last_hist_sample_ms = now_ms;
		safety_airflow_state.outlet_hist[safety_airflow_state.hist_head] = pb11;
		safety_airflow_state.hist_head =
			(uint8_t)((safety_airflow_state.hist_head + 1U) % SAFETY_THERMAL_HIST_LEN);
		if (safety_airflow_state.hist_count < SAFETY_THERMAL_HIST_LEN) {
			safety_airflow_state.hist_count++;
		}
	}

	if (((uint32_t)(now_ms - safety_airflow_state.hot_start_ms) >=
	     APP_THERMAL_BLOCK_MIN_HOT_MS) &&
	    (safety_airflow_state.hist_count >= SAFETY_THERMAL_HIST_LEN)) {
		int16_t pb11_20s_ago = safety_airflow_state.outlet_hist[safety_airflow_state.hist_head];
		int16_t rise_20s = pb11 - pb11_20s_ago;
		int16_t target = (int16_t)status->config.target_temp_deci_c;
		int16_t amb = safety_airflow_state.ambient_deci_c;
		int16_t pot_above_amb = pa5 - amb;
		int16_t out_above_amb = pb11 - amb;
		bool thermal_cond =
			!status->sensors.ntc_open[BOARD_NTC_OUTLET1] &&
			!status->sensors.ntc_open[BOARD_NTC_KETTLE] &&
			(pb11 >= APP_THERMAL_BLOCK_MIN_OUTLET_DECI_C) &&
			(pa5 >= APP_THERMAL_BLOCK_MIN_POT_DECI_C) &&
			((pa5 - pb11) >= APP_THERMAL_BLOCK_MIN_DIFF_DECI_C) &&
			((target - pb11) >= APP_THERMAL_BLOCK_MIN_ERR_DECI_C) &&
			(rise_20s <= APP_THERMAL_BLOCK_MAX_RISE_20S_DECI_C) &&
			(pot_above_amb > 10) &&
			((int32_t)out_above_amb * 1000 <
			 (int32_t)pot_above_amb * APP_THERMAL_BLOCK_MAX_ETA_PERMILLE);

		if (thermal_cond) {
			if (!safety_airflow_state.block_thermal_pending) {
				safety_airflow_state.block_thermal_pending = true;
				safety_airflow_state.block_thermal_since_ms = now_ms;
			} else if ((uint32_t)(now_ms - safety_airflow_state.block_thermal_since_ms) >=
				   APP_THERMAL_BLOCK_DEBOUNCE_MS) {
				if (!safety_log_state.outlet_blocked_logged) {
					LOG_ERR("outlet blocked (thermal backup): pa5=%d pb11=%d tgt=%d rise20s=%d",
						(int)pa5, (int)pb11, (int)target, (int)rise_20s);
					safety_log_state.outlet_blocked_logged = true;
				}
				return FAULT_OUTLET_BLOCKED;
			}
		} else {
			safety_airflow_state.block_thermal_pending = false;
		}
	}

	return FAULT_NONE;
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
	memset(&safety_airflow_state, 0, sizeof(safety_airflow_state));
	return 0;
}

void safety_service_enter_safe_state(fault_code_t reason)
{
	safety_airflow_reset_fan();
	safety_airflow_reset_thermal();
	heat_control_stop();
	mist_service_request_stop();
	fan_control_stop();
	if (reason == FAULT_NONE) {
		return;
	}

	safety_service_clear_latches();
	heat_control_reset_posture();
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
		safety_airflow_reset_fan();
		safety_airflow_reset_thermal();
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
		result.pause_reason = SAFETY_PAUSE_HEARTBEAT_TIMEOUT;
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
			result.pause_reason = SAFETY_PAUSE_COVER_OPEN;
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

		if (status.sensors.ntc_open[i] ||
		    (status.sensors.ntc_deci_c[i] <= APP_NTC_OPEN_TEMP_DECI_C)) {
			if ((safety_log_state.ntc_open_mask & bit) == 0U) {
				LOG_ERR("ntc open/disconnected: ch=%u temp=%d",
					(unsigned int)i, (int)status.sensors.ntc_deci_c[i]);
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
		result.pause_reason = SAFETY_PAUSE_MIST_LOW_WATER;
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

	fault_code_t airflow_fault = safety_service_check_airflow(&status, now_ms, running);
	if (airflow_fault != FAULT_NONE) {
		safety_service_raise_fault(&result, &status, airflow_fault);
		return result;
	}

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
