/* Execute the real bare-metal command & loop path with simulated actuators and clock. */
#include <assert.h>
#include <stdio.h>
#include <platform/util.h>
#define TEST_RUNTIME_CLOCK
#define DEBUG_SERVICE_TEST
#define NEBULIZER_BOOT_LAYOUT 1
#include <platform/runtime.h>
#include <src/app/app_context.c>
#include <services/debug/debug_service.c>
#include <src/app/app_tasks.c>

uint32_t test_runtime_ms;
static unsigned serial_acks, serial_reads, saves, otp_begins, otp_ends;
static uint8_t serial_error;
static uint16_t heat_output;
static pid_params_t actual_heat, actual_preheat, actual_fan;
static bool reset_drops_cover;
static unsigned boot_requests;
static bool mist_running, preheat_ready_seen;
static mist_level_t mist_level;
static uint8_t last_uart_treatment_evt;
static unsigned uart_treatment_evt_count;

void platform_enter_boot(uint16_t frame) { (void)frame; boot_requests++; }
void platform_log(const char *level, const char *format, ...) { (void)level; (void)format; }
void platform_log_poll(void) {}
bool platform_log_has_pending(void) { return false; }
int host_comm_service_send_ack(uint16_t frame, uint8_t cmd, bool ok, uint8_t error)
{ (void)frame; (void)cmd; (void)ok; serial_acks++; serial_error = error; return 0; }
#define SEND(name, type) int host_comm_service_send_##name(const type *value) { (void)value; serial_reads++; return 0; }
SEND(status, telemetry_status_t) SEND(runtime, telemetry_status_t) SEND(config, treatment_config_t)
SEND(pid, pid_params_t) SEND(preheat_pid, pid_params_t) SEND(fan_pid, pid_params_t)
SEND(maintenance, maintenance_control_t)
int host_comm_service_send_treatment_event(uint8_t id, const telemetry_status_t *s)
{ (void)s; last_uart_treatment_evt = id; uart_treatment_evt_count++; return 0; }
bool host_comm_service_rx_pending(void) { return false; }
bool host_comm_service_tx_busy(void) { return false; }
bool host_comm_tx_has_pending(void) { return false; }
int host_comm_tx_poll(void) { return -EAGAIN; }
void host_comm_poll(void) {}
int fan_control_set_level(air_level_t level) { (void)level; return 0; }
int fan_control_stop(void) { return 0; }
int mist_service_set_desired(bool run, mist_level_t level)
{ mist_running = run; mist_level = level; return 0; }
int mist_service_request_stop(void) { mist_running = false; return 0; }
int mist_service_otp_reset_begin(void)
{ otp_begins++; if (reset_drops_cover) app_ctx.status.sensors.cover_closed = false; return 0; }
int mist_service_otp_reset_end(void) { otp_ends++; return 0; }
int mist_service_trigger_otp_reset(void) { return 0; }
void mist_service_poll(void) {}
bool mist_service_has_pending_work(void) { return false; }
int heat_control_stop(void) { heat_output = 0; return 0; }
int heat_control_manual_stop(void) { heat_output = 0; return 0; }
int heat_control_manual_set(uint16_t output) { heat_output = output; return 0; }
#define PID(name, var) int name##_set_pid(const pid_params_t *p) { var = *p; return 0; } \
    void name##_get_pid(pid_params_t *p) { *p = var; }
