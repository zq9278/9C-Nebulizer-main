#ifndef SRC_APP_APP_EVENTS_H_
#define SRC_APP_APP_EVENTS_H_

#include <stdbool.h>
#include <stddef.h>

#include <nebulizer/app_events.h>

/*
 * 裸机轻量静态事件队列：
 * 将上位机命令、安全联锁事件、治疗结束与雾化板状态变化统一汇总给状态机处理。
 */
void app_events_init(void);
int app_event_submit(const app_event_t *evt);
int app_event_poll(app_event_t *evt);
size_t app_event_pending_count(void);

#endif /* SRC_APP_APP_EVENTS_H_ */
