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

/* 安全 NTC 低温断路/未连接判定门槛（单位 0.1C）：室内雾化水路不可能 <= -10.0C，防拔线/插座微漏电卡在 -40°C 绕过断路保护。 */
#define APP_NTC_OPEN_TEMP_DECI_C                (-100)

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

/* 雾化板缺水与闭环自恢复参数（雾化板自身已有 5s 低水位防抖再停雾，主控确认 2s 即可同步暂停，消除 20s 假治疗窗口）。 */
#define APP_MIST_LOW_WATER_CONFIRM_MS           2000U
#define APP_MIST_WATER_RESTORE_MS               5000U
#define APP_MIST_RESTART_COOLDOWN_MS            3000U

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

/* 4 线风扇 FG 测速（PA4 下降沿中断）：标准风扇每转 2 脉冲，2500us（12000 RPM 上限）抗 TRIAC EMI 干扰消抖，500ms 刷新 RPM，1s 无脉冲归零。 */
#define APP_FAN_TACH_PULSES_PER_REV             2U
#define APP_FAN_TACH_MIN_PERIOD_US              2500U
#define APP_FAN_RPM_WINDOW_MS                   500U
#define APP_FAN_RPM_STALE_MS                    1000U

/* 4 线风扇 PA4 停转/断线保护与出雾口堵口检测（结合干吹标定 12142 + 实机热雾贴眼 12143/12144 校准）：
 * - 干吹空吹 30%/35%/40% = 3221 / 3706 / 4148 RPM；
 * - 干吹贴眼 30%/35%/40% = 3307 / 3816 / 4275 RPM；
 * - 热雾贴眼 30%/35%/40% = 3356 / 3870 / 4300 RPM（热湿空气密度降低，相对干吹上漂 +25~+55 RPM）；
 * - 干吹堵死 30%/35%/40% = 3593 / 4189 / 4721 RPM（热雾堵死更高）；
 * - 阈值留足热雾贴眼 +189~+330 RPM 裕量，8s 持续确认，并屏蔽起转/切档过渡 5s 及 fan_boost 降温加速期防误报。 */
#define APP_FAN_STARTUP_GRACE_MS                3000U
#define APP_FAN_STALL_MIN_RPM                   300U
#define APP_FAN_STALL_DEBOUNCE_MS               3000U

#define APP_FAN_BLOCK_DETECT_ENABLED            1U
#define APP_FAN_BLOCK_LOW_THR_RPM               3545U
#define APP_FAN_BLOCK_MID_THR_RPM               4125U
#define APP_FAN_BLOCK_HIGH_THR_RPM              4630U
#define APP_FAN_BLOCK_BOOST_SLOPE_RPM_PER_PCT   102U
#define APP_FAN_BLOCK_MAX_PWM_PCT               55U
#define APP_FAN_BLOCK_STEP_BLANK_MS             5000U
#define APP_FAN_BLOCK_RPM_DEBOUNCE_MS           8000U

/* 热力学堵水兜底判据（防半堵/水膜/风扇老化漏报；要求 PB11 >= 5.0C 防异常低温传感器误报为堵塞）。 */
#define APP_THERMAL_BLOCK_MIN_HOT_MS            60000U
#define APP_THERMAL_BLOCK_MIN_OUTLET_DECI_C     50
#define APP_THERMAL_BLOCK_MIN_POT_DECI_C        780
#define APP_THERMAL_BLOCK_MIN_DIFF_DECI_C       520
#define APP_THERMAL_BLOCK_MIN_ERR_DECI_C        80
#define APP_THERMAL_BLOCK_MAX_RISE_20S_DECI_C   18
#define APP_THERMAL_BLOCK_MAX_ETA_PERMILLE      220
#define APP_THERMAL_BLOCK_DEBOUNCE_MS           20000U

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
#define APP_HEAT_INNER_I_SEPARATION_DECI_C      60

