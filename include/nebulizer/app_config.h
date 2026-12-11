#ifndef NEBULIZER_APP_CONFIG_H_
#define NEBULIZER_APP_CONFIG_H_
#define APP_FAN_PWM_INVERTED 1
/* 默认治疗目标温度，单位 0.1C；420 表示 42.0C。 */
#define APP_DEFAULT_TARGET_TEMP_DECI_C          420

/* 允许用户设置的最高治疗目标温度，单位 0.1C；450 表示 45.0C。 */
#define APP_MAX_TARGET_TEMP_DECI_C              450

/* 出雾口过温故障阈值（同时监测 BOARD_NTC_OUTLET1 / PB11 与 BOARD_NTC_OUTLET2 / PB12），单位 0.1C；达到 58.0C 立即进入故障保护。 */
#define APP_OUTLET_OVER_TEMP_FAULT_DECI_C       580
#define APP_OUTLET1_OVER_TEMP_FAULT_DECI_C      APP_OUTLET_OVER_TEMP_FAULT_DECI_C

/* 默认治疗时长，单位秒；600 表示默认治疗 10 分钟。 */
#define APP_DEFAULT_TREATMENT_TIME_SEC          600

/* 允许设置的最短治疗时长，单位秒。 */
#define APP_MIN_TREATMENT_TIME_SEC              60

/* 允许设置的最长治疗时长，单位秒。 */
#define APP_MAX_TREATMENT_TIME_SEC              3600

/* 传感器采样任务周期，单位毫秒。 */
#define APP_SENSOR_PERIOD_MS                    20

/* 控制任务周期，单位毫秒；热控、风扇、雾化输出按这个节拍更新。 */
#define APP_CONTROL_PERIOD_MS                   20

/* PB11 Outlet PID 计算周期，单位毫秒；出口温度变化慢，积分不跟随 20ms 控制任务累加。 */
#define APP_HEAT_PID_PERIOD_MS                  2000U

/* 安全检查任务周期，单位毫秒；越小代表保护响应越快。 */
#define APP_SAFETY_PERIOD_MS                    50

/* 上位机遥测状态上报周期，单位毫秒。 */
#define APP_TELEMETRY_PERIOD_MS                 500

/* 雾化板命令应答超时时间，单位毫秒。 */
#define APP_MIST_LOW_WATER_CONFIRM_MS 20000U
#define APP_MIST_WATER_RESTORE_MS 5000U

#define APP_MIST_CMD_TIMEOUT_MS                 250

/* 雾化板 START 命令需要执行同步扫频（~1.59s），使用独立超时避免提前重试触发 BUSY NACK。 */
#define APP_MIST_START_TIMEOUT_MS               2500U

/* 独立看门狗超时时间，单位毫秒（LSI 约 32kHz，调试挂起时由 DBGMCU 自动冻结）。 */
#define APP_WATCHDOG_TIMEOUT_MS                 2000U

/* 雾化板命令失败后的重试次数；连续失败达到离线门槛（3 次完整命令 ≈ 3s / 12 帧）才判离线防 EMI 误报。 */
#define APP_MIST_CMD_RETRY_COUNT                3
#define APP_MIST_OFFLINE_FAILURE_THRESHOLD      3U

/* OTP_RESET/PA7 高电平保持时间，单位毫秒。 */
#define APP_OTP_RESET_HIGH_MS                   1000

/* 上位机心跳超时时间，单位毫秒；超过该时间未收到心跳则认为通信异常。 */
#define APP_HOST_HEARTBEAT_TIMEOUT_MS           3000

/* 是否在 runtime 帧中附带 PID 调试参数；1 表示附带，0 表示不附带。 */
#define APP_HOST_RUNTIME_PID_PARAMS_ENABLE      1

/* 普通 GPIO 输入消抖时间，单位毫秒。 */
#define APP_GPIO_DEBOUNCE_MS                    20

/* 磁铁盖开合独立消抖时间；原始开盖信号仍立即切断输出。 */
#define APP_COVER_DEBOUNCE_MS                   1000

/* 参数变更后延迟保存时间，单位毫秒；用于减少频繁写入非易失存储。 */
#define APP_SETTINGS_SAVE_DELAY_MS              1000

/* 主控与上位机串口接收环形缓冲区大小，单位字节。 */
#define APP_HOST_RX_RING_SIZE                   512

/* 主控与雾化板串口接收环形缓冲区大小，单位字节。 */
#define APP_MIST_RX_RING_SIZE                   256

/* 应用事件队列深度；决定最多可缓存多少个待处理业务事件。 */
#define APP_EVENT_QUEUE_LEN                     32