PID(heat_control, actual_heat) PID(fan_control, actual_fan)
int heat_control_set_preheat_pid(const pid_params_t *p) { actual_preheat = *p; return 0; }
void heat_control_get_preheat_pid(pid_params_t *p) { *p = actual_preheat; }
int settings_store_save_delayed(const treatment_config_t *c) { (void)c; saves++; return 0; }
void settings_store_poll(void) {}
#define SAVE(name) int settings_store_save_##name##_delayed(const pid_params_t *p) { (void)p; saves++; return 0; }
SAVE(pid) SAVE(preheat_pid) SAVE(fan_pid)
int settings_store_save_thermal_map_delayed(const heat_thermal_map_t *m) { (void)m; saves++; return 0; }
bool heat_control_take_thermal_map_dirty(heat_thermal_map_t *m) { (void)m; return false; }
void safety_service_enter_safe_state(fault_code_t f) { (void)f; heat_output = 0; mist_running = false; }
void safety_service_acknowledge_resume(void) {}
bool fault_manager_clear(void) { return app_context_clear_fault(); }
void fault_manager_raise(fault_code_t f) { app_context_set_fault(f); }
int app_event_submit(const app_event_t *e)
{ if (e->type == APP_EVT_PREHEAT_READY) preheat_ready_seen = true; return 0; }
int app_event_poll(app_event_t *e) { (void)e; return -EAGAIN; }
size_t app_event_pending_count(void) { return 0U; }
int sensor_service_sample(sensor_snapshot_t *s) { (void)s; return -EAGAIN; }
void heat_control_get_diag(heat_control_diag_t *d) { memset(d, 0, sizeof(*d)); }
void fan_control_get_diag(fan_control_diag_t *d) { memset(d, 0, sizeof(*d)); }
int fan_control_step(const telemetry_status_t *s) { (void)s; return 0; }
fault_code_t heat_control_step(const telemetry_status_t *s) { (void)s; return FAULT_NONE; }
fault_code_t heat_control_keep_warm_step(const telemetry_status_t *s) { (void)s; heat_output = 50; return FAULT_NONE; }
struct safety_result safety_service_poll(void) { return (struct safety_result){0}; }
int telemetry_service_publish_now(void) { return 0; }

static void reset(void)
{
    test_runtime_ms = 100;
    debug_service_init();
    app_context_init();
    app_runtime_start();
    self_test_state.active = false;
    app_ctx.status.state = TREATMENT_STATE_READY;
    app_ctx.status.sensors.cover_closed = true;
    app_ctx.status.sensors.ntc_deci_c[0] = 350;
    settings_defaults_get_pid(&app_ctx.status.heat_pid);
    settings_defaults_get_preheat_pid(&app_ctx.status.preheat_pid);
    settings_defaults_get_fan_pid(&app_ctx.status.fan_pid);
    app_ctx.status.mist.online = true;
    memset(&maintenance_ctx, 0, sizeof(maintenance_ctx));
    memset(&pending_start, 0, sizeof(pending_start));
    serial_acks = serial_reads = saves = otp_begins = otp_ends = heat_output = 0;
    serial_error = 0;
    reset_drops_cover = false;
    mist_running = preheat_ready_seen = false;
    mist_level = MIST_LEVEL_UI_OFF;
    preheat_ready_pending = false;
    last_uart_treatment_evt = 0;
    uart_treatment_evt_count = 0;
}

static void complete_pending_start(void)
{
    if (!pending_start.active) return;
    /* Keep SWD debug lease alive across the simulated 1000ms OTP pulse. */
    if (debug_service_owned()) {
        g_nebulizer_debug.heartbeat_counter++;
        (void)debug_service_alive(test_runtime_ms);
    }
    test_runtime_ms += APP_OTP_RESET_HIGH_MS;
    if (debug_service_owned()) {
        g_nebulizer_debug.heartbeat_counter++;
    }
    app_pending_start_poll(test_runtime_ms);
}