#define APP_HEAT_PREHEAT_PID_KP_DEFAULT_MILLI   APP_HEAT_INNER_PID_KP_DEFAULT_MILLI
#define APP_HEAT_PREHEAT_PID_KI_DEFAULT_MILLI   APP_HEAT_INNER_PID_KI_DEFAULT_MILLI
#define APP_HEAT_PREHEAT_PID_KD_DEFAULT_MILLI   APP_HEAT_INNER_PID_KD_DEFAULT_MILLI
#define APP_HEAT_PREHEAT_PID_I_LIMIT_DEFAULT    APP_HEAT_INNER_PID_I_LIMIT_DEFAULT

/* 室温自适应 3×3 物理传热效率矩阵 η[mist][air] (‰) 与维持功率前馈矩阵 P_ff[mist][air] (‰)：
 *   pot_ff = T_amb + (target - T_amb) / η[mist][air]
 * - 索引 [0=低, 1=中, 2=高]，完整覆盖全部 9 种（雾量 × 风量）组合（含非对角线极端档位）；
 * - 中心基准锚定于实机贴眼辨识（中雾/中风 η=416‰，稳态维持功率 65‰）；
 * - 固件在正常稳态运行 30s 后会自动在线平滑微调对应单元格并持久化至 EEPROM（0x40..0x6F）；
 * - 可通过上位机「热控自动整定 -> 4 角全 9 格双线性标定」一次性测出精确 3×3 矩阵并直接替换下表。 */
#define APP_HEAT_AMBIENT_DEFAULT_DECI_C         240
#define APP_HEAT_AMBIENT_MIN_DECI_C             100
#define APP_HEAT_AMBIENT_MAX_DECI_C             320
#define APP_HEAT_TRANSFER_ETA_PERMILLE          395
#define APP_HEAT_ETA_REF_PERMILLE               395U
#define APP_HEAT_ETA_MIN_PERMILLE               250U
#define APP_HEAT_ETA_MAX_PERMILLE               620U
#define APP_HEAT_POWER_FF_MIN_PERMILLE           20U
#define APP_HEAT_POWER_FF_MAX_PERMILLE          250U

/* [mist][air]: 行 = 低雾 / 中雾 / 高雾，列 = 低风 / 中风 / 高风
 * 基于实机 4 角辨识（nebulizer_autotune12143.csv，RMSE 0.03~0.20°C）固化：
 * - 水雾是气道传热主力：雾量每升 1 档，传热效率 η 上升 ~+16‰（所需锅温更低）；
 * - 风量增大缩短锅内滞留时间：风量每升 1 档，η 下降 ~-9‰（所需锅温略高、维持功率增大）。 */
#define APP_HEAT_ETA_MAP_DEFAULT_INIT { \
	{ 388U, 379U, 370U }, /* 低雾: 低风 / 中风 / 高风 */ \
	{ 404U, 395U, 386U }, /* 中雾: 低风 / 中风 / 高风 */ \
	{ 420U, 411U, 402U }, /* 高雾: 低风 / 中风 / 高风 */ \
}

#define APP_HEAT_POWER_FF_MAP_DEFAULT_INIT { \
	{ 48U,  58U,  68U },  /* 低雾: 低风 / 中风 / 高风 */ \
	{ 50U,  60U,  72U },  /* 中雾: 低风 / 中风 / 高风 */ \
	{ 52U,  64U,  76U },  /* 高雾: 低风 / 中风 / 高风 */ \
}

/* 外环增益调度范围（按 η_ref / η[m][a] 自动缩放外环 Kp/Ki，保证 9 格响应阻尼一致）。 */
#define APP_HEAT_GAIN_SCHED_MIN_PERMILLE        750U
#define APP_HEAT_GAIN_SCHED_MAX_PERMILLE        1350U

