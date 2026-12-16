#include <services/mist/mist_water_filter.h>
#include <assert.h>
#include <stdio.h>
#define TEST_RUNTIME_CLOCK
#include <src/safety/safety_service.c>
#include <src/state_machine/treatment_sm.h>

uint32_t test_runtime_ms;
static telemetry_status_t current;
static bool heartbeat;
static unsigned stops;
void app_context_get_status(telemetry_status_t *s) { *s = current; }
void app_context_set_fault(fault_code_t f) { current.fault = f; }
bool app_context_heartbeat_alive(uint32_t ms) { (void)ms; return heartbeat; }
int heat_control_stop(void) { ++stops; return 0; }
void heat_control_reset_posture(void) {}
int fan_control_stop(void) { return 0; }
int mist_service_request_stop(void) { return 0; }
void platform_log(const char *level, const char *format, ...) { (void)level; (void)format; }

static void reset(void)
{
    memset(&safety_cover_state, 0, sizeof(safety_cover_state));
    memset(&safety_log_state, 0, sizeof(safety_log_state));
    memset(&current, 0, sizeof(current));
    safety_service_init();
    current.state = TREATMENT_STATE_RUNNING_HOT;
    current.config.mode = TREATMENT_MODE_HOT;
    current.remaining_sec = 123;
    current.sensors.cover_closed = true;
    current.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = 320;
    current.mist.online = true;
    heartbeat = true;
    stops = 0;
    test_runtime_ms = 0;
    assert(!safety_service_poll().resume_requested);
}

static void cover(bool closed)
{
    current.sensors.cover_closed = closed;
    (void)safety_service_poll();
    test_runtime_ms += APP_COVER_DEBOUNCE_MS;
}

static void test_refill_retries_and_keeps_time(void)
{
    reset();
    current.mist.low_water = true;
    current.mist.safety_locked = true;
    assert(safety_service_poll().pause_requested);
    assert(stops > 0);
    current.state = TREATMENT_STATE_PAUSED;
    cover(false);
    current.mist.low_water = false;
    current.mist.safety_locked = false;
    assert(!safety_service_poll().resume_requested);
    cover(true);
    /* Simulate an event not being delivered/accepted: recovery must retry. */
    assert(safety_service_poll().resume_requested);
    assert(safety_service_poll().resume_requested);
    current.mist.safety_locked = true;
    assert(!safety_service_poll().resume_requested);
    current.mist.safety_locked = false;
    heartbeat = false;
    assert(!safety_service_poll().resume_requested);
    heartbeat = true;
    current.mist.online = false;
    assert(!safety_service_poll().resume_requested);
    current.mist.online = true;
    assert(safety_service_poll().resume_requested);
    app_event_t evt = { .type = APP_EVT_RESUME };
    bool accepted;
    current.state = treatment_sm_handle_event(current.state, &evt, &current, &accepted);
    assert(accepted && current.state == TREATMENT_STATE_RUNNING_HOT);
    assert(current.remaining_sec == 123);
    safety_service_acknowledge_resume();
    current.state = TREATMENT_STATE_PAUSED; /* A later manual pause must stay paused. */
    assert(!safety_service_poll().resume_requested);
}

static void test_cover_and_low_water_together(void)
{
    reset();
    cover(false);
    current.mist.low_water = true;
    assert(safety_service_poll().pause_requested);
    assert(safety_cover_state.mist_low_water_pause_latched);
    current.state = TREATMENT_STATE_PAUSED;
    cover(true);
    assert(!safety_service_poll().resume_requested);
    current.mist.low_water = false;
    assert(safety_service_poll().resume_requested);
    current.sensors.ntc_open[BOARD_NTC_KETTLE] = true;
    struct safety_result result = safety_service_poll();
    assert(!result.resume_requested && result.fault == FAULT_SENSOR_NTC_OPEN);
}

static void test_cover_alone_requires_manual_resume(void)
{
    reset();
    cover(false);
    assert(safety_service_poll().pause_requested);
    current.state = TREATMENT_STATE_PAUSED;
    cover(true);
    assert(!safety_service_poll().resume_requested);
    assert(!safety_service_poll().resume_requested);
    assert(safety_cover_state.cover_pause_latched);

    app_event_t evt = { .type = APP_EVT_RESUME };
    bool accepted;
    current.state = treatment_sm_handle_event(current.state, &evt, &current, &accepted);
    assert(accepted && current.state == TREATMENT_STATE_RUNNING_HOT);
    assert(current.remaining_sec == 123);
    safety_service_acknowledge_resume();
    assert(!safety_cover_state.cover_pause_latched);
}