static void test_preheat_mist_off_and_treatment_auto_start(void)
{
    reset();
    app_ctx.status.config.mode = TREATMENT_MODE_HOT;
    app_ctx.status.config.keep_warm_enabled = false;
    app_ctx.status.config.mist_level = MIST_LEVEL_UI_HIGH;
    app_ctx.status.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = 299;
    host_cmd_event_t command = { .command_id = HOST_CMD_START };
    app_handle_host_command(&command);
    assert(pending_start.active && otp_begins == 1 && otp_ends == 0);
    complete_pending_start();
    assert(!pending_start.active && otp_ends == 1);
    assert(app_ctx.status.state == TREATMENT_STATE_PREHEATING);
    uint32_t remaining = app_context_get_remaining_sec();
    for (unsigned i = 0; i < 5; i++) {
        app_run_control_phase();
        assert(!mist_running && mist_level == MIST_LEVEL_UI_OFF);
        assert(app_ctx.status.config.mist_level == MIST_LEVEL_UI_HIGH);
        assert(app_context_get_remaining_sec() == remaining);
    }
    /* Editing treatment mist during preheat must not start it early. */
    command.command_id = HOST_CMD_SET_MIST_LEVEL;
    command.data_len = 1; command.data[0] = MIST_LEVEL_UI_MID;
    app_handle_host_command(&command);
    assert(!mist_running && app_ctx.status.config.mist_level == MIST_LEVEL_UI_MID);
    app_ctx.status.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = 300;
    app_run_control_phase();
    assert(preheat_ready_seen && !mist_running);
    app_event_t ready = { .type = APP_EVT_PREHEAT_READY };
    bool accepted = false;
    treatment_state_t next = treatment_sm_handle_event(app_ctx.status.state, &ready,
                                                       &app_ctx.status, &accepted);
    assert(accepted && next == TREATMENT_STATE_RUNNING_HOT);
    app_apply_state_transition(next);
    app_run_control_phase();
    assert(mist_running && mist_level == MIST_LEVEL_UI_MID);
    /* Setting mist to OFF during treatment must stop mist, not send START(OFF). */
    app_ctx.status.config.mist_level = MIST_LEVEL_UI_OFF;
    app_run_control_phase();
    assert(!mist_running && mist_level == MIST_LEVEL_UI_OFF);
    app_ctx.status.config.mist_level = MIST_LEVEL_UI_MID;
    app_run_control_phase();
    assert(mist_running && mist_level == MIST_LEVEL_UI_MID);
    command.command_id = HOST_CMD_PAUSE; command.data_len = 0;
    app_handle_host_command(&command);
    assert(app_ctx.status.state == TREATMENT_STATE_PAUSED && !mist_running);
    app_ctx.status.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = 299;
    command.command_id = HOST_CMD_RESUME;
    app_handle_host_command(&command);
    app_run_control_phase();
    assert(app_ctx.status.state == TREATMENT_STATE_PREHEATING && !mist_running);
    /* Cold treatment skips preheat and also starts mist automatically. */
    command.command_id = HOST_CMD_STOP; app_handle_host_command(&command);
    assert(!mist_running);
    app_ctx.status.config.mode = TREATMENT_MODE_COLD;
    command.command_id = HOST_CMD_START; app_handle_host_command(&command);
    complete_pending_start();
    app_run_control_phase();
    assert(app_ctx.status.state == TREATMENT_STATE_RUNNING_COLD);
    assert(mist_running && mist_level == MIST_LEVEL_UI_MID);
    command.command_id = HOST_CMD_STOP; app_handle_host_command(&command);
    assert(!mist_running);
    const treatment_state_t stopped[] = { TREATMENT_STATE_READY, TREATMENT_STATE_PAUSED,
        TREATMENT_STATE_KEEP_WARM, TREATMENT_STATE_DONE, TREATMENT_STATE_FAULT };
    for (unsigned i = 0; i < sizeof(stopped) / sizeof(stopped[0]); i++) {
        app_ctx.status.state = stopped[i]; mist_running = true;
        app_run_control_phase(); assert(!mist_running);
    }
}