/* 上位机发送队列深度；决定最多可缓存多少帧待发送给上位机的数据。 */
#define APP_HOST_TX_QUEUE_LEN                   16

/* 雾化板发送队列深度；决定最多可缓存多少条待发送给雾化板的命令。 */
#define APP_MIST_TX_QUEUE_LEN                   8

/* 开机自检保持时间，单位毫秒。 */
#define APP_SELF_TEST_MS                        100U

/* SWD 调试快照发布周期，单位毫秒。 */
#define APP_DEBUG_PUBLISH_PERIOD_MS             100U

/* 风扇 PWM 周期，单位微秒；100 表示 10 kHz PWM。 */
#define FAN_PWM_PERIOD_USEC                     100U

/* 风扇低档占空比，单位百分比。 */
#define FAN_LEVEL_LOW_PERCENT                   30U

/* 风扇中档占空比，单位百分比。 */
#define FAN_LEVEL_MID_PERCENT                   35U

/* 风扇高档占空比，单位百分比。 */
#define FAN_LEVEL_HIGH_PERCENT                  40U

/* PB11 出口温度风扇 PID 周期；风扇只在档位基础值上向上调节。 */
#define APP_FAN_PID_PERIOD_MS                   1000U

/* 风扇 PID 最多在 LOW/MID/HIGH 基础风速上增加 15 个百分点（贴眼堵口短时升温时辅助降温）。 */
#define APP_FAN_PID_MAX_BOOST_PERCENT           15U

/* 风扇 PID 死区（0.1C）；仅当出口超温 > 0.8C 且加热已降为 0 时才增速辅助降温，避免与热控互搏。 */
#define APP_FAN_PID_DEADBAND_DECI_C             8

/* 风扇 PID 默认参数；误差为 (PB11 - 出口目标 - 死区)。 */
#define APP_FAN_PID_KP_DEFAULT_MILLI            4000
#define APP_FAN_PID_KI_DEFAULT_MILLI            0
#define APP_FAN_PID_KD_DEFAULT_MILLI            0
#define APP_FAN_PID_I_LIMIT_DEFAULT_PERMILLE    50

/* 允许上位机写入的风扇 PID 参数范围。 */
#define APP_FAN_PID_KP_MAX_MILLI                20000
#define APP_FAN_PID_KI_MAX_MILLI                5000
#define APP_FAN_PID_KD_MAX_MILLI                5000
#define APP_FAN_PID_I_LIMIT_MAX_PERMILLE        (APP_FAN_PID_MAX_BOOST_PERCENT * 10U)

#if (FAN_LEVEL_LOW_PERCENT > 100U) || (FAN_LEVEL_MID_PERCENT > 100U) || \
	(FAN_LEVEL_HIGH_PERCENT > 100U)
#error "fan base level must be in the range 0..100 percent"
#endif

/* TRIAC 最小触发延时，单位微秒；越小代表越接近全功率导通。 */
#define TRIAC_MIN_DELAY_US                      500U

/* TRIAC 最大触发延时，单位微秒；越大代表越接近最低功率。 */
#define TRIAC_MAX_DELAY_US                      8000U

/* TRIAC 触发脉冲宽度，单位微秒。 */
#define TRIAC_PULSE_WIDTH_US                    100U

/* TRIAC_EN 时间比例控制的最小时间片，单位毫秒。 */
#define APP_TRIAC_POWER_SLICE_MS                12U

/* TRIAC_EN 功率控制窗口包含的时间片数量；12ms * 100 = 1200ms 完整功率窗口。 */
#define APP_TRIAC_POWER_WINDOW_SLICES           100U

/* 串级外环（PB11 出口温度 -> 目标干锅温度修正量 ΔT_pot）默认 PID（CMD 0x28/0x29）：
 * - 基于实机贴眼工况完整辨识模型（L2=5s，τ2=110s，η_eye=0.416，τ1=706s）整定：
 * - Kp = 1.600 (出口差 1.0C 调目标锅温 1.6C，配合预测早收油轨迹与 10s 停滞门控积分)
 * - Ki = 0.045 (每秒积分，仅在 10s 爬坡停滞时开放正向积分，消除贴眼 110s 大滞后过冲)
 * - Kd = 5.000 (对 PB11 测量值微分并一阶滤波，逼近目标 10.0C 内 3 倍上升沿刹车)
 * - i_limit = 180 (外环积分限幅 ±18.0C，单位 0.1C) */
#define APP_HEAT_PID_KP_DEFAULT_MILLI           1600
#define APP_HEAT_PID_KI_DEFAULT_MILLI           60
#define APP_HEAT_PID_KD_DEFAULT_MILLI           5000
#define APP_HEAT_PID_I_LIMIT_DEFAULT            180

