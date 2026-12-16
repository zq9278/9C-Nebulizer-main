#include "mist_service.h"

#include <errno.h>
#include <string.h>

#include <nebulizer/app_config.h>
#include <nebulizer/protocol_ids.h>
#include <protocols/mist/mist_commands.h>
#include <services/mist/mist_board_client.h>
#include <src/app/app_context.h>
#include <src/app/app_events.h>
#include <platform/runtime.h>
#include <platform/log.h>

struct mist_service_request {
	uint8_t cmd_id;
	uint8_t payload[8];
	uint16_t payload_len;
};

static struct mist_service_request mist_req_ring[APP_MIST_TX_QUEUE_LEN];
static size_t mist_req_head;
static size_t mist_req_tail;
static size_t mist_req_count;

static struct {
	bool desired_running;
	mist_level_t desired_level;
	bool last_running;
	mist_level_t last_level;
	uint32_t last_status_poll_ms;
	uint32_t last_start_cmd_ms;
	bool has_start_cmd;
	mist_board_status_t last_reported_status;
	bool last_reported_status_valid;
} mist_ctx;

/* 仅比较业务有意义的状态变化；排除每次轮询都自增的 last_seq，避免每秒刷屏上报。 */
static bool mist_service_status_changed(const mist_board_status_t *lhs, const mist_board_status_t *rhs)
{
	return (lhs->online != rhs->online) ||
	       (lhs->low_water != rhs->low_water) ||
	       (lhs->safety_locked != rhs->safety_locked) ||
	       (lhs->desired_level != rhs->desired_level) ||
	       (lhs->actual_level != rhs->actual_level) ||
	       (lhs->running != rhs->running) ||
	       (lhs->fault_code != rhs->fault_code) ||
	       ((lhs->consecutive_failures > 0U) != (rhs->consecutive_failures > 0U));
}

static int mist_service_queue(uint8_t cmd_id, const uint8_t *payload, uint16_t payload_len)
{
	if ((mist_req_count >= APP_MIST_TX_QUEUE_LEN) || (payload_len > sizeof(mist_req_ring[0].payload))) {
		return -EAGAIN;
	}

	struct mist_service_request *slot = &mist_req_ring[mist_req_head];
	slot->cmd_id = cmd_id;
	slot->payload_len = payload_len;
	if ((payload != NULL) && (payload_len > 0U)) {
		memcpy(slot->payload, payload, payload_len);
	}
	if (++mist_req_head >= APP_MIST_TX_QUEUE_LEN) {
		mist_req_head = 0U;
	}
	mist_req_count++;
	return 0;
}

int mist_service_init(void)
{
	mist_req_head = 0U;
	mist_req_tail = 0U;
	mist_req_count = 0U;
	memset(&mist_ctx, 0, sizeof(mist_ctx));
	return mist_board_client_init();
}

int mist_service_set_desired(bool running, mist_level_t level)
{
	uint8_t payload[2];
	uint16_t payload_len;
	int ret = 0;

	mist_ctx.desired_running = running;
	mist_ctx.desired_level = level;

	if (mist_ctx.last_level != level) {
		mist_commands_level_payload((uint8_t)level, payload, &payload_len);
		ret = mist_service_queue(MIST_CMD_SET_LEVEL, payload, payload_len);
		if (ret == 0) {
			mist_ctx.last_level = level;
		} else {
			/* Do not enqueue START ahead of its required SET_LEVEL. */
			return ret;
		}
	}

	if (running != mist_ctx.last_running) {
		ret = mist_service_queue(running ? MIST_CMD_START : MIST_CMD_STOP, NULL, 0U);
		if (ret == 0) {
			mist_ctx.last_running = running;
			if (running) {
				mist_ctx.last_start_cmd_ms = runtime_now_ms();
				mist_ctx.has_start_cmd = true;
			}
		}
	}

	return ret;
}

int mist_service_request_stop(void)
{
	int ret;

	mist_ctx.desired_running = false;
	if (!mist_ctx.last_running) {
		return 0;
	}

	ret = mist_service_queue(MIST_CMD_STOP, NULL, 0U);
	if (ret == 0) {
		mist_ctx.last_running = false;
	}

	return ret;
}

int mist_service_otp_reset_begin(void)
{
	return mist_board_client_otp_reset_begin();
}