static void test_nonblocking_otp_and_state_guards(void)
{
    reset();
    /* Starting from KEEP_WARM pauses heating during the 1s OTP window (no PA7 conflict). */
    app_ctx.status.config.keep_warm_enabled = true;
    app_ctx.status.state = TREATMENT_STATE_KEEP_WARM;
    heat_output = 50;
    host_cmd_event_t cmd = { .command_id = HOST_CMD_START };
    app_handle_host_command(&cmd);
    assert(pending_start.active && heat_output == 0 && otp_begins == 1 && otp_ends == 0);
    app_run_control_phase();
    assert(heat_output == 0); /* Keep-warm did not fight over PA7 during OTP reset! */

    /* STOP during the 1s OTP window aborts START cleanly and releases PA7. */
    cmd.command_id = HOST_CMD_STOP;
    app_handle_host_command(&cmd);
    assert(!pending_start.active && otp_ends == 1 && app_ctx.status.state == TREATMENT_STATE_KEEP_WARM);

    /* START while already RUNNING_HOT or FAULT must be rejected BEFORE touching PA7. */
    unsigned before = otp_begins;
    app_ctx.status.state = TREATMENT_STATE_RUNNING_HOT;
    cmd.command_id = HOST_CMD_START;
    app_handle_host_command(&cmd);
    assert(otp_begins == before && serial_error == HOST_ERR_STATE_REJECTED);

    /* SET_MODE while running: changing mode is rejected, same-mode no-op succeeds idempotently. */
    app_ctx.status.remaining_sec = 123;
    cmd.command_id = HOST_CMD_SET_MODE; cmd.data_len = 1; cmd.data[0] = TREATMENT_MODE_COLD;
    app_handle_host_command(&cmd);
    assert(serial_error == HOST_ERR_STATE_REJECTED && app_ctx.status.config.mode == TREATMENT_MODE_HOT);
    cmd.data[0] = TREATMENT_MODE_HOT; serial_error = 0xFF;
    app_handle_host_command(&cmd);
    assert(serial_error == 0 && app_ctx.status.remaining_sec == 123);
    cmd.command_id = HOST_CMD_SET_TIME; cmd.data_len = 2; cmd.data[0] = 15; cmd.data[1] = 0;
    app_handle_host_command(&cmd);
    assert(app_ctx.status.config.duration_sec == 900 && app_ctx.status.remaining_sec == 123);

    /* Stale APP_EVT_TREATMENT_DONE arriving after FAULT must NOT overwrite FAULT. */
    app_ctx.status.state = TREATMENT_STATE_FAULT;
    app_ctx.status.fault = FAULT_OVER_TEMP;
    app_event_t done_evt = { .type = APP_EVT_TREATMENT_DONE };
    app_handle_event(&done_evt);
    assert(app_ctx.status.state == TREATMENT_STATE_FAULT && app_ctx.status.fault == FAULT_OVER_TEMP);

    /* START in FAULT must not touch PA7. */
    cmd.command_id = HOST_CMD_START; cmd.data_len = 0;
    app_handle_host_command(&cmd);
    assert(otp_begins == before && serial_error == HOST_ERR_STATE_REJECTED);

    /* Disconnected outlet NTC (-40.0C) blocks START and CLEAR_FAULT with HOST_ERR_SENSOR_NTC_OPEN (0x46). */
    app_ctx.status.config.keep_warm_enabled = false;
    app_ctx.status.state = TREATMENT_STATE_READY;
    app_ctx.status.fault = FAULT_NONE;
    app_ctx.status.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = -400;
    cmd.command_id = HOST_CMD_START; cmd.data_len = 0;
    app_handle_host_command(&cmd);
    assert(otp_begins == before && serial_error == HOST_ERR_SENSOR_NTC_OPEN);
    app_ctx.status.state = TREATMENT_STATE_FAULT;
    app_ctx.status.fault = FAULT_SENSOR_NTC_OPEN;
    cmd.command_id = HOST_CMD_CLEAR_FAULT;
    app_handle_host_command(&cmd);
    assert(serial_error == HOST_ERR_SENSOR_NTC_OPEN && app_ctx.status.state == TREATMENT_STATE_FAULT);
    /* Reconnecting the sensor allows CLEAR_FAULT to succeed and return to READY. */
    app_ctx.status.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = 250;
    serial_error = 0xFF;
    app_handle_host_command(&cmd);
    assert(serial_error == 0 && app_ctx.status.state == TREATMENT_STATE_READY && app_ctx.status.fault == FAULT_NONE);

    /* Outlet blockage during active treatment -> CLEAR_FAULT pauses current session (preserving remaining_sec
     * and keeping actuators off, even with keep_warm enabled) and waits for user RESUME! */
    reset();
    app_ctx.status.config.mode = TREATMENT_MODE_HOT;
    app_ctx.status.config.keep_warm_enabled = true;
    app_ctx.status.config.mist_level = MIST_LEVEL_UI_MID;
    app_ctx.status.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = 380;
    app_ctx.status.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = 740;
    cmd.command_id = HOST_CMD_START; cmd.data_len = 0;
    app_handle_host_command(&cmd);
    complete_pending_start();
    assert(app_ctx.status.state == TREATMENT_STATE_RUNNING_HOT);
    assert(last_uart_treatment_evt == HOST_TREATMENT_EVT_STARTED);
    app_run_control_phase();
    assert(mist_running);
    app_ctx.status.remaining_sec = 331U; /* 05:31 remaining */

    /* Simulate FAULT_OUTLET_BLOCKED occurring mid-treatment */
    app_event_t block_evt = { .type = APP_EVT_FAULT, .data.fault = FAULT_OUTLET_BLOCKED };
    app_handle_event(&block_evt);
    assert(app_ctx.status.state == TREATMENT_STATE_FAULT && app_ctx.status.fault == FAULT_OUTLET_BLOCKED);
    assert(!mist_running && heat_output == 0);
    assert(app_ctx.status.remaining_sec == 331U);

    /* Simulate heartbeat expiring while user drains water in FAULT, then user clicks CLEAR_FAULT */
    test_runtime_ms += APP_HOST_HEARTBEAT_TIMEOUT_MS + 5000U;
    cmd.command_id = HOST_CMD_CLEAR_FAULT;
    serial_error = 0xFF;
    app_handle_host_command(&cmd);
    assert(serial_error == 0);
    assert(app_ctx.status.fault == FAULT_NONE);
    assert(app_ctx.status.state == TREATMENT_STATE_PAUSED); /* Paused, NOT KEEP_WARM or READY! */
    assert(app_ctx.status.remaining_sec == 331U);
    assert(last_uart_treatment_evt == HOST_TREATMENT_EVT_PAUSED);
    assert(g_nebulizer_debug.events[(g_nebulizer_debug.event_sequence - 1U) % DEBUG_EVENT_COUNT].type == 4U &&
           g_nebulizer_debug.events[(g_nebulizer_debug.event_sequence - 1U) % DEBUG_EVENT_COUNT].code == SAFETY_PAUSE_OUTLET_BLOCKED);
    app_run_control_phase();
    assert(!mist_running && heat_output == 0); /* Remains strictly paused waiting for user RESUME */

    /* User clicks RESUME (continue): resumes remaining 331s treatment and emits HOST_TREATMENT_EVT_RESUMED! */
    test_runtime_ms += APP_HOST_HEARTBEAT_TIMEOUT_MS + 2000U;
    cmd.command_id = HOST_CMD_RESUME;
    serial_error = 0xFF;
    app_handle_host_command(&cmd);
    assert(serial_error == 0);
    assert(app_ctx.status.state == TREATMENT_STATE_RUNNING_HOT);
    assert(app_ctx.status.remaining_sec == 331U);
    assert(app_context_heartbeat_alive(test_runtime_ms));
    assert(last_uart_treatment_evt == HOST_TREATMENT_EVT_RESUMED);
    app_run_control_phase();
    assert(mist_running);
}

