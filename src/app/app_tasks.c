#include "app_tasks.h"
#include <services/debug/debug_service.h>
#include <nebulizer/boot_layout.h>

#include <string.h>

#include <nebulizer/app_config.h>
#include <nebulizer/protocol_ids.h>
#include <platform/board_resources.h>
#include <services/communication/host_comm_rx.h>
#include <services/communication/host_comm_service.h>
#include <services/communication/host_comm_tx.h>
#include <services/fan/fan_control.h>
#include <services/heat/heat_control.h>
#include <services/mist/mist_service.h>
#include <services/sensors/sensor_service.h>
#include <services/storage/settings_store.h>
#include <src/app/app_context.h>
#include <src/app/app_events.h>
#include <src/safety/fault_manager.h>
#include <src/safety/safety_service.h>
#include <src/state_machine/treatment_sm.h>
#include <src/telemetry/telemetry_service.h>
#include <platform/runtime.h>
#include <platform/log.h>

#define HOST_ERR_STATE_REJECTED     0x40U
#define HOST_ERR_OTP_RESET_FAILED   0x41U
#define HOST_ERR_COVER_OPEN         0x42U
#define HOST_ERR_MIST_LOW_WATER     0x43U
#define HOST_ERR_MIST_OFFLINE       0x44U
#define HOST_ERR_MIST_SAFETY_LOCKED 0x45U
#define HOST_ERR_SENSOR_NTC_OPEN    0x46U
#define HOST_ERR_SENSOR_NTC_SHORT   0x47U

static maintenance_control_t maintenance_ctx;
static bool maintenance_pa5_limited;
static bool treatment_official_started;
static bool preheat_ready_pending;
static uint8_t debug_command_error;
static bool debug_release_hold;
static bool fault_resume_session;
static safety_pause_reason_t pending_pause_reason;

/* 非阻塞开机自检计时器。 */
static struct {
	bool active;
	uint32_t deadline_ms;
} self_test_state;

/*
 * 非阻塞 START 前 OTP 复位状态机：
 * - 拉高 PA7 保持 APP_OTP_RESET_HIGH_MS (1000ms) 期间主循环完全不阻塞；
 * - 采样、安全联锁、心跳、STOP/FAULT 仍以全速运行；
 * - 期间控制相位暂停驱动加热，彻底消除与 KEEP_WARM 争抢 PA7 引脚的问题。
 */
static struct {
	bool active;
	host_cmd_event_t cmd;
	uint32_t deadline_ms;
} pending_start;

/* 周期调度时间表（全部基于 1ms SysTick）。 */
static struct {
	uint32_t next_sensor_ms;
	uint32_t next_safety_ms;
	uint32_t next_control_ms;
	uint32_t next_telemetry_ms;
	uint32_t next_debug_ms;
} loop_sched;

static bool app_state_is_session(treatment_state_t state)
{
	return (state == TREATMENT_STATE_PREHEATING) ||
	       (state == TREATMENT_STATE_RUNNING_HOT) ||
	       (state == TREATMENT_STATE_RUNNING_COLD) ||
	       (state == TREATMENT_STATE_PAUSED);
}

static bool app_state_is_startable(treatment_state_t state)
{
	return (state == TREATMENT_STATE_READY) ||
	       (state == TREATMENT_STATE_CONFIGURING) ||
	       (state == TREATMENT_STATE_DONE) ||
	       (state == TREATMENT_STATE_KEEP_WARM);
}

static uint8_t app_sensors_ntc_live_error(const sensor_snapshot_t *sensors)
{
	static const enum board_ntc_id safety_ntcs[] = {
		BOARD_NTC_OUTLET1,
		BOARD_NTC_OUTLET2,
		BOARD_NTC_KETTLE,
	};

	for (size_t idx = 0U; idx < ARRAY_SIZE(safety_ntcs); ++idx) {
		size_t i = safety_ntcs[idx];

		if (sensors->ntc_open[i] || (sensors->ntc_deci_c[i] <= APP_NTC_OPEN_TEMP_DECI_C)) {
			return HOST_ERR_SENSOR_NTC_OPEN;
		}
		if (sensors->ntc_short[i]) {
			return HOST_ERR_SENSOR_NTC_SHORT;
		}
	}

	return 0U;
}

static uint8_t app_status_ntc_error(const telemetry_status_t *status)
{
	uint8_t live = app_sensors_ntc_live_error(&status->sensors);

	if (live != 0U) {
		return live;
	}
	if (status->fault == FAULT_SENSOR_NTC_OPEN) {
		return HOST_ERR_SENSOR_NTC_OPEN;
	}
	if (status->fault == FAULT_SENSOR_NTC_SHORT) {
		return HOST_ERR_SENSOR_NTC_SHORT;
	}
	return 0U;
}

static void app_maintenance_drive_outputs(const maintenance_control_t *maint,
					  const sensor_snapshot_t *sensors);
static void app_maintenance_apply_outputs(void);
static void app_maintenance_stop_outputs(void);
static void app_publish_status_snapshot(void);
static void app_submit_simple_event(app_event_type_t type);
static void app_pending_start_abort(uint8_t error);
static void app_run_sensor_phase(void);
static void app_run_control_phase(void);
static void app_run_safety_phase(void);
static void app_run_telemetry_phase(void);

static void app_send_treatment_event(uint8_t event_id)
{
	telemetry_status_t status;

	app_context_get_status(&status);
	(void)host_comm_service_send_treatment_event(event_id, &status);
	debug_service_event(1, event_id, &status);
}

static bool app_parse_le16(const uint8_t *data, uint16_t len, uint16_t *value)
{
	if (len < 2U) {
		return false;
	}

	*value = (uint16_t)data[0] | ((uint16_t)data[1] << 8);
	return true;
}

static bool app_parse_le32(const uint8_t *data, uint16_t len, int32_t *value)
{
	if (len < 4U) {
		return false;
	}

	*value = (int32_t)((uint32_t)data[0] |
			   ((uint32_t)data[1] << 8) |
			   ((uint32_t)data[2] << 16) |
			   ((uint32_t)data[3] << 24));
	return true;
}

