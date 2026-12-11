#include "host_comm_tx.h"

#include <errno.h>
#include <string.h>

#include <nebulizer/app_config.h>
#include <protocols/common/frame_codec.h>
#include <services/communication/host_comm_service.h>

struct host_tx_frame {
	uint8_t data[FRAME_CODEC_MAX_FRAME];
	size_t len;
};

static struct host_tx_frame host_tx_ring[APP_HOST_TX_QUEUE_LEN];
static size_t host_tx_head;
static size_t host_tx_tail;
static size_t host_tx_count;

int host_comm_tx_init(void)
{
	host_tx_head = 0U;
	host_tx_tail = 0U;
	host_tx_count = 0U;
	return 0;
}

int host_comm_tx_enqueue(const uint8_t *data, size_t len)
{
	if ((data == NULL) || (len == 0U) || (len > FRAME_CODEC_MAX_FRAME)) {
		return -EINVAL;
	}
	if (host_tx_count >= APP_HOST_TX_QUEUE_LEN) {
		return -EAGAIN;
	}

	memcpy(host_tx_ring[host_tx_head].data, data, len);
	host_tx_ring[host_tx_head].len = len;
	if (++host_tx_head >= APP_HOST_TX_QUEUE_LEN) {
		host_tx_head = 0U;
	}
	host_tx_count++;
	return 0;
}

bool host_comm_tx_has_pending(void)
{
	return host_tx_count > 0U;
}

/* 非阻塞推进一帧异步发送：若串口正在发上一帧则直接返回，绝不阻塞主循环。 */
int host_comm_tx_poll(void)
{
	int ret;

	if ((host_tx_count == 0U) || host_comm_service_tx_busy()) {
		return -EAGAIN;
	}

	ret = host_comm_service_send_raw(host_tx_ring[host_tx_tail].data,
					 host_tx_ring[host_tx_tail].len);
	if (ret == 0) {
		if (++host_tx_tail >= APP_HOST_TX_QUEUE_LEN) {
			host_tx_tail = 0U;
		}
		host_tx_count--;
	}
	return ret;
}