static void request(uint32_t seq, uint32_t session, uint32_t cmd, const void *payload, uint32_t length)
{
    g_nebulizer_debug.request_session = session;
    g_nebulizer_debug.command = cmd;
    g_nebulizer_debug.payload_length = length;
    memset((void *)g_nebulizer_debug.payload, 0, 16);
    if (payload && length <= 16) memcpy((void *)g_nebulizer_debug.payload, payload, length);
    g_nebulizer_debug.request_sequence = seq;
    app_debug_poll();
    if (pending_start.active && pending_start.cmd.debug_sequence == seq) {
        complete_pending_start();
    }
}

static void acquire(void)
{
    g_nebulizer_debug.heartbeat_session = 123;
    g_nebulizer_debug.heartbeat_counter = 1;
    request(1, 123, DEBUG_CMD_ACQUIRE, NULL, 0);
    assert(g_nebulizer_debug.response_error == 0 && debug_service_owned());
}

static void test_commands_and_routing(void)
{
    reset(); acquire();
    uint16_t temp = 420;
    request(2, 123, HOST_CMD_SET_TARGET_TEMP, &temp, 2);
    assert(app_ctx.status.config.target_temp_deci_c == 420 && saves == 1);
    assert(!serial_acks);
    request(2, 123, HOST_CMD_SET_TARGET_TEMP, &temp, 2); assert(saves == 1);
    host_cmd_event_t serial = { .command_id = HOST_CMD_SET_TARGET_TEMP, .data = { 0x90, 1 }, .data_len = 2 };
    app_handle_host_command(&serial); assert(serial_error == DEBUG_ERR_OWNER);
    request(3, 456, HOST_CMD_SET_TARGET_TEMP, &temp, 2); assert(g_nebulizer_debug.response_error == DEBUG_ERR_OWNER);
    request(4, 123, HOST_CMD_GET_PID, NULL, 0); assert(!serial_reads);
    request(5, 123, HOST_CMD_START, NULL, 0); assert(app_ctx.status.state == TREATMENT_STATE_RUNNING_HOT && otp_begins == 1);
    request(5, 123, HOST_CMD_START, NULL, 0); assert(otp_begins == 1);
    request(6, 123, HOST_CMD_PAUSE, NULL, 0); assert(app_ctx.status.state == TREATMENT_STATE_PAUSED);
    assert(g_nebulizer_debug.events[(g_nebulizer_debug.event_sequence - 1U) % DEBUG_EVENT_COUNT].type == 4U &&
           g_nebulizer_debug.events[(g_nebulizer_debug.event_sequence - 1U) % DEBUG_EVENT_COUNT].code == SAFETY_PAUSE_MANUAL);
    request(7, 123, HOST_CMD_RESUME, NULL, 0); assert(app_ctx.status.state == TREATMENT_STATE_RUNNING_HOT);
    assert(g_nebulizer_debug.events[(g_nebulizer_debug.event_sequence - 1U) % DEBUG_EVENT_COUNT].type == 1U &&
           g_nebulizer_debug.events[(g_nebulizer_debug.event_sequence - 1U) % DEBUG_EVENT_COUNT].code == HOST_TREATMENT_EVT_RESUMED);
    serial.command_id = HOST_CMD_STOP; serial.data_len = 0;
    app_handle_host_command(&serial); assert(!serial_error && app_ctx.status.state == TREATMENT_STATE_READY);
    request(8, 123, DEBUG_CMD_RELEASE, NULL, 0); assert(!debug_service_owned());
    serial.command_id = HOST_CMD_SET_TARGET_TEMP; serial.data_len = 2;
    app_handle_host_command(&serial); assert(!serial_error && saves == 2);
}

