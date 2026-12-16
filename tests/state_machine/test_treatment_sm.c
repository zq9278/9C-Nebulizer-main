#include <assert.h>
#include <string.h>
#include <stdio.h>

#include <nebulizer/app_config.h>
#include <platform/board_ids.h>
#include <src/state_machine/treatment_sm.h>

static telemetry_status_t startable_status(treatment_mode_t mode, int16_t outlet_deci_c)
{
	telemetry_status_t status = { 0 };

	status.state = TREATMENT_STATE_READY;
	status.config.mode = mode;
	status.mist.online = true;
	status.sensors.cover_closed = true;
	status.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = outlet_deci_c;
	return status;
}

static void treatment_sm_test_start_requires_mist_online(void)
{
	app_event_t evt = { .type = APP_EVT_START };
	telemetry_status_t status = { 0 };
	bool accepted = false;

	status.state = TREATMENT_STATE_READY;
	status.config.mode = TREATMENT_MODE_HOT;
	status.mist.online = false;

	assert((treatment_sm_handle_event(status.state, &evt, &status, &accepted)) == (TREATMENT_STATE_READY));
	assert(!(accepted));
}

static void treatment_sm_test_hot_start_below_threshold_enters_preheat(void)
{
	app_event_t evt = { .type = APP_EVT_START };
	telemetry_status_t status = startable_status(
		TREATMENT_MODE_HOT, APP_HEAT_FULL_POWER_BELOW_DECI_C - 1);
	bool accepted = false;

	assert((treatment_sm_handle_event(status.state, &evt, &status, &accepted)) == (TREATMENT_STATE_PREHEATING));
	assert(accepted);
}

static void treatment_sm_test_hot_start_at_threshold_enters_treatment(void)
{
	app_event_t evt = { .type = APP_EVT_START };
	telemetry_status_t status = startable_status(
		TREATMENT_MODE_HOT, APP_HEAT_FULL_POWER_BELOW_DECI_C);
	bool accepted = false;

	assert((treatment_sm_handle_event(status.state, &evt, &status, &accepted)) == (TREATMENT_STATE_RUNNING_HOT));
	assert(accepted);
}

static void treatment_sm_test_preheat_ready_enters_hot_treatment(void)
{
	app_event_t evt = { .type = APP_EVT_PREHEAT_READY };
	telemetry_status_t status = startable_status(
		TREATMENT_MODE_HOT, APP_HEAT_FULL_POWER_BELOW_DECI_C);
	bool accepted = false;

	status.state = TREATMENT_STATE_PREHEATING;
	assert((treatment_sm_handle_event(status.state, &evt, &status, &accepted)) == (TREATMENT_STATE_RUNNING_HOT));
	assert(accepted);

	/* Even if dry-air outlet PB11 is still below 30.0C, PA5 >= 65.0C exits preheat and turns mist on. */
	status = startable_status(TREATMENT_MODE_HOT, 250);
	status.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = APP_HEAT_PREHEAT_POT_READY_DECI_C;
	status.state = TREATMENT_STATE_PREHEATING;
	assert(treatment_sm_handle_event(status.state, &evt, &status, &accepted) == TREATMENT_STATE_RUNNING_HOT);
	assert(accepted);

	/* Hot start after keep-warm (PA5 >= 65.0C) enters RUNNING_HOT directly without dry-air stall. */
	app_event_t start_evt = { .type = APP_EVT_START };
	status.state = TREATMENT_STATE_READY;
	assert(treatment_sm_handle_event(status.state, &start_evt, &status, &accepted) == TREATMENT_STATE_RUNNING_HOT);
	assert(accepted);
}

static void treatment_sm_test_cold_start_skips_preheat(void)
{
	app_event_t evt = { .type = APP_EVT_START };
	telemetry_status_t status = startable_status(TREATMENT_MODE_COLD, 0);
	bool accepted = false;

	assert((treatment_sm_handle_event(status.state, &evt, &status, &accepted)) == (TREATMENT_STATE_RUNNING_COLD));
	assert(accepted);
}



