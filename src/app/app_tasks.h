#ifndef SRC_APP_APP_TASKS_H_
#define SRC_APP_APP_TASKS_H_

#include <stdbool.h>

/*
 * 裸机应用运行期入口：
 * - app_runtime_start(): 进入开机自检并初始化周期调度时间戳
 * - app_loop_step(): 执行一轮非阻塞主循环（通信 -> 状态裁决 -> 采样 -> 安全 -> 控制 -> 遥测 -> 存储/日志）
 * - app_loop_has_immediate_work(): 是否存在待立刻处理的接收/事件/日志工作，否则主循环可 WFI 休眠
 */
void app_runtime_start(void);
void app_loop_step(void);
bool app_loop_has_immediate_work(void);

#endif /* SRC_APP_APP_TASKS_H_ */