static void test_lease_and_maintenance(void)
{
    reset(); acquire();
    request(2, 123, HOST_CMD_ENTER_MAINTENANCE, NULL, 0);
    uint16_t output = 250; request(3, 123, HOST_CMD_MANUAL_SET_HEAT, &output, 2);
    assert(heat_output == 250 && maintenance_ctx.active);
    test_runtime_ms += 1000; g_nebulizer_debug.heartbeat_counter++;
    assert(debug_service_alive(test_runtime_ms));
    assert(debug_service_alive(test_runtime_ms - 1));
    test_runtime_ms += DEBUG_LEASE_MS;
    assert(debug_service_expired());
    g_nebulizer_debug.heartbeat_counter++;
    assert(debug_service_expired());
    app_debug_poll();
    assert(!debug_service_owned() && !maintenance_ctx.active && !heat_output);
    app_run_control_phase(); assert(!heat_output);
    request(4, 123, HOST_CMD_MANUAL_SET_HEAT, &output, 2);
    assert(g_nebulizer_debug.response_error == DEBUG_ERR_OWNER && !heat_output);
    reset(); acquire(); request(2, 123, HOST_CMD_START, NULL, 0);
    test_runtime_ms += DEBUG_LEASE_MS; app_debug_poll();
    assert(app_ctx.status.state == TREATMENT_STATE_PAUSED && debug_release_hold);
    reset(); acquire(); app_ctx.status.state = TREATMENT_STATE_KEEP_WARM;
    test_runtime_ms += DEBUG_LEASE_MS; app_debug_poll();
    assert(app_ctx.status.state == TREATMENT_STATE_READY && !heat_output);
    reset(); test_runtime_ms = UINT32_MAX - 100; acquire();
    test_runtime_ms = 100; g_nebulizer_debug.heartbeat_counter++;
    assert(debug_service_alive(test_runtime_ms));

    /* Serial maintenance safety: PA5 95C/93C dry-boil cutoff + heartbeat timeout auto-exit. */
    reset();
    host_cmd_event_t serial = { .command_id = HOST_CMD_ENTER_MAINTENANCE };
    app_handle_host_command(&serial);
    assert(maintenance_ctx.active && serial_error == 0);
    serial.command_id = HOST_CMD_MANUAL_SET_HEAT; serial.data_len = 2;
    serial.data[0] = 0xF4; serial.data[1] = 0x01; /* 500 permille */
    app_handle_host_command(&serial);
    assert(heat_output == 500);
    app_ctx.status.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = APP_HEAT_PA5_STOP_DECI_C;
    app_run_control_phase();
    assert(maintenance_ctx.active && heat_output == 0);
    app_ctx.status.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = APP_HEAT_PA5_RESUME_DECI_C + 10;
    app_run_control_phase();
    assert(heat_output == 0);
    app_ctx.status.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = APP_HEAT_PA5_RESUME_DECI_C;
    app_run_control_phase();
    assert(heat_output == 500);
    /* Pulling USB cable (no serial heartbeat for >3s) must auto-exit maintenance & cut heater. */
    test_runtime_ms += APP_HOST_HEARTBEAT_TIMEOUT_MS + 10;
    app_run_control_phase();
    assert(!maintenance_ctx.active && heat_output == 0);
}