/* 固件在线稳态自学习参数（仅在无饱和、无故障、连续 30s 紧锁目标 ±0.3C 且温漂极小时平滑更新）。 */
#define APP_HEAT_LEARN_ENABLED                  1U
#define APP_HEAT_LEARN_HOLD_MS                  30000U
#define APP_HEAT_LEARN_COOLDOWN_MS              60000U
#define APP_HEAT_LEARN_ERR_BAND_DECI_C          3
#define APP_HEAT_LEARN_OUTLET_DRIFT_DECI_C      3
#define APP_HEAT_LEARN_POT_DRIFT_DECI_C         6
#define APP_HEAT_LEARN_MIN_POT_ABOVE_AMB_DECI_C 180
#define APP_HEAT_LEARN_ALPHA_PERMILLE           250U
#define APP_HEAT_LEARN_SAVE_DELTA_ETA           8U
#define APP_HEAT_LEARN_SAVE_DELTA_POWER         8U

/* 热机连续使用短期姿态适应（不写 EEPROM，5 分钟内热机重启或切目标温度时无缝沿用当前贴眼效率）。 */
#define APP_HEAT_POSTURE_HOLD_MS                10000U
#define APP_HEAT_POSTURE_MEMORY_TTL_MS          300000U
#define APP_HEAT_POSTURE_COLD_RESET_DECI_C      450
#define APP_HEAT_POSTURE_SCALE_MIN_PERMILLE     780U
#define APP_HEAT_POSTURE_SCALE_MAX_PERMILLE     1250U
#define APP_HEAT_POSTURE_ALPHA_PERMILLE         150U

/* 串级内环跟随抗饱和带（0.1C）：PA5 落后目标锅温超过 3.5C 时冻结外环正积分，防热机重启开局狂积风且不与内环互锁。 */
#define APP_HEAT_INNER_LAG_BAND_DECI_C          35

/* PB10 锅底蓄热（整锅热透）前馈补偿与出口超温硬断热保护（基于实机日志 12151 双表面热模型辨识，RMSE=0.49C）：
 * - 冷锅首轮启动（PB10 - Tamb <= 10.0C）不扣减前馈，保持极速冷机升温；
 * - 长时运行或热锅停机再启动时，热量传导至整个锅底腔体（PB10 升至 36~42C），按 0.34 权重自动下调所需 PA5 锅壁前馈，
 *   并在出口逼近/超出目标 +0.3C 时立即切断加热，彻底消除“锅没降温二次治疗冲 45°C”问题。 */
#define APP_HEAT_SOAK_DEADBAND_DECI_C           100
#define APP_HEAT_SOAK_WEIGHT_PERMILLE           340U
#define APP_HEAT_OUTLET_OVERTEMP_CUTOFF_DECI_C  3

/* 兼容旧宏（供单档参考） */
#define APP_HEAT_FF_POT_MIST_LOW_DECI_C         (-20)
#define APP_HEAT_FF_POT_MIST_MID_DECI_C           0
#define APP_HEAT_FF_POT_MIST_HIGH_DECI_C         15
#define APP_HEAT_FF_POT_AIR_LOW_DECI_C          (-10)
#define APP_HEAT_FF_POT_AIR_MID_DECI_C            0
#define APP_HEAT_FF_POT_AIR_HIGH_DECI_C          10

/* 串级干锅目标温度安全钳位范围（最高 92.0C，仍低于 95.0C 软断电墙与 100C 红线，同时兼顾 16C 低温冬季环境）。 */
#define APP_HEAT_POT_TARGET_MIN_OFFSET_DECI_C    30
#define APP_HEAT_POT_TARGET_MAX_DECI_C          920

/* 实测稳态维持功率前馈参考宏（已由上方 3×3 矩阵取代，保留供兼容参照）。 */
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
#define APP_HEAT_OUTER_P_BOOST_MAX_DECI_C       15
#define APP_HEAT_EARLY_BOOST_HIGH_ERR_DECI_C    130
#define APP_HEAT_EARLY_BOOST_LOW_ERR_DECI_C     65
#define APP_HEAT_EARLY_BOOST_MAX_DECI_C         75
#define APP_HEAT_BRAKE_BAND_DECI_C              100
#define APP_HEAT_FAST_RISE_START_ERR_DECI_C     15
#define APP_HEAT_FAST_RISE_FULL_ERR_DECI_C      80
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