static void test_qualified_water_pauses_and_resumes(void)
{
    reset();
    mist_water_filter_t filter = {0};
    const uint32_t low_ms = APP_MIST_LOW_WATER_CONFIRM_MS;
    const uint32_t ok_ms = APP_MIST_WATER_RESTORE_MS;
    current.mist.low_water = mist_water_filter_report(&filter, true, test_runtime_ms);
    assert(!safety_service_poll().pause_requested);
    test_runtime_ms = low_ms - 1U;
    current.mist.low_water = mist_water_filter_report(&filter, true, test_runtime_ms);
    assert(!safety_service_poll().pause_requested);
    test_runtime_ms = low_ms;
    current.mist.low_water = mist_water_filter_report(&filter, true, test_runtime_ms);
    struct safety_result r = safety_service_poll();
    assert(r.pause_requested && r.pause_reason == SAFETY_PAUSE_MIST_LOW_WATER);
    current.state = TREATMENT_STATE_PAUSED;
    current.mist.low_water = mist_water_filter_report(&filter, false, test_runtime_ms);
    assert(!safety_service_poll().resume_requested);
    test_runtime_ms = low_ms + ok_ms - 1U;
    current.mist.low_water = mist_water_filter_report(&filter, false, test_runtime_ms);
    assert(!safety_service_poll().resume_requested);
    test_runtime_ms = low_ms + ok_ms;
    current.mist.low_water = mist_water_filter_report(&filter, false, test_runtime_ms);
    assert(safety_service_poll().resume_requested);
    assert(current.remaining_sec == 123);

    /* Verify pause_reason classification for heartbeat timeout and cover open. */
    reset();
    heartbeat = false;
    r = safety_service_poll();
    assert(r.pause_requested && r.pause_reason == SAFETY_PAUSE_HEARTBEAT_TIMEOUT);
    reset();
    cover(false);
    r = safety_service_poll();
    assert(r.pause_requested && r.pause_reason == SAFETY_PAUSE_COVER_OPEN);
}

static void test_keep_warm_and_done_safety_fixes(void)
{
    /* 1. Stopping from low-water PAUSED into KEEP_WARM must clear the auto-resume latch. */
    reset();
    current.mist.low_water = true;
    assert(safety_service_poll().pause_requested);
    current.state = TREATMENT_STATE_KEEP_WARM;
    current.mist.low_water = false;
    (void)safety_service_poll();
    /* Starting a later run and manually pausing must NOT auto-resume. */
    current.state = TREATMENT_STATE_PAUSED;
    assert(!safety_service_poll().resume_requested);

    /* 2. Low water while in READY must NOT arm auto-resume for a future manual pause. */
    reset();
    current.state = TREATMENT_STATE_READY;
    current.mist.low_water = true;
    (void)safety_service_poll();
    current.mist.low_water = false;
    current.state = TREATMENT_STATE_PAUSED;
    assert(!safety_service_poll().resume_requested);

    /* 3. Over-temp & NTC open protection must remain active in DONE (maintenance allowed in DONE). */
    reset();
    current.state = TREATMENT_STATE_DONE;
    current.sensors.ntc_deci_c[BOARD_NTC_OUTLET2] = APP_OUTLET1_OVER_TEMP_FAULT_DECI_C;
    assert(safety_service_poll().fault == FAULT_OVER_TEMP);

    /* 4. If APP_EVT_FAULT was dropped (fault set, state not yet FAULT), poll must retry reporting it. */
    assert(current.fault == FAULT_OVER_TEMP && current.state == TREATMENT_STATE_DONE);
    assert(safety_service_poll().fault == FAULT_OVER_TEMP);
    current.state = TREATMENT_STATE_FAULT;
    assert(safety_service_poll().fault == FAULT_NONE);

    /* 5. Dual-outlet protection: PB11 (OUTLET1) over-temp also raises FAULT_OVER_TEMP when PB12 is cool. */
    reset();
    current.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = APP_OUTLET_OVER_TEMP_FAULT_DECI_C;
    current.sensors.ntc_deci_c[BOARD_NTC_OUTLET2] = 320;
    assert(safety_service_poll().fault == FAULT_OVER_TEMP);

    /* 6. Transient mist UART failures below threshold do not fault; reaching threshold raises offline fault. */
    reset();
    current.mist.online = false;
    current.mist.consecutive_failures = APP_MIST_OFFLINE_FAILURE_THRESHOLD - 1U;
    assert(safety_service_poll().fault == FAULT_NONE);
    current.mist.consecutive_failures = APP_MIST_OFFLINE_FAILURE_THRESHOLD;
    assert(safety_service_poll().fault == FAULT_MIST_BOARD_OFFLINE);
}