static void test_all_parameter_commands(void)
{
    reset(); acquire();
    uint32_t seq = 1;
    const uint8_t reads[] = { HOST_CMD_GET_STATUS, HOST_CMD_GET_CONFIG, HOST_CMD_GET_RUNTIME,
        HOST_CMD_GET_PID, HOST_CMD_GET_PREHEAT_PID, HOST_CMD_GET_FAN_PID, HOST_CMD_GET_MAINTENANCE, HOST_CMD_HEARTBEAT };
    for (size_t i = 0; i < sizeof(reads); i++) {
        request(++seq, 123, reads[i], NULL, 0); assert(!g_nebulizer_debug.response_error);
    }
    assert(!serial_reads && !serial_acks);
    uint8_t one = 1, two = 2;
    uint16_t minutes = 12;
    request(++seq, 123, HOST_CMD_SET_MODE, &one, 1); assert(app_ctx.status.config.mode == TREATMENT_MODE_COLD);
    request(++seq, 123, HOST_CMD_SET_TIME, &minutes, 2); assert(app_ctx.status.remaining_sec == 720);
    request(++seq, 123, HOST_CMD_SET_AIR_LEVEL, &two, 1); assert(app_ctx.status.config.air_level == AIR_LEVEL_MID);
    request(++seq, 123, HOST_CMD_SET_MIST_LEVEL, &one, 1); assert(app_ctx.status.config.mist_level == MIST_LEVEL_UI_LOW);
    pid_params_t pid = { 1000, 2, 3, 40 };
    request(++seq, 123, HOST_CMD_SET_PID, &pid, 16); assert(actual_heat.kp_milli == 1000 && app_ctx.status.heat_pid.ki_milli == 2);
    request(++seq, 123, HOST_CMD_SET_PREHEAT_PID, &pid, 16); assert(actual_preheat.kd_milli == 3);
    request(++seq, 123, HOST_CMD_SET_FAN_PID, &pid, 16); assert(actual_fan.integral_limit_permille == 40);
    request(++seq, 123, HOST_CMD_ENTER_MAINTENANCE, NULL, 0);
    request(++seq, 123, HOST_CMD_MANUAL_SET_FAN, &one, 1); assert(maintenance_ctx.fan_level == AIR_LEVEL_LOW);
    request(++seq, 123, HOST_CMD_MANUAL_SET_MIST, &two, 1); assert(maintenance_ctx.mist_level == MIST_LEVEL_UI_MID);
    request(++seq, 123, HOST_CMD_EXIT_MAINTENANCE, NULL, 0); assert(!maintenance_ctx.active);
    request(++seq, 123, HOST_CMD_SET_KEEP_WARM, &one, 1); assert(app_ctx.status.state == TREATMENT_STATE_KEEP_WARM);
    one = 0; request(++seq, 123, HOST_CMD_SET_KEEP_WARM, &one, 1); assert(app_ctx.status.state == TREATMENT_STATE_READY);
    app_ctx.status.fault = FAULT_OVER_TEMP; app_ctx.status.state = TREATMENT_STATE_FAULT;
    request(++seq, 123, HOST_CMD_CLEAR_FAULT, NULL, 0); assert(app_ctx.status.fault == FAULT_NONE && app_ctx.status.state == TREATMENT_STATE_READY);
    minutes = 0; request(++seq, 123, HOST_CMD_SET_TIME, &minutes, 2); assert(g_nebulizer_debug.response_error == 3);
    assert(saves == 9);
}

