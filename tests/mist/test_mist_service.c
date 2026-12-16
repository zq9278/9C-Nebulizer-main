#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#define TEST_RUNTIME_CLOCK
/* Include the real bare-metal service to exercise TX/poll without hardware UART. */
#include <services/mist/mist_service.c>

uint32_t test_runtime_ms;
static bool client_busy;
static int send_error;
static uint8_t sent[32];
static unsigned sent_count;
static unsigned status_events;
static mist_board_status_t simulated_status;

int mist_board_client_init(void) { return 0; }
int mist_board_client_otp_reset_begin(void) { return 0; }
int mist_board_client_otp_reset_end(void) { return 0; }
int mist_board_client_trigger_otp_reset(void) { return 0; }
void mist_board_client_process_rx(void) {}
bool mist_board_client_rx_pending(void) { return false; }
void mist_board_client_process_timeouts(void) {}
void mist_board_client_get_status(mist_board_status_t *s) { *s = simulated_status; }
void app_context_set_mist_status(const mist_board_status_t *s) { (void)s; }
int app_event_submit(const app_event_t *evt)
{
    if (evt->type == APP_EVT_MIST_STATUS) status_events++;
    return 0;
}
void platform_log(const char *level, const char *format, ...) { (void)level; (void)format; }
int mist_board_client_submit(const struct mist_client_request *req)
{
    if (client_busy) return -EBUSY;
    if (send_error) return send_error;
    assert(sent_count < sizeof(sent));
    sent[sent_count++] = req->cmd_id;
    client_busy = true;
    return 0;
}

static void reset(void)
{
    assert(mist_service_init() == 0);
    memset(&simulated_status, 0, sizeof(simulated_status));
    test_runtime_ms = 0;
    sent_count = 0;
    status_events = 0;
    client_busy = false;
    send_error = 0;
}

static void test_start_waits_for_set_level_reply(void)
{
    reset();
    assert(mist_service_set_desired(true, MIST_LEVEL_UI_MID) == 0);
    mist_service_process_tx();
    assert(sent_count == 1 && sent[0] == MIST_CMD_SET_LEVEL);
    for (unsigned i = 0; i < 10; ++i) {
        assert(mist_service_set_desired(true, MIST_LEVEL_UI_MID) == 0);
        mist_service_process_tx();
    }
    assert(sent_count == 1);
    client_busy = false;
    mist_service_process_tx();
    assert(sent_count == 2 && sent[1] == MIST_CMD_START);
    client_busy = false;
    mist_service_process_tx();
    assert(sent_count == 2);
    assert(mist_service_request_stop() == 0);
    client_busy = true;
    mist_service_process_tx();
    client_busy = false;
    mist_service_process_tx();
    assert(sent_count == 3 && sent[2] == MIST_CMD_STOP);
}

static void test_status_poll_and_uart_error_do_not_drop_start(void)
{
    reset();
    assert(mist_service_queue(MIST_CMD_GET_STATUS, NULL, 0) == 0);
    mist_service_process_tx();
    assert(mist_service_set_desired(true, MIST_LEVEL_UI_LOW) == 0);
    mist_service_process_tx();
    assert(sent_count == 1);
    client_busy = false;
    send_error = -ETIMEDOUT;
    mist_service_process_tx();
    assert(sent_count == 1);
    send_error = 0;
    mist_service_process_tx();
    assert(sent_count == 2 && sent[1] == MIST_CMD_SET_LEVEL);
    client_busy = false;
    mist_service_process_tx();
    assert(sent_count == 3 && sent[2] == MIST_CMD_START);
}

static void test_full_queue_retries_without_reordering(void)
{
    reset();
    for (unsigned i = 0; i < APP_MIST_TX_QUEUE_LEN; ++i)
        assert(mist_service_queue(MIST_CMD_GET_STATUS, NULL, 0) == 0);
    assert(mist_service_set_desired(true, MIST_LEVEL_UI_HIGH) == -EAGAIN);
    mist_service_process_tx();
    assert(mist_service_set_desired(true, MIST_LEVEL_UI_HIGH) == -EAGAIN);
    for (unsigned i = 1; i < APP_MIST_TX_QUEUE_LEN; ++i) {
        client_busy = false;
        mist_service_process_tx();
    }
    assert(mist_service_set_desired(true, MIST_LEVEL_UI_HIGH) == 0);
    client_busy = false;
    mist_service_process_tx();
    assert(sent[sent_count - 1] == MIST_CMD_SET_LEVEL);
    client_busy = false;
    mist_service_process_tx();
    assert(sent[sent_count - 1] == MIST_CMD_START);
}

static void test_no_seq_spam_and_stop_reconciliation(void)
{
    reset();
    simulated_status.online = true;
    simulated_status.running = false;
    simulated_status.last_seq = 1;
    mist_service_poll();
    assert(status_events == 1);

    /* Changing only last_seq across periodic polls must NOT spam APP_EVT_MIST_STATUS. */
    simulated_status.last_seq = 2;
    test_runtime_ms += 1000;
    client_busy = false;
    mist_service_poll();
    assert(status_events == 1);
    assert(sent_count == 1 && sent[0] == MIST_CMD_GET_STATUS);

    /* Closed-loop safety stop: desired=false while mist board still reports running=true. */
    client_busy = false;
    simulated_status.running = true;
    mist_service_poll();
    assert(status_events == 2);
    assert(sent_count == 2 && sent[1] == MIST_CMD_STOP);

    /* Closed-loop START reconciliation: unexpected mist stop while desired=true & no fault/lock. */
    reset();
    simulated_status.online = true;
    simulated_status.running = false;
    assert(mist_service_set_desired(true, MIST_LEVEL_UI_MID) == 0);
    mist_service_process_tx();
    client_busy = false;
    mist_service_process_tx();
    assert(sent_count == 2 && sent[0] == MIST_CMD_SET_LEVEL && sent[1] == MIST_CMD_START);
    client_busy = false;
    /* Before cooldown expires, poll may send GET_STATUS but must NOT re-launch START (sweep takes ~1.6s). */
    test_runtime_ms = APP_MIST_RESTART_COOLDOWN_MS - 1U;
    mist_service_poll();
    assert(sent_count == 3 && sent[2] == MIST_CMD_GET_STATUS);
    client_busy = false;
    /* If safety_locked or low_water, must NOT restart even after cooldown. */
    test_runtime_ms = APP_MIST_RESTART_COOLDOWN_MS;
    simulated_status.safety_locked = true;
    mist_service_poll();
    assert(sent_count == 3);
    /* Once clear & unlocked, unexpected stop triggers SET_LEVEL + START re-launch. */
    simulated_status.safety_locked = false;
    mist_service_poll();
    assert(sent_count == 4 && sent[3] == MIST_CMD_SET_LEVEL);
    client_busy = false;
    mist_service_process_tx();
    assert(sent_count == 5 && sent[4] == MIST_CMD_START);
}

int main(void)
{
    test_start_waits_for_set_level_reply();
    test_status_poll_and_uart_error_do_not_drop_start();
    test_full_queue_retries_without_reordering();
    test_no_seq_spam_and_stop_reconciliation();
    puts("test_mist_service: PASS (busy, delayed reply, UART error, full queue, STOP reconciliation, no seq spam)");
    return 0;
}
