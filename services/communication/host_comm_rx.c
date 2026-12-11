#include "host_comm_rx.h"

#include <services/communication/host_comm_service.h>
#include <services/communication/host_comm_tx.h>

/*
 * 裸机单步收发调度：先排空接收环形缓冲区，再尝试异步启动下一帧发送。
 */
void host_comm_poll(void)
{
	(void)host_comm_service_process_rx();
	(void)host_comm_tx_poll();
}