static void test_invalid_and_snapshot(void)
{
    reset(); request(1, 123, 0x110, NULL, 0); assert(g_nebulizer_debug.response_error == DEBUG_ERR_FORMAT);
    request(2, 123, HOST_CMD_SET_PID, NULL, 65536); assert(g_nebulizer_debug.response_error == DEBUG_ERR_FORMAT);
    request(3, 0, HOST_CMD_START, NULL, 0); assert(!otp_begins);
    request(4, 456, DEBUG_CMD_RELEASE, NULL, 0); assert(g_nebulizer_debug.response_error == DEBUG_ERR_OWNER);
    const treatment_state_t states[] = { TREATMENT_STATE_PREHEATING,
        TREATMENT_STATE_RUNNING_HOT, TREATMENT_STATE_RUNNING_COLD, TREATMENT_STATE_KEEP_WARM };
    for (unsigned i = 0; i < sizeof(states) / sizeof(states[0]); ++i) {
        reset(); app_ctx.status.state = states[i]; heat_output = 123;
        acquire(); assert(app_ctx.status.state == states[i] && heat_output == 123);
        assert(debug_service_is_owner(123) && debug_service_alive(test_runtime_ms));
    }
    reset(); maintenance_ctx.active = true; app_ctx.status.maintenance.active = true; heat_output = 234;
    acquire(); assert(maintenance_ctx.active && heat_output == 234);
    reset(); acquire(); reset_drops_cover = true; request(2, 123, HOST_CMD_START, NULL, 0);
    assert(g_nebulizer_debug.response_error && app_ctx.status.state == TREATMENT_STATE_READY);
    debug_service_publish(); assert(g_nebulizer_debug.snapshot_sequence == 2 && g_nebulizer_debug.snapshot_length == 263);
    for (unsigned i = 1; i <= 20; i++) debug_service_event(1, i, &app_ctx.status);
    assert(g_nebulizer_debug.event_sequence == 20 && g_nebulizer_debug.events[3].code == 20);
    FILE *f = fopen("build/tests/debug_mailbox.bin", "wb"); assert(f);
    assert(fwrite((const void *)&g_nebulizer_debug, 1, sizeof(g_nebulizer_debug), f) == sizeof(g_nebulizer_debug));
    fclose(f);
}

static void test_enter_boot_guards(void)
{
    reset(); boot_requests = 0;
    host_cmd_event_t cmd = { 0 }; cmd.command_id = HOST_CMD_ENTER_BOOT; cmd.frame_id = 123;
    cmd.data_len = 8; memcpy(cmd.data, NB_ENTER_COOKIE, 8);
    app_ctx.status.state = TREATMENT_STATE_RUNNING_HOT;
    app_handle_host_command(&cmd); assert(!boot_requests && serial_error == HOST_ERR_STATE_REJECTED);
    app_ctx.status.state = TREATMENT_STATE_KEEP_WARM;
    app_handle_host_command(&cmd); assert(!boot_requests);
    app_ctx.status.state = TREATMENT_STATE_READY; app_ctx.status.maintenance.active = true;
    app_handle_host_command(&cmd); assert(!boot_requests);
    app_ctx.status.maintenance.active = false; cmd.data[0] ^= 1;
    app_handle_host_command(&cmd); assert(!boot_requests && serial_error == 0x71);
    cmd.data[0] ^= 1; cmd.debug_session = 123;
    app_handle_host_command(&cmd); assert(!boot_requests);
    cmd.debug_session = 0; app_handle_host_command(&cmd); assert(boot_requests == 1);
}

int main(void)
{
    test_preheat_mist_off_and_treatment_auto_start();
    test_nonblocking_otp_and_state_guards();
    test_enter_boot_guards();
    test_commands_and_routing();
    test_lease_and_maintenance();
    test_all_parameter_commands();
    test_invalid_and_snapshot();
    puts("test_debug_service: PASS (bare-metal routing, non-blocking OTP, lease, guards, snapshot, events)");
    return 0;
}