int mist_service_otp_reset_end(void)
{
	return mist_board_client_otp_reset_end();
}

int mist_service_trigger_otp_reset(void)
{
	return mist_board_client_trigger_otp_reset();
}

static void mist_service_process_tx(void)
{
	if (mist_req_count == 0U) {
		return;
	}

	const struct mist_service_request *req = &mist_req_ring[mist_req_tail];
	struct mist_client_request client_req = {
		.cmd_id = req->cmd_id,
		.payload_len = req->payload_len,
	};
	if (req->payload_len > 0U) {
		memcpy(client_req.payload, req->payload, req->payload_len);
	}

	int ret = mist_board_client_submit(&client_req);
	if (ret == 0) {
		if (++mist_req_tail >= APP_MIST_TX_QUEUE_LEN) {
			mist_req_tail = 0U;
		}
		mist_req_count--;
	} else if (ret != -EBUSY) {
		LOG_WRN("mist send deferred cmd=0x%02x error=%d", req->cmd_id, ret);
	}
}

/* 裸机单步雾化板通信驱动：零阻塞完成收包、超时重发、命令发包、安全停机闭环与状态上报。 */
void mist_service_poll(void)
{
	mist_board_status_t status;
	uint32_t now_ms = runtime_now_ms();

	mist_board_client_process_rx();
	mist_board_client_process_timeouts();
	mist_service_process_tx();

	mist_board_client_get_status(&status);
	app_context_set_mist_status(&status);

	/* 闭环安全停机兜底：期望停机但雾化板仍上报运行中，且队列空闲时补发 STOP。 */
	if (!mist_ctx.desired_running && status.online && status.running && (mist_req_count == 0U)) {
		(void)mist_service_queue(MIST_CMD_STOP, NULL, 0U);
		mist_service_process_tx();
	}

	/* 闭环运行兜底：期望出雾且雾化板在线无故障/未锁定，但实际意外停雾时按冷却周期自动重新拉起，防假治疗。 */
	if (mist_ctx.desired_running && (mist_ctx.desired_level != MIST_LEVEL_UI_OFF) &&
	    status.online && !status.running && !status.low_water && !status.safety_locked &&
	    (status.fault_code == MIST_FAULT_NONE) && (mist_req_count == 0U) &&
	    (!mist_ctx.has_start_cmd ||
	     ((uint32_t)(now_ms - mist_ctx.last_start_cmd_ms) >= APP_MIST_RESTART_COOLDOWN_MS))) {
		uint8_t payload[2];
		uint16_t payload_len;

		LOG_WRN("mist unexpected stop while desired running, re-starting level=%u",
			(unsigned int)mist_ctx.desired_level);
		mist_commands_level_payload((uint8_t)mist_ctx.desired_level, payload, &payload_len);
		if ((mist_service_queue(MIST_CMD_SET_LEVEL, payload, payload_len) == 0) &&
		    (mist_service_queue(MIST_CMD_START, NULL, 0U) == 0)) {
			mist_ctx.last_level = mist_ctx.desired_level;
			mist_ctx.last_running = true;
			mist_ctx.last_start_cmd_ms = now_ms;
			mist_ctx.has_start_cmd = true;
			mist_service_process_tx();
		}
	}

	/* 仅在发送队列空闲时触发周期性状态查询，避免离线时 GET_STATUS 挤爆队列阻塞 STOP。 */
	if ((mist_req_count == 0U) &&
	    ((int32_t)(now_ms - mist_ctx.last_status_poll_ms) >= 1000)) {
		(void)mist_service_queue(MIST_CMD_GET_STATUS, NULL, 0U);
		mist_ctx.last_status_poll_ms = now_ms;
		mist_service_process_tx();
	}

	if (!mist_ctx.last_reported_status_valid ||
	    mist_service_status_changed(&status, &mist_ctx.last_reported_status)) {
		app_event_t evt = {
			.type = APP_EVT_MIST_STATUS,
			.data.mist_status = status,
		};

		(void)app_event_submit(&evt);
		mist_ctx.last_reported_status = status;
		mist_ctx.last_reported_status_valid = true;
	}
}

bool mist_service_has_pending_work(void)
{
	return mist_board_client_rx_pending();
}

void mist_service_get_status(mist_board_status_t *status)
{
	mist_board_client_get_status(status);
}