static void test_fan_stall_and_rpm_blockage_protection(void)
{
    /* 1. PA4 fan stall protection: 3s startup grace + 3s debounce. */
    reset();
    current.fan_diag.output_percent = FAN_LEVEL_MID_PERCENT;
    current.sensors.fan_rpm = 0;
    for (uint32_t t = 0; t < APP_FAN_STARTUP_GRACE_MS + APP_FAN_STALL_DEBOUNCE_MS; t += 100) {
        test_runtime_ms = t;
        assert(safety_service_poll().fault == FAULT_NONE);
    }
    test_runtime_ms = APP_FAN_STARTUP_GRACE_MS + APP_FAN_STALL_DEBOUNCE_MS;
    assert(safety_service_poll().fault == FAULT_FAN_STALL);
    assert(stops > 0);

    /* 2. Hot-mist & dry eye-cup normal RPM across LOW/MID/HIGH never false-alarms. */
    reset();
    const uint8_t pwms[3] = { FAN_LEVEL_LOW_PERCENT, FAN_LEVEL_MID_PERCENT, FAN_LEVEL_HIGH_PERCENT };
    const uint16_t eye_rpms[3] = { 3360U, 3875U, 4305U };
    uint32_t t = 0;
    for (int i = 0; i < 3; ++i) {
        current.fan_diag.output_percent = pwms[i];
        current.sensors.fan_rpm = eye_rpms[i];
        for (int k = 0; k < 200; ++k) {
            test_runtime_ms = t;
            assert(safety_service_poll().fault == FAULT_NONE);
            t += 100;
        }
    }

    /* 3. Blocked RPM at MID (4189 >= 4125) triggers FAULT_OUTLET_BLOCKED after 5s startup blank + 8s debounce. */
    reset();
    current.fan_diag.output_percent = FAN_LEVEL_MID_PERCENT;
    current.sensors.fan_rpm = 4189U;
    for (uint32_t ms = 0; ms < APP_FAN_BLOCK_STEP_BLANK_MS + APP_FAN_BLOCK_RPM_DEBOUNCE_MS; ms += 100) {
        test_runtime_ms = ms;
        assert(safety_service_poll().fault == FAULT_NONE);
    }
    test_runtime_ms = APP_FAN_BLOCK_STEP_BLANK_MS + APP_FAN_BLOCK_RPM_DEBOUNCE_MS;
    assert(safety_service_poll().fault == FAULT_OUTLET_BLOCKED);
    assert(stops > 0);

    /* 4. Downshift coast-down (40% -> 35%) is blanked for 5s and does not false-alarm. */
    reset();
    current.fan_diag.output_percent = FAN_LEVEL_HIGH_PERCENT;
    current.sensors.fan_rpm = 4300U;
    for (uint32_t ms = 0; ms <= 8000; ms += 100) {
        test_runtime_ms = ms;
        assert(safety_service_poll().fault == FAULT_NONE);
    }
    current.fan_diag.output_percent = FAN_LEVEL_MID_PERCENT;
    for (uint32_t dt = 0; dt < 4500; dt += 100) {
        test_runtime_ms = 8100 + dt;
        current.sensors.fan_rpm = 4180U; /* Still coasting above MID threshold 4125 */
        assert(safety_service_poll().fault == FAULT_NONE);
    }
    current.sensors.fan_rpm = 3865U; /* Settled at MID hot-mist eye-cup RPM */
    for (uint32_t dt = 4500; dt <= 15000; dt += 100) {
        test_runtime_ms = 8100 + dt;
        assert(safety_service_poll().fault == FAULT_NONE);
    }

    /* 5. Active fan_boost over-temp cooling sawtooth (from 12144.csv) must NEVER false-alarm. */
    reset();
    for (uint32_t s = 0; s < 30; ++s) {
        current.fan_diag.output_percent = (s % 2U == 0U) ? 36U : 40U;
        current.fan_diag.boost_permille = (uint16_t)((current.fan_diag.output_percent - 35U) * 10U);
        current.sensors.fan_rpm = 4265U; /* Coasting high during boost oscillation */
        for (uint32_t sub = 0; sub < 1000; sub += 100) {
            test_runtime_ms = s * 1000U + sub;
            assert(safety_service_poll().fault == FAULT_NONE);
        }
    }
    /* After boost finishes back to 35%, 5s blanking protects coast-down before steady eye-cup RPM. */
    current.fan_diag.output_percent = FAN_LEVEL_MID_PERCENT;
    current.fan_diag.boost_permille = 0U;
    for (uint32_t dt = 0; dt < 4500; dt += 100) {
        test_runtime_ms = 30000U + dt;
        current.sensors.fan_rpm = 4190U;
        assert(safety_service_poll().fault == FAULT_NONE);
    }
    current.sensors.fan_rpm = 3865U;
    for (uint32_t dt = 4500; dt <= 15000; dt += 100) {
        test_runtime_ms = 30000U + dt;
        assert(safety_service_poll().fault == FAULT_NONE);
    }

    /* 6. Unboosted high-PWM interpolation (45% -> threshold 5140 RPM) still catches real blockage. */
    reset();
    current.fan_diag.output_percent = 45U;
    current.fan_diag.boost_permille = 0U;
    current.sensors.fan_rpm = 4850U;
    for (uint32_t ms = 0; ms <= 15000; ms += 100) {
        test_runtime_ms = ms;
        assert(safety_service_poll().fault == FAULT_NONE);
    }
    current.sensors.fan_rpm = 5200U;
    for (uint32_t dt = 100; dt < APP_FAN_BLOCK_RPM_DEBOUNCE_MS; dt += 100) {
        test_runtime_ms = 15000 + dt;
        assert(safety_service_poll().fault == FAULT_NONE);
    }
    test_runtime_ms = 15000 + APP_FAN_BLOCK_RPM_DEBOUNCE_MS + 100;
    assert(safety_service_poll().fault == FAULT_OUTLET_BLOCKED);

    /* 7. Maintenance mode bypasses stall/blockage so guided RPM calibration can run uninterrupted. */
    reset();
    current.maintenance.active = true;
    current.fan_diag.output_percent = FAN_LEVEL_HIGH_PERCENT;
    current.sensors.fan_rpm = 4721U;
    for (uint32_t ms = 0; ms <= 20000; ms += 200) {
        test_runtime_ms = ms;
        assert(safety_service_poll().fault == FAULT_NONE);
    }
}