/* 串级内环（PA5 干锅温度 -> TRIAC 加热功率，复用原 preheat_pid 槽位 CMD 0x33/0x34）：
 * - 计算周期 200ms（外环 2000ms 的 10 倍快环）
 * - 基于实机干锅辨识模型（a_up=0.0115°C/(s·%)，导热滞后 L1=12.5s，τ1≥700s）整定：
 * - Kp = 2.400 (锅温差 1.0C 输出 2.4% 功率，提前收功率防冲顶)
 * - Ki = 0.045 (每秒积分，配合 2.0C 内环积分分离，爬坡不积风、稳态零静差)
 * - Kd = 5.000 (对 PA5 锅壁升温速率微分刹车，抵消 12.5s 导热滞后)
 * - i_limit = 350 (内环积分限幅 350‰ = 35% 功率) */
#define APP_HEAT_INNER_PID_PERIOD_MS            200U
#define APP_HEAT_INNER_PID_KP_DEFAULT_MILLI     2400
#define APP_HEAT_INNER_PID_KI_DEFAULT_MILLI     45
#define APP_HEAT_INNER_PID_KD_DEFAULT_MILLI     5000
#define APP_HEAT_INNER_PID_I_LIMIT_DEFAULT      350
#define APP_HEAT_INNER_I_SEPARATION_DECI_C      20

#define APP_HEAT_PREHEAT_PID_KP_DEFAULT_MILLI   APP_HEAT_INNER_PID_KP_DEFAULT_MILLI
#define APP_HEAT_PREHEAT_PID_KI_DEFAULT_MILLI   APP_HEAT_INNER_PID_KI_DEFAULT_MILLI
#define APP_HEAT_PREHEAT_PID_KD_DEFAULT_MILLI   APP_HEAT_INNER_PID_KD_DEFAULT_MILLI
#define APP_HEAT_PREHEAT_PID_I_LIMIT_DEFAULT    APP_HEAT_INNER_PID_I_LIMIT_DEFAULT

/* 室温自适应物理锅温前馈（按贴眼真实工况实测传热效率 η_eye ≈ 0.415 标定，防贴眼烫伤）：
 *   pot_ff = T_amb + (target - T_amb) / 0.415 + 雾量微调 + 风量微调
 * 贴眼直落目标不超温；空吹时由 10s 停滞门控外环积分自动平滑补足锅温。 */
#define APP_HEAT_AMBIENT_DEFAULT_DECI_C         240
#define APP_HEAT_AMBIENT_MIN_DECI_C             100
#define APP_HEAT_AMBIENT_MAX_DECI_C             320
#define APP_HEAT_TRANSFER_ETA_PERMILLE          416
#define APP_HEAT_FF_POT_MIST_LOW_DECI_C         (-20)
#define APP_HEAT_FF_POT_MIST_MID_DECI_C           0
#define APP_HEAT_FF_POT_MIST_HIGH_DECI_C         15
#define APP_HEAT_FF_POT_AIR_LOW_DECI_C          (-10)
#define APP_HEAT_FF_POT_AIR_MID_DECI_C            0
#define APP_HEAT_FF_POT_AIR_HIGH_DECI_C          10

/* 串级干锅目标温度安全钳位范围（最高 92.0C，仍低于 95.0C 软断电墙与 100C 红线，同时兼顾 16C 低温冬季环境）。 */
#define APP_HEAT_POT_TARGET_MIN_OFFSET_DECI_C    30
#define APP_HEAT_POT_TARGET_MAX_DECI_C          920

/* 实测稳态维持功率前馈（贴眼 77C 稳态约 6.5%~7.6%，留给内环正积分微调）：
 * LOW/LOW = 50‰ (5.0%)，MID/MID = 65‰ (6.5%)，HIGH/HIGH = 80‰ (8.0%)。 */
#define APP_HEAT_FF_POWER_BASE_PERMILLE          25U
#define APP_HEAT_FF_POWER_MIST_LOW_PERMILLE      15U
#define APP_HEAT_FF_POWER_MIST_MID_PERMILLE      25U
#define APP_HEAT_FF_POWER_MIST_HIGH_PERMILLE     35U
#define APP_HEAT_FF_POWER_AIR_LOW_PERMILLE       10U
#define APP_HEAT_FF_POWER_AIR_MID_PERMILLE       15U
#define APP_HEAT_FF_POWER_AIR_HIGH_PERMILLE      20U

/* 预热完成门槛（满足任一条件即切入正式热疗并开雾：PB11 >= 30.0C 或 PA5 锅壁 >= 60.0C）；
 * 干空气带热能力远弱于水汽，锅壁到 60.0C 即刻开雾可大幅加快出口升温并避免卡死预热。 */