static bool app_parse_pid_params(const uint8_t *data, uint16_t len, pid_params_t *pid)
{
	if ((pid == NULL) || (len < 16U)) {
		return false;
	}

	return app_parse_le32(&data[0], len, &pid->kp_milli) &&
	       app_parse_le32(&data[4], len - 4U, &pid->ki_milli) &&
	       app_parse_le32(&data[8], len - 8U, &pid->kd_milli) &&
	       app_parse_le32(&data[12], len - 12U, &pid->integral_limit_permille);
}

static void app_command_ack(const host_cmd_event_t *cmd, bool ok, uint8_t error)
{
	if (cmd->debug_session) {
		debug_command_error = ok ? 0U : error;
	} else {
		(void)host_comm_service_send_ack(cmd->frame_id, cmd->command_id, ok, error);
	}
}

static void app_command_finish_deferred(const host_cmd_event_t *cmd, bool ok, uint8_t error)
{
	if (cmd->debug_session) {
		debug_service_complete(cmd, ok ? 0U : error);
	} else {
		(void)host_comm_service_send_ack(cmd->frame_id, cmd->command_id, ok, error);
	}
}

/*
 * 统一执行状态迁移后的副作用：更新状态、收口执行器、发布快照并按协议顺序发送事件。
 */
static void app_apply_state_transition_ex(treatment_state_t state, bool emit_finished)
{
	treatment_state_t previous_state = app_context_get_state();

	app_context_set_state(state);
	if ((previous_state == TREATMENT_STATE_PREHEATING) &&
	    (state != TREATMENT_STATE_PREHEATING)) {
		preheat_ready_pending = false;
	}
	if ((previous_state == TREATMENT_STATE_PAUSED) &&
	    ((state == TREATMENT_STATE_PREHEATING) ||
	     (state == TREATMENT_STATE_RUNNING_HOT) ||
	     (state == TREATMENT_STATE_RUNNING_COLD))) {
		safety_service_acknowledge_resume();
	}
	if (previous_state != state) {
		LOG_INF("treatment state changed: %u -> %u",
			(unsigned int)previous_state, (unsigned int)state);
	}

	switch (state) {
	case TREATMENT_STATE_READY:
		treatment_official_started = false;
		fault_resume_session = false;
		maintenance_ctx.active = false;
		app_maintenance_stop_outputs();
		break;

	case TREATMENT_STATE_PAUSED:
		heat_control_stop();
		mist_service_request_stop();
		fan_control_stop();
		break;

	case TREATMENT_STATE_FAULT:
		if (!fault_resume_session) {
			treatment_official_started = false;
		}
		maintenance_ctx.active = false;
		app_maintenance_stop_outputs();
		safety_service_enter_safe_state(app_context_get_fault());
		break;

	case TREATMENT_STATE_DONE:
	case TREATMENT_STATE_KEEP_WARM:
		fault_resume_session = false;
		maintenance_ctx.active = false;
		app_maintenance_stop_outputs();
		break;

	default:
		break;
	}

	app_publish_status_snapshot();

	if ((previous_state == TREATMENT_STATE_KEEP_WARM) &&
	    (state != TREATMENT_STATE_KEEP_WARM)) {
		app_send_treatment_event(HOST_TREATMENT_EVT_KEEP_WARM_STOPPED);
	}

	if (emit_finished) {
		if (treatment_official_started) {
			app_send_treatment_event(HOST_TREATMENT_EVT_FINISHED);
		}
		treatment_official_started = false;
	}

	if ((state == TREATMENT_STATE_KEEP_WARM) &&
	    (previous_state != TREATMENT_STATE_KEEP_WARM)) {
		app_send_treatment_event(HOST_TREATMENT_EVT_KEEP_WARM_STARTED);
	}

	if ((state == TREATMENT_STATE_PREHEATING) &&
	    (previous_state != TREATMENT_STATE_PREHEATING)) {
		app_send_treatment_event(HOST_TREATMENT_EVT_PREHEAT_STARTED);
	}

	if ((state == TREATMENT_STATE_PAUSED) &&
	    (previous_state != TREATMENT_STATE_PAUSED)) {
		telemetry_status_t pause_status;
		safety_pause_reason_t reason = pending_pause_reason;

		pending_pause_reason = SAFETY_PAUSE_NONE;
		app_send_treatment_event(HOST_TREATMENT_EVT_PAUSED);
		if (reason != SAFETY_PAUSE_NONE) {
			app_context_get_status(&pause_status);
			debug_service_event(4U, (uint32_t)reason, &pause_status);
		}
	}

	if (((state == TREATMENT_STATE_RUNNING_HOT) ||
	     (state == TREATMENT_STATE_RUNNING_COLD)) &&
	    !treatment_official_started) {
		treatment_official_started = true;
		app_send_treatment_event(HOST_TREATMENT_EVT_STARTED);
	} else if (((previous_state == TREATMENT_STATE_PAUSED) ||
		    (previous_state == TREATMENT_STATE_PREHEATING)) &&
		   ((state == TREATMENT_STATE_RUNNING_HOT) ||
		    (state == TREATMENT_STATE_RUNNING_COLD))) {
		app_send_treatment_event(HOST_TREATMENT_EVT_RESUMED);
	}
}

static void app_apply_state_transition(treatment_state_t state)
{
	app_apply_state_transition_ex(state, false);
}

static void app_publish_status_snapshot(void)
{
	telemetry_status_t status;

	app_context_get_status(&status);
	(void)host_comm_service_send_status(&status);
	(void)host_comm_service_send_runtime(&status);
}