static void test_thermal_backup_water_blockage(void)
{
    /* 1. Cold ambient capture -> stagnant PB11 + hot PA5 triggers backup FAULT_OUTLET_BLOCKED even with normal RPM. */
    reset();
    current.state = TREATMENT_STATE_READY;
    current.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = 220;
    current.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = 230;
    test_runtime_ms = 0;
    assert(safety_service_poll().fault == FAULT_NONE);

    current.state = TREATMENT_STATE_RUNNING_HOT;
    current.config.target_temp_deci_c = 420;
    current.config.air_level = AIR_LEVEL_MID;
    current.config.mist_level = MIST_LEVEL_UI_MID;
    current.fan_diag.output_percent = FAN_LEVEL_MID_PERCENT;
    current.sensors.fan_rpm = 3810U; /* Normal eye-cup RPM so RPM detector does not fire */
    current.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = 898;
    current.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = 238;

    fault_code_t got = FAULT_NONE;
    uint32_t trig_ms = 0;
    for (uint32_t ms = 1000; ms <= 100000; ms += 1000) {
        test_runtime_ms = ms;
        struct safety_result r = safety_service_poll();
        if (r.fault != FAULT_NONE) {
            got = r.fault;
            trig_ms = ms;
            break;
        }
    }
    assert(got == FAULT_OUTLET_BLOCKED);
    assert(trig_ms >= APP_THERMAL_BLOCK_MIN_HOT_MS + APP_THERMAL_BLOCK_DEBOUNCE_MS);
    assert(trig_ms <= APP_THERMAL_BLOCK_MIN_HOT_MS + APP_THERMAL_BLOCK_DEBOUNCE_MS + 2000U);

    /* 2. Normal winter heating where PB11 rises steadily (+3.0C / 20s) must never trigger backup blockage. */
    reset();
    current.state = TREATMENT_STATE_READY;
    current.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = 160;
    current.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = 170;
    test_runtime_ms = 0;
    assert(safety_service_poll().fault == FAULT_NONE);

    current.state = TREATMENT_STATE_RUNNING_HOT;
    current.config.target_temp_deci_c = 420;
    current.config.air_level = AIR_LEVEL_MID;
    current.config.mist_level = MIST_LEVEL_UI_MID;
    current.fan_diag.output_percent = FAN_LEVEL_MID_PERCENT;
    current.sensors.fan_rpm = 3710U;
    current.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = 840;
    for (uint32_t s = 1; s <= 150; ++s) {
        test_runtime_ms = s * 1000U;
        current.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = (int16_t)(160 + (s * 260) / 150);
        assert(safety_service_poll().fault == FAULT_NONE);
    }
    /* 3. Disconnected outlet NTC reading -40.0C must trigger FAULT_SENSOR_NTC_OPEN (never FAULT_OUTLET_BLOCKED). */
    reset();
    current.state = TREATMENT_STATE_READY;
    current.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = -400;
    assert(safety_service_poll().fault == FAULT_SENSOR_NTC_OPEN);
    assert(stops > 0);
}

int main(void)
{
    test_qualified_water_pauses_and_resumes();
    test_refill_retries_and_keeps_time();
    test_cover_and_low_water_together();
    test_cover_alone_requires_manual_resume();
    test_keep_warm_and_done_safety_fixes();
    test_fan_stall_and_rpm_blockage_protection();
    test_thermal_backup_water_blockage();
    puts("test_safety_recovery: PASS (refill auto-resume, cover manual-resume, debounce, fan stall, RPM & thermal blockage)");
    return 0;
}