#define APP_HEAT_FULL_POWER_BELOW_DECI_C        300
#define APP_HEAT_PREHEAT_POT_READY_DECI_C       600
#define APP_HEAT_FULL_POWER_PERMILLE            1000U

/* 持续保温：PA5 锅体目标 65.0C，使用比例控制且最大输出 20%；0.2C 回差防临界抖动。 */
#define APP_KEEP_WARM_TARGET_DECI_C              650
#define APP_KEEP_WARM_HYSTERESIS_DECI_C          2
#define APP_KEEP_WARM_KP_MILLI                   9000
#define APP_KEEP_WARM_OUTPUT_MAX_PERMILLE        200U

/* I2C EEPROM 参数。默认按常见 24C02：7-bit 地址 0x50、8-bit 字地址。 */
#define APP_SETTINGS_EEPROM_I2C_ADDR             0x50U
#define APP_SETTINGS_EEPROM_ADDR_WIDTH_BYTES     1U
#define APP_SETTINGS_EEPROM_WRITE_CYCLE_MS       5U

/* A：PB11 加热 PID 阶段的稳态输出上限，单位 permille；默认 200 表示 20%。 */
#define APP_HEAT_PID_OUTPUT_MAX_PERMILLE        200U

/* 极速无超调升温策略参数（基于贴眼 + 空吹双工况实测模型整定）：
 * - 10s 停滞门控积分分离：PB11 在 10s 窗口内仍在明显上升时冻结正向积分，防贴眼 110s 大滞后积风；
 * - 预测早收油轨迹：远温（误差 >= 13.0C）允许临时抬升锅温 +10.0C 加速，误差 13.0C..6.5C 线性回落至前馈，
 *   让 700s 高保温干锅在出口到达 42C 前同步回落到位，实现快升与零超调兼得；
 * - 预测刹车带：PB11 逼近目标（误差 < 10.0C）且仍在升温时，上升沿微分刹车增强至 3 倍；
 * - 动态快升功率包络：误差 >= 4.0C 允许 600‰，4.0C..1.5C 线性收窄，<= 1.5C 回归稳态上限 200‰。 */
#define APP_HEAT_OUTER_I_SEPARATION_DECI_C      20
#define APP_HEAT_OUTER_P_BOOST_MAX_DECI_C       10
#define APP_HEAT_EARLY_BOOST_HIGH_ERR_DECI_C    130
#define APP_HEAT_EARLY_BOOST_LOW_ERR_DECI_C     65
#define APP_HEAT_EARLY_BOOST_MAX_DECI_C         100
#define APP_HEAT_BRAKE_BAND_DECI_C              100
#define APP_HEAT_FAST_RISE_START_ERR_DECI_C     15
#define APP_HEAT_FAST_RISE_FULL_ERR_DECI_C      40
#define APP_HEAT_FAST_RISE_MAX_PERMILLE         600U

/* PA5 干锅限温；达到 95.0C 停热（不报故障），回落到 93.0C 以下恢复加热，防止临界抖动。 */
#define APP_HEAT_PA5_STOP_DECI_C                950
#define APP_HEAT_PA5_RESUME_DECI_C              (APP_HEAT_PA5_STOP_DECI_C - 20)

#if (APP_HEAT_PID_OUTPUT_MAX_PERMILLE > 1000U)
#error "heat PID output limit must be in the range 0..1000 permille"
#endif

#if (APP_HEAT_FULL_POWER_PERMILLE > 1000U)
#error "heat full-power output must be in the range 0..1000 permille"
#endif

#if (APP_KEEP_WARM_OUTPUT_MAX_PERMILLE > 1000U)
#error "keep-warm output limit must be in the range 0..1000 permille"
#endif

#if (APP_SETTINGS_EEPROM_ADDR_WIDTH_BYTES != 1U) && \
	(APP_SETTINGS_EEPROM_ADDR_WIDTH_BYTES != 2U)
#error "EEPROM address width must be one or two bytes"
#endif

/* 允许上位机写入的最大 Kp，按 milli 放大保存。 */
#define APP_HEAT_PID_KP_MAX_MILLI               120000

/* 允许上位机写入的最大 Ki，按 milli 放大保存。 */
#define APP_HEAT_PID_KI_MAX_MILLI               10000

/* 允许上位机写入的最大 Kd，按 milli 放大保存。 */
#define APP_HEAT_PID_KD_MAX_MILLI               5000

/* 允许上位机写入的最大积分限幅，单位 permille。 */
#define APP_HEAT_PID_I_LIMIT_MAX                1000

#endif /* NEBULIZER_APP_CONFIG_H_ */