static void app_maintenance_drive_outputs(const maintenance_control_t *maint,
					  const sensor_snapshot_t *sensors)
{
	bool heat_blocked = false;

	fan_control_set_level(maint->fan_level);
	mist_service_set_desired(maint->mist_level != MIST_LEVEL_UI_OFF,
				 maint->mist_level);
	if (maint->heat_output_permille > 0U) {
		if (sensors != NULL) {
			int16_t kettle_temp = sensors->ntc_deci_c[BOARD_NTC_KETTLE];
			bool was_limited = maintenance_pa5_limited;

			if (kettle_temp >= APP_HEAT_PA5_STOP_DECI_C) {
				maintenance_pa5_limited = true;
			} else if (was_limited && (kettle_temp <= APP_HEAT_PA5_RESUME_DECI_C)) {
				maintenance_pa5_limited = false;
			}

			if (maintenance_pa5_limited) {
				if (!was_limited) {
					LOG_WRN("maintenance PA5 cutoff active: temp=%d cutoff=%u",
						kettle_temp, (unsigned int)APP_HEAT_PA5_STOP_DECI_C);
				}
				heat_blocked = true;
			} else if (was_limited) {
				LOG_INF("maintenance PA5 recovered: temp=%d resume=%u",
					kettle_temp, (unsigned int)APP_HEAT_PA5_RESUME_DECI_C);
			}

			if (sensors->ntc_open[BOARD_NTC_KETTLE] ||
			    sensors->ntc_short[BOARD_NTC_KETTLE] ||
			    sensors->ntc_open[BOARD_NTC_OUTLET1] ||
			    sensors->ntc_short[BOARD_NTC_OUTLET1] ||
			    sensors->ntc_open[BOARD_NTC_OUTLET2] ||
			    sensors->ntc_short[BOARD_NTC_OUTLET2] ||
			    (sensors->ntc_deci_c[BOARD_NTC_KETTLE] <= APP_NTC_OPEN_TEMP_DECI_C) ||
			    (sensors->ntc_deci_c[BOARD_NTC_OUTLET1] <= APP_NTC_OPEN_TEMP_DECI_C) ||
			    (sensors->ntc_deci_c[BOARD_NTC_OUTLET2] <= APP_NTC_OPEN_TEMP_DECI_C) ||
			    (sensors->ntc_deci_c[BOARD_NTC_OUTLET1] >= APP_OUTLET_OVER_TEMP_FAULT_DECI_C) ||
			    (sensors->ntc_deci_c[BOARD_NTC_OUTLET2] >= APP_OUTLET_OVER_TEMP_FAULT_DECI_C)) {
				heat_blocked = true;
			}
		}

		if (heat_blocked) {
			(void)heat_control_manual_stop();
		} else {
			(void)heat_control_manual_set(maint->heat_output_permille);
		}
	} else {
		maintenance_pa5_limited = false;
		(void)heat_control_manual_stop();
	}
}

static void app_maintenance_apply_outputs(void)
{
	telemetry_status_t status;

	app_context_set_maintenance(&maintenance_ctx);
	app_context_get_status(&status);
	app_maintenance_drive_outputs(&maintenance_ctx, &status.sensors);
}

static void app_maintenance_stop_outputs(void)
{
	maintenance_pa5_limited = false;
	maintenance_ctx.fan_level = AIR_LEVEL_OFF;
	maintenance_ctx.mist_level = MIST_LEVEL_UI_OFF;
	maintenance_ctx.heat_output_permille = 0U;
	app_context_set_maintenance(&maintenance_ctx);
	fan_control_stop();
	mist_service_request_stop();
	heat_control_manual_stop();
}

static void app_submit_simple_event(app_event_type_t type)
{
	app_event_t evt = {
		.type = type,
	};

	if (app_event_submit(&evt) != 0) {
		LOG_WRN("event queue full, drop type=%d", (int)type);
	}
}

static void app_pending_start_abort(uint8_t error)
{
	host_cmd_event_t saved;

	if (!pending_start.active) {
		return;
	}

	saved = pending_start.cmd;
	pending_start.active = false;
	(void)mist_service_otp_reset_end();
	app_command_finish_deferred(&saved, false, error);
}

static void app_pending_start_poll(uint32_t now_ms)
{
	telemetry_status_t status;
	host_cmd_event_t cmd;
	app_event_t sm_evt = { .type = APP_EVT_START };
	treatment_state_t next_state;
	bool accepted = false;
	uint8_t error;

	if (!pending_start.active) {
		return;
	}

	if ((int32_t)(now_ms - pending_start.deadline_ms) < 0) {
		return;
	}

	cmd = pending_start.cmd;
	pending_start.active = false;
	if (mist_service_otp_reset_end() != 0) {
		LOG_ERR("otp reset end failed before HOST_CMD_START");
		app_command_finish_deferred(&cmd, false, HOST_ERR_OTP_RESET_FAILED);
		return;
	}

	error = debug_service_authorize(&cmd);
	if (error != 0U) {
		app_command_finish_deferred(&cmd, false, error);
		return;
	}

	app_context_get_status(&status);
	{
		uint8_t ntc_err = app_status_ntc_error(&status);
		if (ntc_err != 0U) {
			app_command_finish_deferred(&cmd, false, ntc_err);
			return;
		}
	}
	if (!app_state_is_startable(status.state) || status.maintenance.active ||
	    (status.fault != FAULT_NONE) || !status.sensors.cover_closed ||
	    !status.mist.online || status.mist.low_water || status.mist.safety_locked) {
		app_command_finish_deferred(&cmd, false, HOST_ERR_STATE_REJECTED);
		return;
	}

	next_state = treatment_sm_handle_event(status.state, &sm_evt, &status, &accepted);
	if (!accepted) {
		app_command_finish_deferred(&cmd, false, HOST_ERR_STATE_REJECTED);
		return;
	}

	debug_release_hold = false;
	fault_resume_session = false;
	if (!cmd.debug_session) {
		app_context_heartbeat_touch();
	}
	app_context_set_remaining_sec(status.config.duration_sec);
	treatment_official_started = false;
	if (!cmd.debug_session) {
		(void)host_comm_service_send_ack(cmd.frame_id, cmd.command_id, true, 0U);
		app_apply_state_transition(next_state);
	} else {
		app_apply_state_transition(next_state);
		debug_service_complete(&cmd, 0U);
	}
}

