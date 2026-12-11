#ifndef SERVICES_COMMUNICATION_HOST_COMM_TX_H_
#define SERVICES_COMMUNICATION_HOST_COMM_TX_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

int host_comm_tx_init(void);
int host_comm_tx_enqueue(const uint8_t *data, size_t len);
bool host_comm_tx_has_pending(void);
int host_comm_tx_poll(void);

#endif /* SERVICES_COMMUNICATION_HOST_COMM_TX_H_ */
