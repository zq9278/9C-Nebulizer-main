#include "app_context.h"
#include <services/debug/debug_service.h>

#include <string.h>

#include <nebulizer/app_config.h>
#include <services/storage/settings_defaults.h>
#include <platform/runtime.h>

/*
 * app_context 是裸机主循环内的唯一全局状态仓库。
 * 所有读写均在主循环线程上下文串行执行，无需互斥锁。
 */
struct app_context_store {
	telemetry_status_t status;
	uint32_t heartbeat_deadline_ms;
};

static struct app_context_store app_ctx;

int app_context_init(void)
{
	memset(&app_ctx.status, 0, sizeof(app_ctx.status));
	settings_defaults_get(&app_ctx.status.config);
	app_ctx.status.state = TREATMENT_STATE_BOOT;
	app_ctx.status.remaining_sec = app_ctx.status.config.duration_sec;
	app_ctx.status.heartbeat_ok = true;
	app_ctx.heartbeat_deadline_ms = runtime_now_ms() + APP_HOST_HEARTBEAT_TIMEOUT_MS;
	return 0;
}

void app_context_get_status(telemetry_status_t *status)
{
	*status = app_ctx.status;
}

void app_context_get_config(treatment_config_t *config)
{
	*config = app_ctx.status.config;
}

void app_context_set_config(const treatment_config_t *config)
{
	app_ctx.status.config = *config;
}

void app_context_set_state(treatment_state_t state)
{
	app_ctx.status.state = state;
}

treatment_state_t app_context_get_state(void)
{
	return app_ctx.status.state;
}

void app_context_set_sensor_snapshot(const sensor_snapshot_t *snapshot)
{
	app_ctx.status.sensors = *snapshot;
}

void app_context_set_mist_status(const mist_board_status_t *status)
{
	app_ctx.status.mist = *status;
}

void app_context_set_heat_pid(const pid_params_t *pid)
{
	app_ctx.status.heat_pid = *pid;
}

void app_context_set_preheat_pid(const pid_params_t *pid)
{
	app_ctx.status.preheat_pid = *pid;
}

void app_context_set_heat_diag(const heat_control_diag_t *diag)
{
	app_ctx.status.heat_diag = *diag;
}

void app_context_set_fan_pid(const pid_params_t *pid)
{
	app_ctx.status.fan_pid = *pid;
}

void app_context_set_fan_diag(const fan_control_diag_t *diag)
{
	app_ctx.status.fan_diag = *diag;
}

void app_context_set_maintenance(const maintenance_control_t *maintenance)
{
	app_ctx.status.maintenance = *maintenance;
}

void app_context_set_fault(fault_code_t fault)
{
	app_ctx.status.fault = fault;
}

fault_code_t app_context_get_fault(void)
{
	return app_ctx.status.fault;
}

bool app_context_clear_fault(void)
{
	bool cleared = (app_ctx.status.fault != FAULT_NONE);
	if (cleared) {
		app_ctx.status.fault = FAULT_NONE;
	}
	return cleared;
}

void app_context_set_remaining_sec(uint32_t remaining_sec)
{
	app_ctx.status.remaining_sec = remaining_sec;
}

uint32_t app_context_get_remaining_sec(void)
{
	return app_ctx.status.remaining_sec;
}

void app_context_heartbeat_touch(void)
{
	app_ctx.heartbeat_deadline_ms = runtime_now_ms() + APP_HOST_HEARTBEAT_TIMEOUT_MS;
	app_ctx.status.heartbeat_ok = true;
}

bool app_context_heartbeat_alive(uint32_t now_ms)
{
	bool alive = (int32_t)(app_ctx.heartbeat_deadline_ms - now_ms) > 0;
	if (debug_service_owned()) {
		alive = debug_service_alive(now_ms);
	}
	app_ctx.status.heartbeat_ok = alive;
	return alive;
}