static void app_handle_host_command(const host_cmd_event_t *cmd)
{
	telemetry_status_t status;
	treatment_config_t config;
	pid_params_t pid;
	app_event_t sm_evt = { 0 };
	bool accepted = false;
	treatment_state_t next_state;
	uint16_t value16;
	uint8_t error = 0U;

	app_context_get_status(&status);
	config = status.config;
	error = debug_service_authorize(cmd);
	if (error != 0U) {
		app_command_ack(cmd, false, error);
		return;
	}

	switch (cmd->command_id) {
	case HOST_CMD_ENTER_BOOT:
#if defined(NEBULIZER_BOOT_LAYOUT) && NEBULIZER_BOOT_LAYOUT
		/* Only USART1 requests, outside treatment/maintenance/keep-warm/start-otp. */
		if (cmd->debug_session || (cmd->data_len != 8U) ||
		    (memcmp(cmd->data, NB_ENTER_COOKIE, 8U) != 0)) {
			error = 0x71U;
			break;
		}
		if (status.maintenance.active || pending_start.active ||
		    ((status.state != TREATMENT_STATE_READY) &&
		     (status.state != TREATMENT_STATE_DONE) &&
		     (status.state != TREATMENT_STATE_PAUSED) &&
		     (status.state != TREATMENT_STATE_FAULT))) {
			error = HOST_ERR_STATE_REJECTED;
			break;
		}
		platform_enter_boot(cmd->frame_id);
		return;
#else
		error = 0x7FU;
		break;
#endif

	case HOST_CMD_HEARTBEAT:
		if (!cmd->debug_session) {
			app_context_heartbeat_touch();
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_SET_MODE:
		if ((cmd->data_len < 1U) || (cmd->data[0] > TREATMENT_MODE_COLD)) {
			error = 1U;
			break;
		}
		if (app_state_is_session(status.state)) {
			if (config.mode == (treatment_mode_t)cmd->data[0]) {
				app_command_ack(cmd, true, 0U);
				return;
			}
			error = HOST_ERR_STATE_REJECTED;
			break;
		}

		config.mode = (treatment_mode_t)cmd->data[0];
		app_context_set_config(&config);
		app_context_set_remaining_sec(config.duration_sec);
		(void)settings_store_save_delayed(&config);
		if ((config.mode == TREATMENT_MODE_HOT) &&
		    config.keep_warm_enabled &&
		    ((status.state == TREATMENT_STATE_READY) ||
		     (status.state == TREATMENT_STATE_CONFIGURING) ||
		     (status.state == TREATMENT_STATE_DONE))) {
			app_apply_state_transition(TREATMENT_STATE_KEEP_WARM);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_SET_TARGET_TEMP:
		if (!app_parse_le16(cmd->data, cmd->data_len, &value16) ||
		    (value16 > APP_MAX_TARGET_TEMP_DECI_C)) {
			error = 2U;
			break;
		}

		config.target_temp_deci_c = value16;
		app_context_set_config(&config);
		(void)settings_store_save_delayed(&config);
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_SET_TIME:
		if (!app_parse_le16(cmd->data, cmd->data_len, &value16) ||
		    (value16 < (APP_MIN_TREATMENT_TIME_SEC / 60U)) ||
		    (value16 > (APP_MAX_TREATMENT_TIME_SEC / 60U))) {
			error = 3U;
			break;
		}

		config.duration_sec = (uint16_t)(value16 * 60U);
		app_context_set_config(&config);
		if (!app_state_is_session(status.state)) {
			app_context_set_remaining_sec(config.duration_sec);
		}
		(void)settings_store_save_delayed(&config);
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_SET_AIR_LEVEL:
		if ((cmd->data_len < 1U) || (cmd->data[0] > AIR_LEVEL_HIGH)) {
			error = 4U;
			break;
		}

		config.air_level = (air_level_t)cmd->data[0];
		app_context_set_config(&config);
		(void)settings_store_save_delayed(&config);
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_SET_MIST_LEVEL:
		if ((cmd->data_len < 1U) || (cmd->data[0] > MIST_LEVEL_UI_HIGH)) {
			error = 5U;
			break;
		}

		config.mist_level = (mist_level_t)cmd->data[0];
		app_context_set_config(&config);
		(void)settings_store_save_delayed(&config);
		if (!status.maintenance.active &&
		    ((status.state == TREATMENT_STATE_RUNNING_HOT) ||
		     (status.state == TREATMENT_STATE_RUNNING_COLD))) {
			mist_service_set_desired(config.mist_level != MIST_LEVEL_UI_OFF,
						 config.mist_level);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_SET_KEEP_WARM:
		if ((cmd->data_len < 1U) || (cmd->data[0] > 1U)) {
			error = 14U;
			break;
		}

		config.keep_warm_enabled = cmd->data[0] != 0U;
		app_context_set_config(&config);
		(void)settings_store_save_delayed(&config);
		if (config.keep_warm_enabled &&
		    ((status.state == TREATMENT_STATE_READY) ||
		     (status.state == TREATMENT_STATE_CONFIGURING) ||
		     (status.state == TREATMENT_STATE_DONE))) {
			app_apply_state_transition(TREATMENT_STATE_KEEP_WARM);
		} else if (!config.keep_warm_enabled &&
			   (status.state == TREATMENT_STATE_KEEP_WARM)) {
			app_apply_state_transition(TREATMENT_STATE_READY);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_START:
		if (status.maintenance.active) {
			error = 11U;
			break;
		}
		error = app_status_ntc_error(&status);
		if (error != 0U) {
			break;
		}
		if (pending_start.active || !app_state_is_startable(status.state) ||
		    (status.fault != FAULT_NONE)) {
			error = HOST_ERR_STATE_REJECTED;
			break;
		}
		if (!status.sensors.cover_closed) {
			error = HOST_ERR_COVER_OPEN;
			break;
		}
		if (!status.mist.online) {
			error = HOST_ERR_MIST_OFFLINE;
			break;
		}
		if (status.mist.low_water) {
			error = HOST_ERR_MIST_LOW_WATER;
			break;
		}
		if (status.mist.safety_locked) {
			error = HOST_ERR_MIST_SAFETY_LOCKED;
			break;
		}

		/* 先停止加热以释放 PA7，随后启动 1000ms 非阻塞 OTP 复位脉冲。 */
		if (!cmd->debug_session) {
			app_context_heartbeat_touch();
		}
		(void)heat_control_stop();
		if (mist_service_otp_reset_begin() != 0) {
			LOG_ERR("otp reset begin failed before HOST_CMD_START");
			error = HOST_ERR_OTP_RESET_FAILED;
			break;
		}
		pending_start.active = true;
		pending_start.cmd = *cmd;
		pending_start.deadline_ms = runtime_now_ms() + APP_OTP_RESET_HIGH_MS;
		return;

	case HOST_CMD_STOP:
		app_pending_start_abort(HOST_ERR_STATE_REJECTED);
		sm_evt.type = APP_EVT_STOP;
		break;

	case HOST_CMD_PAUSE:
		app_pending_start_abort(HOST_ERR_STATE_REJECTED);
		pending_pause_reason = SAFETY_PAUSE_MANUAL;
		sm_evt.type = APP_EVT_PAUSE;
		break;

	case HOST_CMD_RESUME:
		if (status.maintenance.active) {
			error = 11U;
			break;
		}
		error = app_status_ntc_error(&status);
		if (error != 0U) {
			break;
		}
		if (!cmd->debug_session) {
			app_context_heartbeat_touch();
		}
		sm_evt.type = APP_EVT_RESUME;
		break;

	case HOST_CMD_GET_STATUS:
		if (!cmd->debug_session) {
			(void)host_comm_service_send_status(&status);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_GET_CONFIG:
		if (!cmd->debug_session) {
			(void)host_comm_service_send_config(&config);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_GET_PID:
		heat_control_get_pid(&pid);
		if (!cmd->debug_session) {
			(void)host_comm_service_send_pid(&pid);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_SET_PID:
		if (!app_parse_pid_params(cmd->data, cmd->data_len, &pid) ||
		    (heat_control_set_pid(&pid) != 0)) {
			error = 6U;
			break;
		}

		(void)settings_store_save_pid_delayed(&pid);
		app_context_set_heat_pid(&pid);
		if (!cmd->debug_session) {
			(void)host_comm_service_send_pid(&pid);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_GET_PREHEAT_PID:
		heat_control_get_preheat_pid(&pid);
		if (!cmd->debug_session) {
			(void)host_comm_service_send_preheat_pid(&pid);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_SET_PREHEAT_PID:
		if (!app_parse_pid_params(cmd->data, cmd->data_len, &pid) ||
		    (heat_control_set_preheat_pid(&pid) != 0)) {
			error = 13U;
			break;
		}

		(void)settings_store_save_preheat_pid_delayed(&pid);
		app_context_set_preheat_pid(&pid);
		if (!cmd->debug_session) {
			(void)host_comm_service_send_preheat_pid(&pid);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_GET_FAN_PID:
		fan_control_get_pid(&pid);
		if (!cmd->debug_session) {
			(void)host_comm_service_send_fan_pid(&pid);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_SET_FAN_PID:
		if (!app_parse_pid_params(cmd->data, cmd->data_len, &pid) ||
		    (fan_control_set_pid(&pid) != 0)) {
			error = 12U;
			break;
		}

		(void)settings_store_save_fan_pid_delayed(&pid);
		app_context_set_fan_pid(&pid);
		if (!cmd->debug_session) {
			(void)host_comm_service_send_fan_pid(&pid);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_GET_RUNTIME:
		if (!cmd->debug_session) {
			(void)host_comm_service_send_runtime(&status);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_ENTER_MAINTENANCE:
		if (pending_start.active ||
		    ((status.state != TREATMENT_STATE_READY) &&
		     (status.state != TREATMENT_STATE_PAUSED) &&
		     (status.state != TREATMENT_STATE_DONE))) {
			error = 7U;
			break;
		}
		if (status.fault != FAULT_NONE) {
			error = 7U;
			break;
		}

		maintenance_pa5_limited = false;
		maintenance_ctx.active = true;
		if (!cmd->debug_session) {
			app_context_heartbeat_touch();
		}
		app_maintenance_apply_outputs();
		if (!cmd->debug_session) {
			(void)host_comm_service_send_maintenance(&maintenance_ctx);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_EXIT_MAINTENANCE:
		maintenance_ctx.active = false;
		app_maintenance_stop_outputs();
		if (!cmd->debug_session) {
			(void)host_comm_service_send_maintenance(&maintenance_ctx);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_MANUAL_SET_FAN:
		if ((!maintenance_ctx.active) || (cmd->data_len < 1U) ||
		    (cmd->data[0] > AIR_LEVEL_MAX)) {
			error = 8U;
			break;
		}
		maintenance_ctx.fan_level = (air_level_t)cmd->data[0];
		app_maintenance_apply_outputs();
		if (!cmd->debug_session) {
			(void)host_comm_service_send_maintenance(&maintenance_ctx);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_MANUAL_SET_MIST:
		if ((!maintenance_ctx.active) || (cmd->data_len < 1U) ||
		    (cmd->data[0] > MIST_LEVEL_UI_HIGH)) {
			error = 9U;
			break;
		}
		maintenance_ctx.mist_level = (mist_level_t)cmd->data[0];
		app_maintenance_apply_outputs();
		if (!cmd->debug_session) {
			(void)host_comm_service_send_maintenance(&maintenance_ctx);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_MANUAL_SET_HEAT:
		if ((!maintenance_ctx.active) ||
		    !app_parse_le16(cmd->data, cmd->data_len, &value16) ||
		    (value16 > 1000U)) {
			error = 10U;
			break;
		}
		maintenance_ctx.heat_output_permille = value16;
		app_maintenance_apply_outputs();
		if (!cmd->debug_session) {
			(void)host_comm_service_send_maintenance(&maintenance_ctx);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_GET_MAINTENANCE:
		if (!cmd->debug_session) {
			(void)host_comm_service_send_maintenance(&maintenance_ctx);
		}
		app_command_ack(cmd, true, 0U);
		return;

	case HOST_CMD_CLEAR_FAULT:
		error = app_sensors_ntc_live_error(&status.sensors);
		if (error != 0U) {
			break;
		}
		if (!cmd->debug_session) {
			app_context_heartbeat_touch();
		}
		sm_evt.type = APP_EVT_FAULT_CLEAR;
		break;

	default:
		error = 0x7FU;
		break;
	}

	if (error != 0U) {
		app_command_ack(cmd, false, error);
		return;
	}

	app_context_get_status(&status);
	{
		telemetry_status_t sm_status = status;
		bool can_pause_session = fault_resume_session ||
					 app_state_is_session(status.state);

		if ((sm_evt.type == APP_EVT_FAULT_CLEAR) && !can_pause_session) {
			sm_status.remaining_sec = 0U;
		}
		next_state = treatment_sm_handle_event(status.state, &sm_evt,
						       &sm_status, &accepted);
	}
	if (!accepted) {
		if (sm_evt.type == APP_EVT_PAUSE) {
			pending_pause_reason = SAFETY_PAUSE_NONE;
		}
		app_command_ack(cmd, false, HOST_ERR_STATE_REJECTED);
		return;
	}

	if (sm_evt.type == APP_EVT_FAULT_CLEAR) {
		fault_resume_session = false;
		if (next_state == TREATMENT_STATE_PAUSED) {
			pending_pause_reason = SAFETY_PAUSE_OUTLET_BLOCKED;
		}
		(void)fault_manager_clear();
	}
	if (sm_evt.type == APP_EVT_RESUME) {
		debug_release_hold = false;
	}
	if (sm_evt.type == APP_EVT_STOP) {
		treatment_official_started = false;
		fault_resume_session = false;
	}

	app_command_ack(cmd, true, 0U);
	app_apply_state_transition(next_state);
}

/* Releasing a debug lease never hands running outputs to another controller. */
static void app_debug_release(void)
{
	telemetry_status_t status;

	app_pending_start_abort(DEBUG_ERR_OWNER);
	app_context_get_status(&status);
	debug_release_hold = true;
	maintenance_ctx.active = false;
	app_maintenance_stop_outputs();
	safety_service_enter_safe_state(FAULT_NONE);
	safety_service_acknowledge_resume(); /* clear automatic refill recovery */
	if ((status.state == TREATMENT_STATE_PREHEATING) ||
	    (status.state == TREATMENT_STATE_RUNNING_HOT) ||
	    (status.state == TREATMENT_STATE_RUNNING_COLD)) {
		pending_pause_reason = SAFETY_PAUSE_DEBUG_RELEASE;
		app_apply_state_transition(TREATMENT_STATE_PAUSED);
	} else if (status.state == TREATMENT_STATE_KEEP_WARM) {
		app_apply_state_transition(TREATMENT_STATE_READY);
	}
	debug_service_event(3, DEBUG_CMD_RELEASE, &status);
	debug_service_release();
}

static void app_debug_poll(void)
{
	host_cmd_event_t cmd;

	if (debug_service_expired()) {
		app_debug_release();
	}
	if (!debug_service_take(&cmd)) {
		return;
	}
	debug_command_error = 0U;
	if (cmd.command_id == DEBUG_CMD_ACQUIRE) {
		/* Explicit debug takeover preserves the current treatment/maintenance.
		 * The debug lease immediately becomes the controlling heartbeat. */
		debug_command_error = debug_service_acquire(cmd.debug_session);
	} else if (cmd.command_id == DEBUG_CMD_RELEASE) {
		if (debug_service_is_owner(cmd.debug_session)) {
			app_debug_release();
		} else {
			debug_command_error = DEBUG_ERR_OWNER;
		}
	} else {
		app_handle_host_command(&cmd);
		/* 异步 OTP 启动中的 START 命令将在 1000ms 到期或中止时再回报完成。 */
		if (pending_start.active &&
		    (pending_start.cmd.debug_session == cmd.debug_session) &&
		    (pending_start.cmd.debug_sequence == cmd.debug_sequence)) {
			return;
		}
	}
	debug_service_complete(&cmd, debug_command_error);
}

static void app_handle_event(const app_event_t *evt)
{
	switch (evt->type) {
	case APP_EVT_HOST_CMD:
		app_handle_host_command(&evt->data.host_cmd);
		break;

	case APP_EVT_FAULT:
	{
		telemetry_status_t fault_status;

		app_pending_start_abort(HOST_ERR_STATE_REJECTED);
		app_context_get_status(&fault_status);
		if ((fault_status.state == TREATMENT_STATE_FAULT) &&
		    (fault_status.fault == evt->data.fault)) {
			break;
		}
		if (app_state_is_session(fault_status.state)) {
			fault_resume_session =
				(evt->data.fault == FAULT_OUTLET_BLOCKED) &&
				(fault_status.remaining_sec > 0U);
		} else if (fault_status.state == TREATMENT_STATE_FAULT) {
			if (evt->data.fault != FAULT_OUTLET_BLOCKED) {
				fault_resume_session = false;
			}
		} else {
			fault_resume_session = false;
		}
		fault_manager_raise(evt->data.fault);
		app_context_get_status(&fault_status);
		debug_service_event(2, evt->data.fault, &fault_status);
		app_apply_state_transition(TREATMENT_STATE_FAULT);
		break;
	}

	case APP_EVT_MIST_STATUS:
		app_publish_status_snapshot();
		break;

	case APP_EVT_TREATMENT_DONE:
	{
		telemetry_status_t status;
		bool accepted = false;
		treatment_state_t next;

		if (debug_release_hold) {
			break;
		}

		app_context_get_status(&status);
		next = treatment_sm_handle_event(status.state, evt, &status, &accepted);
		if (accepted) {
			app_apply_state_transition_ex(next, true);
		}
		break;
	}

	case APP_EVT_HEARTBEAT_TIMEOUT:
	case APP_EVT_PAUSE:
	case APP_EVT_RESUME:
	case APP_EVT_PREHEAT_READY:
	{
		telemetry_status_t status;
		bool accepted = false;
		treatment_state_t next;

		if ((evt->type == APP_EVT_RESUME) && debug_release_hold) {
			break;
		}

		if ((evt->type == APP_EVT_PAUSE) && (evt->data.pause_reason != 0U)) {
			pending_pause_reason = (safety_pause_reason_t)evt->data.pause_reason;
		} else if (evt->type == APP_EVT_HEARTBEAT_TIMEOUT) {
			pending_pause_reason = SAFETY_PAUSE_HEARTBEAT_TIMEOUT;
		}
		app_context_get_status(&status);
		next = treatment_sm_handle_event(status.state, evt, &status, &accepted);
		if (accepted) {
			app_apply_state_transition(next);
		} else if ((evt->type == APP_EVT_PAUSE) || (evt->type == APP_EVT_HEARTBEAT_TIMEOUT)) {
			pending_pause_reason = SAFETY_PAUSE_NONE;
		}
		if (evt->type == APP_EVT_PREHEAT_READY) {
			preheat_ready_pending = false;
		}
		break;
	}

	default:
		break;
	}
}

static void app_events_drain(void)
{
	app_event_t evt;

	while (app_event_poll(&evt) == 0) {
		app_handle_event(&evt);
	}
}

static void app_self_test_poll(uint32_t now_ms)
{
	treatment_config_t config;

	if (!self_test_state.active) {
		return;
	}
	if ((int32_t)(now_ms - self_test_state.deadline_ms) < 0) {
		return;
	}

	self_test_state.active = false;
	if (app_context_get_fault() != FAULT_NONE) {
		LOG_ERR("self-test detected fault=%u, entering FAULT",
			(unsigned int)app_context_get_fault());
		app_apply_state_transition(TREATMENT_STATE_FAULT);
		return;
	}

	app_context_get_config(&config);
	LOG_INF("boot config: keep_warm=%u mode=%u, next_state=%u",
		config.keep_warm_enabled ? 1U : 0U, (uint8_t)config.mode,
		config.keep_warm_enabled ? (uint8_t)TREATMENT_STATE_KEEP_WARM :
					   (uint8_t)TREATMENT_STATE_READY);
	app_apply_state_transition(config.keep_warm_enabled ?
				   TREATMENT_STATE_KEEP_WARM : TREATMENT_STATE_READY);
}

static void app_run_sensor_phase(void)
{
	sensor_snapshot_t snapshot;

	if (sensor_service_sample(&snapshot) == 0) {
		app_context_set_sensor_snapshot(&snapshot);
	}
}

static void app_control_sync_diag(void)
{
	heat_control_diag_t heat_diag;
	fan_control_diag_t fan_diag;

	heat_control_get_diag(&heat_diag);
	app_context_set_heat_diag(&heat_diag);
	fan_control_get_diag(&fan_diag);
	app_context_set_fan_diag(&fan_diag);
}

static void app_control_report_heat_fault(fault_code_t heat_fault)
{
	app_event_t evt = {
		.type = APP_EVT_FAULT,
		.data.fault = heat_fault,
	};

	safety_service_enter_safe_state(heat_fault);
	(void)app_event_submit(&evt);
}

static void app_control_tick_countdown(uint32_t delta_ms, uint32_t *subsec_ms,
				       bool *treatment_done_pending)
{
	*subsec_ms += delta_ms;
	if (*subsec_ms < 1000U) {
		return;
	}

	uint32_t remaining = app_context_get_remaining_sec();

	*subsec_ms -= 1000U;
	if (remaining > 0U) {
		remaining--;
		app_context_set_remaining_sec(remaining);
	}
	if ((remaining == 0U) && !(*treatment_done_pending)) {
		app_event_t evt = { .type = APP_EVT_TREATMENT_DONE };

		if (app_event_submit(&evt) == 0) {
			*treatment_done_pending = true;
		}
	}
}

static void app_run_control_phase(void)
{
	static uint32_t last_tick_ms;
	static uint32_t subsec_ms;
	static bool treatment_done_pending;
	telemetry_status_t status;
	fault_code_t heat_fault;
	uint32_t now_ms = runtime_now_ms();
	uint32_t delta_ms = (last_tick_ms == 0U) ? APP_CONTROL_PERIOD_MS : (now_ms - last_tick_ms);

	last_tick_ms = now_ms;
	if (pending_start.active) {
		/* START 前 OTP 复位期间暂停控制输出，避免覆盖 PA7 高电平。 */
		return;
	}

	app_context_get_status(&status);
	if (debug_service_expired()) {
		safety_service_enter_safe_state(FAULT_NONE);
		app_control_sync_diag();
		return;
	}

	if ((status.fault != FAULT_NONE) || (status.state == TREATMENT_STATE_FAULT)) {
		safety_service_enter_safe_state(FAULT_NONE);
		app_control_sync_diag();
		return;
	}

	/* 原始开盖电平硬联锁：不等 1000ms 防抖结束即切断全部执行器。 */
	if (!status.sensors.cover_closed && app_state_is_session(status.state)) {
		safety_service_enter_safe_state(FAULT_NONE);
		app_control_sync_diag();
		return;
	}

	if (status.maintenance.active) {
		if (!app_context_heartbeat_alive(now_ms)) {
			LOG_WRN("maintenance heartbeat timeout, stopping manual outputs");
			maintenance_ctx.active = false;
			app_maintenance_stop_outputs();
			(void)host_comm_service_send_maintenance(&maintenance_ctx);
			app_control_sync_diag();
			return;
		}
		app_maintenance_drive_outputs(&status.maintenance, &status.sensors);
		app_control_sync_diag();
		return;
	}

	switch (status.state) {
	case TREATMENT_STATE_PREHEATING:
		subsec_ms = 0U;
		treatment_done_pending = false;
		fan_control_step(&status);
		/* Preheat without mist; treatment enables the configured level. */
		mist_service_set_desired(false, MIST_LEVEL_UI_OFF);
		heat_fault = heat_control_step(&status);
		app_control_sync_diag();
		if (heat_fault != FAULT_NONE) {
			app_control_report_heat_fault(heat_fault);
			break;
		}
		{
			int16_t pot_ready = APP_HEAT_PREHEAT_POT_READY_DECI_C;
			int16_t target_pot_ready = (int16_t)status.config.target_temp_deci_c + 180;

			if (target_pot_ready < pot_ready) {
				pot_ready = target_pot_ready;
			}
			if ((status.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] >=
			     APP_HEAT_FULL_POWER_BELOW_DECI_C) ||
			    (status.sensors.ntc_deci_c[BOARD_NTC_KETTLE] >= pot_ready)) {
				if (!preheat_ready_pending) {
					app_event_t evt = { .type = APP_EVT_PREHEAT_READY };
					if (app_event_submit(&evt) == 0) {
						preheat_ready_pending = true;
					}
				}
			}
		}
		break;

	case TREATMENT_STATE_RUNNING_HOT:
		mist_service_set_desired(status.config.mist_level != MIST_LEVEL_UI_OFF,
					 status.config.mist_level);
		heat_fault = heat_control_step(&status);
		heat_control_get_diag(&status.heat_diag);
		if (heat_fault != FAULT_NONE) {
			app_control_sync_diag();
			app_control_report_heat_fault(heat_fault);
			break;
		}
		/* 先算热控再算风机，使风机解耦逻辑拿到本周期真实的加热输出状态。 */
		fan_control_step(&status);
		app_control_sync_diag();
		{
			heat_thermal_map_t learned_map;
			if (heat_control_take_thermal_map_dirty(&learned_map)) {
				(void)settings_store_save_thermal_map_delayed(&learned_map);
			}
		}
		app_control_tick_countdown(delta_ms, &subsec_ms, &treatment_done_pending);
		break;

	case TREATMENT_STATE_RUNNING_COLD:
		fan_control_set_level(status.config.air_level);
		mist_service_set_desired(status.config.mist_level != MIST_LEVEL_UI_OFF,
					 status.config.mist_level);
		heat_control_stop();
		app_control_sync_diag();
		app_control_tick_countdown(delta_ms, &subsec_ms, &treatment_done_pending);
		break;

	case TREATMENT_STATE_KEEP_WARM:
		treatment_done_pending = false;
		subsec_ms = 0U;
		fan_control_stop();
		mist_service_set_desired(false, MIST_LEVEL_UI_OFF);
		heat_fault = heat_control_keep_warm_step(&status);
		app_control_sync_diag();
		if (heat_fault != FAULT_NONE) {
			app_control_report_heat_fault(heat_fault);
		}
		break;

	default:
		treatment_done_pending = false;
		subsec_ms = 0U;
		heat_control_stop();
		mist_service_set_desired(false, MIST_LEVEL_UI_OFF);
		fan_control_stop();
		app_control_sync_diag();
		break;
	}
}

static void app_run_safety_phase(void)
{
	struct safety_result result = safety_service_poll();

	if (result.fault != FAULT_NONE) {
		app_event_t evt = {
			.type = APP_EVT_FAULT,
			.data.fault = result.fault,
		};

		(void)app_event_submit(&evt);
	} else if (result.pause_requested) {
		app_event_t evt = {
			.type = APP_EVT_PAUSE,
			.data.pause_reason = (uint8_t)result.pause_reason,
		};

		if (app_event_submit(&evt) != 0) {
			LOG_WRN("event queue full, drop APP_EVT_PAUSE");
		}
	} else if (result.resume_requested) {
		app_submit_simple_event(APP_EVT_RESUME);
	}
}

static void app_run_telemetry_phase(void)
{
	(void)telemetry_service_publish_now();
}

void app_runtime_start(void)
{
	uint32_t now_ms = runtime_now_ms();

	memset(&pending_start, 0, sizeof(pending_start));
	memset(&maintenance_ctx, 0, sizeof(maintenance_ctx));
	maintenance_pa5_limited = false;
	treatment_official_started = false;
	preheat_ready_pending = false;
	debug_release_hold = false;
	fault_resume_session = false;
	pending_pause_reason = SAFETY_PAUSE_NONE;

	app_context_set_state(TREATMENT_STATE_SELF_TEST);
	self_test_state.active = true;
	self_test_state.deadline_ms = now_ms + APP_SELF_TEST_MS;

	loop_sched.next_sensor_ms = now_ms;
	loop_sched.next_safety_ms = now_ms;
	loop_sched.next_control_ms = now_ms;
	loop_sched.next_telemetry_ms = now_ms;
	loop_sched.next_debug_ms = now_ms;
}

void app_loop_step(void)
{
	uint32_t now_ms = runtime_now_ms();

	runtime_watchdog_feed();

	/* 1. 高频非阻塞通信、调试与异步状态机 */
	host_comm_poll();
	mist_service_poll();
	app_debug_poll();
	app_self_test_poll(now_ms);
	app_pending_start_poll(now_ms);
	app_events_drain();

	/* 2. 确定性周期控制流水线：采样 -> 安全 -> 立即落状态 -> 控制 -> 立即落状态 */
	if ((int32_t)(now_ms - loop_sched.next_sensor_ms) >= 0) {
		app_run_sensor_phase();
		loop_sched.next_sensor_ms = now_ms + APP_SENSOR_PERIOD_MS;
	}

	if ((int32_t)(now_ms - loop_sched.next_safety_ms) >= 0) {
		app_run_safety_phase();
		app_events_drain();
		loop_sched.next_safety_ms = now_ms + APP_SAFETY_PERIOD_MS;
	}

	if ((int32_t)(now_ms - loop_sched.next_control_ms) >= 0) {
		app_run_control_phase();
		app_events_drain();
		loop_sched.next_control_ms = now_ms + APP_CONTROL_PERIOD_MS;
	}

	/* 3. 遥测上报与 SWD 调试快照发布 */
	if ((int32_t)(now_ms - loop_sched.next_telemetry_ms) >= 0) {
		app_run_telemetry_phase();
		loop_sched.next_telemetry_ms = now_ms + APP_TELEMETRY_PERIOD_MS;
	}

	if ((int32_t)(now_ms - loop_sched.next_debug_ms) >= 0) {
		debug_service_publish();
		loop_sched.next_debug_ms = now_ms + APP_DEBUG_PUBLISH_PERIOD_MS;
	}

	/* 4. 后台非阻塞 I/O：EEPROM 写状态机、串口发送推进、调试日志排空 */
	settings_store_poll();
	(void)host_comm_tx_poll();
	platform_log_poll();
}

bool app_loop_has_immediate_work(void)
{
	return host_comm_service_rx_pending() ||
	       mist_service_has_pending_work() ||
	       (app_event_pending_count() > 0U) ||
	       platform_log_has_pending() ||
	       (host_comm_tx_has_pending() && !host_comm_service_tx_busy());
}
