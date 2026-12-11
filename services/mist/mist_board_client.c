#include "mist_board_client.h"
#include "mist_water_filter.h"

#include <errno.h>
#include <string.h>

#include <drivers_app/uart/uart_port.h>
#include <nebulizer/app_config.h>
#include <nebulizer/protocol_ids.h>
#include <platform/board_devices.h>
#include <protocols/common/ring_frame_parser.h>
#include <protocols/mist/mist_protocol.h>
#include <platform/runtime.h>
#include <platform/log.h>

struct mist_pending_cmd {
	bool active;
	struct mist_client_request request;
	uint8_t seq;
	uint8_t retries_left;
	uint32_t deadline_ms;
};

static struct uart_port mist_uart_port;
static struct ring_frame_parser mist_parser;
static struct mist_pending_cmd pending;
static mist_board_status_t mist_status;
static mist_water_filter_t water_filter;
static const struct board_gpio *otp_reset_gpio;
static uint8_t mist_rx_storage[APP_MIST_RX_RING_SIZE];
static uint8_t next_seq = 1U;

int mist_board_client_otp_reset_begin(void)
{
	int ret;

	if ((otp_reset_gpio == NULL) || !board_device_ready(otp_reset_gpio->port)) {
		return -ENODEV;
	}

	ret = board_gpio_configure(otp_reset_gpio, GPIO_OUTPUT_ACTIVE);
	if (ret != 0) {
		LOG_ERR("otp reset gpio output configure failed: %d", ret);
	}
	return ret;
}

int mist_board_client_otp_reset_end(void)
{
	int ret;

	if ((otp_reset_gpio == NULL) || !board_device_ready(otp_reset_gpio->port)) {
		return -ENODEV;
	}

	ret = board_gpio_configure(otp_reset_gpio, GPIO_INPUT);
	if (ret != 0) {
		LOG_ERR("otp reset gpio input configure failed: %d", ret);
	}
	return ret;
}

/* 仅用于开机进入主循环前的初始化阶段；运行期启动治疗使用非阻塞 begin/end。 */
int mist_board_client_trigger_otp_reset(void)
{
	int ret = mist_board_client_otp_reset_begin();
	if (ret != 0) {
		return ret;
	}

	runtime_delay_ms(APP_OTP_RESET_HIGH_MS);
	return mist_board_client_otp_reset_end();
}

static uint32_t mist_board_client_cmd_timeout_ms(uint8_t cmd_id)
{
	return (cmd_id == MIST_CMD_START) ? APP_MIST_START_TIMEOUT_MS : APP_MIST_CMD_TIMEOUT_MS;
}

static int mist_board_client_send_now(const struct mist_client_request *req, uint8_t seq)
{
	uint8_t frame[FRAME_CODEC_MAX_FRAME];
	size_t frame_len;
	int ret;

	ret = mist_protocol_encode(seq, MIST_FRAME_TYPE_CMD, req->cmd_id, seq, req->payload,
				   req->payload_len, frame, sizeof(frame), &frame_len);
	if (ret != 0) {
		return ret;
	}

	return uart_port_send_async(&mist_uart_port, frame, frame_len);
}

static void mist_board_client_set_online(bool online)
{
	mist_status.online = online;
	if (online) {
		mist_status.last_seen_ms = runtime_now_ms();
		mist_status.consecutive_failures = 0U;
	}
}

static void mist_board_client_update_fault(uint16_t fault_code)
{
	bool was_low_water = mist_status.low_water;

	mist_status.low_water = mist_water_filter_report(&water_filter,
		fault_code == MIST_FAULT_LOW_WATER, runtime_now_ms());
	/* Other faults remain immediate. Low-water is qualified in both directions. */
	mist_status.fault_code = (fault_code == MIST_FAULT_NONE || fault_code == MIST_FAULT_LOW_WATER)
		? (mist_status.low_water ? MIST_FAULT_LOW_WATER : MIST_FAULT_NONE) : fault_code;
	if (!was_low_water && mist_status.low_water) {
		LOG_WRN("mist board reported low water");
	} else if (was_low_water && !mist_status.low_water) {
		LOG_INF("mist board water restored");
	}

	if ((fault_code == MIST_FAULT_NONE) && !mist_status.low_water) {
		mist_status.safety_locked = false;
	}
}