static void treatment_sm_test_stop_done_and_fault_invariants(void)
{
	bool accepted = false;
	telemetry_status_t status = startable_status(TREATMENT_MODE_HOT, 350);
	app_event_t evt;

	/* STOP in FAULT must be rejected; only FAULT_CLEAR exits FAULT. */
	status.state = TREATMENT_STATE_FAULT;
	status.fault = FAULT_OVER_TEMP;
	evt.type = APP_EVT_STOP;
	assert(treatment_sm_handle_event(status.state, &evt, &status, &accepted) == TREATMENT_STATE_FAULT);
	assert(!accepted);

	/* FAULT_CLEAR with keep_warm enters KEEP_WARM for non-blockage faults. */
	status.config.keep_warm_enabled = true;
	evt.type = APP_EVT_FAULT_CLEAR;
	assert(treatment_sm_handle_event(status.state, &evt, &status, &accepted) == TREATMENT_STATE_KEEP_WARM);
	assert(accepted);

	/* FAULT_OUTLET_BLOCKED with remaining_sec > 0 enters PAUSED on FAULT_CLEAR (even if keep_warm is enabled!),
	 * waiting for user RESUME; if remaining_sec == 0, falls back to KEEP_WARM / READY. */
	status.state = TREATMENT_STATE_FAULT;
	status.fault = FAULT_OUTLET_BLOCKED;
	status.remaining_sec = 331U;
	status.config.keep_warm_enabled = true;
	assert(treatment_sm_handle_event(status.state, &evt, &status, &accepted) == TREATMENT_STATE_PAUSED);
	assert(accepted);
	status.config.keep_warm_enabled = false;
	assert(treatment_sm_handle_event(status.state, &evt, &status, &accepted) == TREATMENT_STATE_PAUSED);
	assert(accepted);
	status.remaining_sec = 0U;
	assert(treatment_sm_handle_event(status.state, &evt, &status, &accepted) == TREATMENT_STATE_READY);
	assert(accepted);
	status.config.keep_warm_enabled = true;
	assert(treatment_sm_handle_event(status.state, &evt, &status, &accepted) == TREATMENT_STATE_KEEP_WARM);
	assert(accepted);

	/* STOP from RUNNING_HOT with keep_warm enters KEEP_WARM. */
	status.fault = FAULT_NONE;
	status.state = TREATMENT_STATE_RUNNING_HOT;
	evt.type = APP_EVT_STOP;
	assert(treatment_sm_handle_event(status.state, &evt, &status, &accepted) == TREATMENT_STATE_KEEP_WARM);
	assert(accepted);

	/* TREATMENT_DONE in RUNNING_HOT with keep_warm enters KEEP_WARM; in FAULT/PAUSED rejected. */
	evt.type = APP_EVT_TREATMENT_DONE;
	assert(treatment_sm_handle_event(TREATMENT_STATE_RUNNING_HOT, &evt, &status, &accepted) == TREATMENT_STATE_KEEP_WARM);
	assert(accepted);
	status.config.keep_warm_enabled = false;
	assert(treatment_sm_handle_event(TREATMENT_STATE_RUNNING_HOT, &evt, &status, &accepted) == TREATMENT_STATE_DONE);
	assert(accepted);
	assert(treatment_sm_handle_event(TREATMENT_STATE_PAUSED, &evt, &status, &accepted) == TREATMENT_STATE_PAUSED);
	assert(!accepted);
	status.fault = FAULT_OVER_TEMP;
	assert(treatment_sm_handle_event(TREATMENT_STATE_FAULT, &evt, &status, &accepted) == TREATMENT_STATE_FAULT);
	assert(!accepted);

	/* Disconnected outlet NTC (-40.0C or ntc_open) blocks both HOT and COLD start & resume. */
	status = startable_status(TREATMENT_MODE_HOT, -400);
	evt.type = APP_EVT_START;
	assert(treatment_sm_handle_event(TREATMENT_STATE_READY, &evt, &status, &accepted) == TREATMENT_STATE_READY);
	assert(!accepted);
	status.config.mode = TREATMENT_MODE_COLD;
	assert(treatment_sm_handle_event(TREATMENT_STATE_READY, &evt, &status, &accepted) == TREATMENT_STATE_READY);
	assert(!accepted);
	status = startable_status(TREATMENT_MODE_HOT, 250);
	status.sensors.ntc_open[BOARD_NTC_OUTLET2] = true;
	evt.type = APP_EVT_RESUME;
	assert(treatment_sm_handle_event(TREATMENT_STATE_PAUSED, &evt, &status, &accepted) == TREATMENT_STATE_PAUSED);
	assert(!accepted);
}

int main(void)
{
    treatment_sm_test_start_requires_mist_online();
    treatment_sm_test_hot_start_below_threshold_enters_preheat();
    treatment_sm_test_hot_start_at_threshold_enters_treatment();
    treatment_sm_test_preheat_ready_enters_hot_treatment();
    treatment_sm_test_cold_start_skips_preheat();
    treatment_sm_test_stop_done_and_fault_invariants();
    puts("test_treatment_sm: PASS");
    return 0;
}