static void mist_board_client_parser_cb(const struct frame_codec_frame *frame, void *user_data)
{
	struct mist_protocol_packet packet;

	ARG_UNUSED(user_data);

	if (mist_protocol_decode(frame, &packet) != 0) {
		LOG_WRN("mist frame decode failed");
		return;
	}

	mist_board_client_set_online(true);
	mist_status.last_seq = packet.seq;

	switch (frame->type) {
	case MIST_FRAME_TYPE_ACK:
		if (pending.active && (packet.seq == pending.seq)) {
			if (pending.request.cmd_id != MIST_CMD_GET_STATUS) {
				LOG_INF("mist ACK cmd=0x%02x seq=%u", pending.request.cmd_id, pending.seq);
			}
			pending.active = false;
		}
		break;

	case MIST_FRAME_TYPE_NACK:
		if (pending.active && (packet.seq == pending.seq)) {
			uint8_t error_code = (packet.data_len > 0U) ? packet.data[0] : 0U;
			LOG_WRN("mist NACK cmd=0x%02x seq=%u error=%u",
				pending.request.cmd_id, pending.seq, error_code);

			if (error_code == MIST_ERR_SAFETY_LOCKED) {
				LOG_WRN("mist board safety locked cmd=0x%02x", pending.request.cmd_id);
				mist_status.running = false;
				mist_status.actual_level = 0U;
				mist_status.safety_locked = true;
				mist_board_client_update_fault(MIST_FAULT_LOW_WATER);
			}
			pending.active = false;
		}
		break;

	case MIST_FRAME_TYPE_STATUS:
		if (packet.data_len >= 3U) {
			mist_status.running = (packet.data[0] != 0U);
			mist_status.actual_level = packet.data[1];
			mist_board_client_update_fault(packet.data[2]);
		}

		if (pending.active && (packet.seq == pending.seq)) {
			pending.active = false;
		}
		break;

	case MIST_FRAME_TYPE_FAULT:
		if (packet.data_len >= 2U) {
			uint16_t fault = (uint16_t)packet.data[0] | ((uint16_t)packet.data[1] << 8);
			mist_board_client_update_fault(fault);
			if (fault == MIST_FAULT_LOW_WATER) {
				mist_status.running = false;
				mist_status.actual_level = 0U;
				mist_status.safety_locked = true;
			}
		}
		/* 异步 FAULT (seq=0) 不得取消正在等待应答的 STOP/SET_LEVEL/START。 */
		if (pending.active && (packet.seq != 0U) && (packet.seq == pending.seq)) {
			pending.active = false;
		}
		break;

	default:
		break;
	}
}

int mist_board_client_init(void)
{
	int ret;

	memset(&mist_status, 0, sizeof(mist_status));
	memset(&water_filter, 0, sizeof(water_filter));
	memset(&pending, 0, sizeof(pending));
	otp_reset_gpio = board_get_otp_reset();
	if (otp_reset_gpio == NULL) {
		return -ENODEV;
	}

	ret = mist_board_client_trigger_otp_reset();
	if (ret != 0) {
		return ret;
	}

	ret = uart_port_init(&mist_uart_port, board_get_mist_uart(), mist_rx_storage,
			     sizeof(mist_rx_storage), NULL, NULL);
	if (ret != 0) {
		return ret;
	}

	ring_frame_parser_init(&mist_parser, mist_board_client_parser_cb, NULL);
	return 0;
}

int mist_board_client_submit(const struct mist_client_request *req)
{
	int ret;

	if (pending.active || uart_port_tx_busy(&mist_uart_port)) {
		return -EBUSY;
	}

	uint8_t seq = next_seq++;
	if (seq == 0U) {
		seq = next_seq++;
	}

	ret = mist_board_client_send_now(req, seq);
	if (ret != 0) {
		return ret;
	}

	pending.active = true;
	pending.request = *req;
	pending.seq = seq;
	pending.retries_left = APP_MIST_CMD_RETRY_COUNT;
	pending.deadline_ms = runtime_now_ms() + mist_board_client_cmd_timeout_ms(req->cmd_id);
	if (req->cmd_id == MIST_CMD_SET_LEVEL) {
		mist_status.desired_level = req->payload[0];
	}
	if (req->cmd_id != MIST_CMD_GET_STATUS) {
		LOG_INF("mist TX cmd=0x%02x seq=%u level=%u", req->cmd_id,
			pending.seq, mist_status.desired_level);
	}

	return 0;
}

void mist_board_client_process_rx(void)
{
	uint8_t buf[64];
	size_t rd;

	do {
		rd = uart_port_read(&mist_uart_port, buf, sizeof(buf));
		if (rd > 0U) {
			ring_frame_parser_feed(&mist_parser, buf, rd);
		}
	} while (rd > 0U);
}

bool mist_board_client_rx_pending(void)
{
	return uart_port_rx_available(&mist_uart_port) > 0U;
}

void mist_board_client_process_timeouts(void)
{
	int ret;
	uint32_t now_ms = runtime_now_ms();

	if (!pending.active) {
		return;
	}

	if ((int32_t)(pending.deadline_ms - now_ms) > 0) {
		return;
	}

	if (pending.retries_left > 0U) {
		if (uart_port_tx_busy(&mist_uart_port)) {
			return;
		}
		pending.retries_left--;
		pending.deadline_ms = now_ms + mist_board_client_cmd_timeout_ms(pending.request.cmd_id);
		ret = mist_board_client_send_now(&pending.request, pending.seq);
		if (ret != 0) {
			LOG_WRN("mist resend failed: %d", ret);
		}
		return;
	}

	pending.active = false;
	mist_status.consecutive_failures++;
	if (mist_status.consecutive_failures >= APP_MIST_OFFLINE_FAILURE_THRESHOLD) {
		LOG_ERR("mist board offline after %u failures (cmd=0x%02x)",
			(unsigned int)mist_status.consecutive_failures, pending.request.cmd_id);
		mist_status.online = false;
		water_filter.pending = false;
	} else {
		LOG_WRN("mist board transient timeout cmd=0x%02x (%u/%u)",
			pending.request.cmd_id,
			(unsigned int)mist_status.consecutive_failures,
			(unsigned int)APP_MIST_OFFLINE_FAILURE_THRESHOLD);
	}
}

void mist_board_client_get_status(mist_board_status_t *status)
{
	*status = mist_status;
}
