#include "heat_control.h"

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include <nebulizer/app_config.h>
#include <platform/board_resources.h>
#include <platform/runtime.h>
#include <platform/log.h>

#include <services/heat/triac_control.h>

/*
 * 串级 + 静态前馈热控架构（零新增传感器，完全兼容现有协议槽位）：
 * - 外环（慢环，2000ms，使用 heat_pid / CMD 0x29）：
 *   读取出雾口温度 PB11，结合 (目标温度, 雾量, 风量) 前馈基准锅温，
 *   输出平滑钳位后的干锅目标温度 pot_target_deci_c（<= 92.0C）。
 *   采用连续双向积分 + 遇限/内环饱和抗积分饱和 + 测量值微分低通滤波，
 *   不再在 error <= 0 时暴力清零积分，彻底消除单环锯齿震荡。
 * - 内环（快环，200ms，复用 preheat_pid / CMD 0x34）：
 *   读取干锅温度 PA5，结合 (雾量, 风量) 保守功率前馈，直接驱动 TRIAC 功率。
 *   预热阶段用内环将干锅平滑预充到目标工作锅温，实现预热->正式热疗无扰切换。
 * - 诊断兼容：
 *   heat_diag.output_delay_us 复用上报当前实时干锅目标温度 pot_target_deci_c (0.1C)，
 *   heat_diag.i_term_raw 上报外环锅温积分项 (0.0001C，上位机 /10000 显示 °C)。
 */
struct heat_control_ctx {
	pid_params_t outlet_pid;  /* 外环 PID (PB11 -> ΔT_pot) */
	pid_params_t inner_pid;   /* 内环 PID (PA5 -> TRIAC ‰，复用 preheat_pid 槽位) */
	heat_control_diag_t diag;

	/* 外环状态 */
	int32_t outer_p_raw;
	int32_t outer_i_raw;
	int32_t outer_d_filt_raw;
	int16_t outer_last_meas_deci_c;
	int16_t outer_last_d10_meas;
	int16_t outer_hist_deci_c[5];     /* 最近 5 个外环周期（10s）的 PB11 历史 */
	int16_t outer_pot_hist_deci_c[5]; /* 最近 5 个外环周期（10s）的 PA5 历史，供稳态自学习判稳 */
	uint32_t last_outer_update_ms;
	bool outer_first_sample;

	/* 内环状态 */
	int32_t inner_p_raw;
	int32_t inner_i_raw;
	int32_t inner_d_filt_raw;
	int16_t inner_last_meas_deci_c;
	int16_t pot_target_deci_c;
	uint32_t last_inner_update_ms;
	bool inner_first_sample;
	bool inner_sat_high;
	bool inner_sat_low;

	/* 3×3 物理效率矩阵与在线稳态自学习状态 */
	heat_thermal_map_t thermal_map;
	heat_thermal_map_t persisted_map;
	bool thermal_map_dirty;
	uint16_t posture_eta_scale_permille; /* 短期热机姿态系数 (‰，默认 1000)，热机重启 5min 内保留 */
	bool posture_hold_active;
	uint32_t posture_hold_since_ms;
	uint32_t last_stop_ms;
	bool has_stopped;
	bool mode_valid;
	mist_level_t last_mist_level;
	air_level_t last_air_level;
	bool learn_active;
	uint32_t learn_since_ms;
	bool learn_cooldown_active;
	uint32_t learn_cooldown_until_ms;
	int64_t learn_sum_pot_delta;
	int64_t learn_sum_out_delta;
	uint64_t learn_sum_power_permille;
	uint16_t learn_sample_count;

	/* 室温估计（开机从待机启动时捕获冷态 PB11，用于物理锅温前馈） */
	int16_t ambient_deci_c;
	bool ambient_valid;

	bool pa5_heat_limited;
	bool started_with_hot_pot;
};

static struct heat_control_ctx heat_ctx;

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
	if (v < lo) {
		return lo;
	}
	if (v > hi) {
		return hi;
	}
	return v;
}

static int16_t clamp_i16(int32_t v, int16_t lo, int16_t hi)
{
	if (v < (int32_t)lo) {
		return lo;
	}
	if (v > (int32_t)hi) {
		return hi;
	}
	return (int16_t)v;
}

static int16_t heat_control_pot_target_min(int16_t target_outlet_deci_c)
{
	int32_t lo = (int32_t)target_outlet_deci_c + APP_HEAT_POT_TARGET_MIN_OFFSET_DECI_C;

	return clamp_i16(lo, 0, APP_HEAT_POT_TARGET_MAX_DECI_C);
}

static bool heat_control_mode_indices(mist_level_t mist_level,
				      air_level_t air_level,
				      uint8_t *m_idx,
				      uint8_t *a_idx)
{
	bool valid = true;
	uint8_t m = 1U;
	uint8_t a = 1U;

	switch (mist_level) {
	case MIST_LEVEL_UI_LOW:
		m = 0U;
		break;
	case MIST_LEVEL_UI_MID:
		m = 1U;
		break;
	case MIST_LEVEL_UI_HIGH:
		m = 2U;
		break;
	default:
		valid = false;
		break;
	}

	switch (air_level) {
	case AIR_LEVEL_LOW:
		a = 0U;
		break;
	case AIR_LEVEL_MID:
		a = 1U;
		break;
	case AIR_LEVEL_HIGH:
		a = 2U;
		break;
	default:
		valid = false;
		break;
	}

	if (m_idx != NULL) {
		*m_idx = m;
	}
	if (a_idx != NULL) {
		*a_idx = a;
	}
	return valid;
}

static bool heat_control_thermal_map_valid(const heat_thermal_map_t *map)
{
	if (map == NULL) {
		return false;
	}
	for (uint8_t m = 0U; m < 3U; ++m) {
		for (uint8_t a = 0U; a < 3U; ++a) {
			uint16_t eta = map->eta_permille[m][a];
			uint16_t pwr = map->power_ff_permille[m][a];

			if ((eta < APP_HEAT_ETA_MIN_PERMILLE) ||
			    (eta > APP_HEAT_ETA_MAX_PERMILLE) ||
			    (pwr < APP_HEAT_POWER_FF_MIN_PERMILLE) ||
			    (pwr > APP_HEAT_POWER_FF_MAX_PERMILLE)) {
				return false;
			}
		}
	}
	return true;
}

void heat_control_get_default_thermal_map(heat_thermal_map_t *map)
{
	static const uint16_t default_eta[3][3] = APP_HEAT_ETA_MAP_DEFAULT_INIT;
	static const uint16_t default_pwr[3][3] = APP_HEAT_POWER_FF_MAP_DEFAULT_INIT;

	if (map == NULL) {
		return;
	}
	memcpy(map->eta_permille, default_eta, sizeof(default_eta));
	memcpy(map->power_ff_permille, default_pwr, sizeof(default_pwr));
}

static uint16_t heat_control_lookup_eta_permille(mist_level_t mist_level,
						 air_level_t air_level)
{
	uint8_t m = 1U;
	uint8_t a = 1U;
	uint16_t eta;

	(void)heat_control_mode_indices(mist_level, air_level, &m, &a);
	eta = heat_ctx.thermal_map.eta_permille[m][a];
	if ((eta < APP_HEAT_ETA_MIN_PERMILLE) || (eta > APP_HEAT_ETA_MAX_PERMILLE)) {
		eta = APP_HEAT_ETA_REF_PERMILLE;
	}
	if ((heat_ctx.posture_eta_scale_permille >= APP_HEAT_POSTURE_SCALE_MIN_PERMILLE) &&
	    (heat_ctx.posture_eta_scale_permille <= APP_HEAT_POSTURE_SCALE_MAX_PERMILLE) &&
	    (heat_ctx.posture_eta_scale_permille != 1000U)) {
		uint32_t scaled = ((uint32_t)eta * (uint32_t)heat_ctx.posture_eta_scale_permille + 500U) / 1000U;

		if (scaled < APP_HEAT_ETA_MIN_PERMILLE) {
			scaled = APP_HEAT_ETA_MIN_PERMILLE;
		} else if (scaled > APP_HEAT_ETA_MAX_PERMILLE) {
			scaled = APP_HEAT_ETA_MAX_PERMILLE;
		}
		eta = (uint16_t)scaled;
	}
	return eta;
}

static uint32_t heat_control_gain_scale_permille(uint16_t eta_permille)
{
	uint32_t scale = ((uint32_t)APP_HEAT_ETA_REF_PERMILLE * 1000U) /
			 ((eta_permille > 0U) ? (uint32_t)eta_permille : APP_HEAT_ETA_REF_PERMILLE);

	if (scale < APP_HEAT_GAIN_SCHED_MIN_PERMILLE) {
		scale = APP_HEAT_GAIN_SCHED_MIN_PERMILLE;
	} else if (scale > APP_HEAT_GAIN_SCHED_MAX_PERMILLE) {
		scale = APP_HEAT_GAIN_SCHED_MAX_PERMILLE;
	}
	return scale;
}

static int16_t heat_control_calc_soak_excess(const telemetry_status_t *status)
{
	int16_t pot_bottom;
	int32_t excess;

	if ((status == NULL) ||
	    status->sensors.ntc_open[BOARD_NTC_POWER_STAGE] ||
	    status->sensors.ntc_short[BOARD_NTC_POWER_STAGE]) {
		return 0;
	}
	pot_bottom = status->sensors.ntc_deci_c[BOARD_NTC_POWER_STAGE];
	if (pot_bottom <= APP_NTC_OPEN_TEMP_DECI_C) {
		return 0;
	}
	excess = (int32_t)pot_bottom - (int32_t)heat_ctx.ambient_deci_c -
		 APP_HEAT_SOAK_DEADBAND_DECI_C;
	return clamp_i16(excess, 0, 450);
}

static int16_t heat_control_calc_soak_comp(int16_t soak_excess_deci_c)
{
	if (soak_excess_deci_c <= 0) {
		return 0;
	}
	return (int16_t)(((int32_t)soak_excess_deci_c *
			  (int32_t)APP_HEAT_SOAK_WEIGHT_PERMILLE + 500) / 1000);
}

/*
 * 室温 + PB10 整锅蓄热自适应 3×3 物理锅温前馈：
 *   T_pot,ff = T_amb + max(0, target - T_amb - soak_comp(PB10)) / η[mist][air]
 * 单一公式同时覆盖冷机极速升温、长时整锅热透及热锅停机再启动零超调。
 */
static int16_t heat_control_calc_pot_ff(int16_t target_outlet_deci_c,
					mist_level_t mist_level,
					air_level_t air_level,
					int16_t soak_excess_deci_c)
{
	int32_t amb = (int32_t)heat_ctx.ambient_deci_c;
	int32_t soak_comp = (int32_t)heat_control_calc_soak_comp(soak_excess_deci_c);
	int32_t delta = (int32_t)target_outlet_deci_c - amb - soak_comp;
	uint16_t eta = heat_control_lookup_eta_permille(mist_level, air_level);
	int32_t pot;

	if (delta < 0) {
		delta = 0;
	}
	pot = amb + ((delta * 1000) / (int32_t)eta);

	return clamp_i16(pot,
			 heat_control_pot_target_min(target_outlet_deci_c),
			 APP_HEAT_POT_TARGET_MAX_DECI_C);
}

/*
 * 3×3 静态维持功率前馈：切档 200ms 内即刻调整基础维持功率（‰），抑制切档瞬态跌落/冲顶。
 */
static uint16_t heat_control_calc_power_ff(mist_level_t mist_level, air_level_t air_level)
{
	uint8_t m = 1U;
	uint8_t a = 1U;
	uint16_t power;

	if (!heat_control_mode_indices(mist_level, air_level, &m, &a)) {
		return 0U;
	}
	power = heat_ctx.thermal_map.power_ff_permille[m][a];
	if (power > APP_HEAT_PID_OUTPUT_MAX_PERMILLE) {
		power = APP_HEAT_PID_OUTPUT_MAX_PERMILLE;
	}
	return power;
}

static void heat_control_reset_learn(void)
{
	heat_ctx.learn_active = false;
	heat_ctx.learn_since_ms = 0U;
	heat_ctx.learn_sum_pot_delta = 0;
	heat_ctx.learn_sum_out_delta = 0;
	heat_ctx.learn_sum_power_permille = 0U;
	heat_ctx.learn_sample_count = 0U;
}

static int16_t abs_i16(int16_t v)
{
	return (v < 0) ? (int16_t)(-v) : v;
}

static uint16_t abs_diff_u16(uint16_t a, uint16_t b)
{
	return (a >= b) ? (uint16_t)(a - b) : (uint16_t)(b - a);
}

/*
 * 短期热机姿态效率跟踪（仅驻留 RAM，不写 EEPROM）：
 * - 当出口贴近目标 (±0.5C) 且平稳 (|d10| <= 0.2C) 持续 10s 时，平滑跟踪当前贴眼松紧系数；
 * - 用户停机并在 5 分钟内重设目标温度（如 39°C -> 42°C）时自动沿用，彻底消除二次启动超调；
 * - 停机超 5 分钟或锅体冷透 (< 45°C) 自动复位回 1000‰。
 */
static void heat_control_posture_update(const telemetry_status_t *status,
					int16_t target_temp,
					int16_t outlet_temp,
					int16_t kettle_temp,
					int16_t soak_excess_deci_c,
					int16_t error_out,
					int16_t d10_meas,
					int16_t d10_pot,
					int32_t i_limit_raw,
					int16_t *pot_ff_inout,
					uint32_t now_ms)
{
	uint8_t m = 1U;
	uint8_t a = 1U;
	int16_t soak_comp = heat_control_calc_soak_comp(soak_excess_deci_c);
	int16_t pot_above_amb = kettle_temp - heat_ctx.ambient_deci_c;
	int16_t out_above_amb = (int16_t)((int32_t)outlet_temp -
					  (int32_t)heat_ctx.ambient_deci_c -
					  (int32_t)soak_comp);

	if (!heat_control_mode_indices(status->config.mist_level,
				       status->config.air_level, &m, &a)) {
		heat_ctx.posture_hold_active = false;
		return;
	}

	/* 传热效率 η = (PB11 - Tamb - soak_comp)/(PA5 - Tamb) 扣除 PB10 蓄热分量，
	 * 保证无论冷锅还是热透锅都能无偏跟踪真实贴眼松紧系数。 */
	bool near_steady = (status->fault == FAULT_NONE) &&
			   !status->maintenance.active &&
			   !heat_ctx.pa5_heat_limited &&
			   (abs_i16(error_out) <= 10) &&
			   (abs_i16(d10_meas) <= 2) &&
			   (abs_i16(d10_pot) <= 8) &&
			   (pot_above_amb >= APP_HEAT_LEARN_MIN_POT_ABOVE_AMB_DECI_C) &&
			   (out_above_amb >= 80);

	if (!near_steady) {
		heat_ctx.posture_hold_active = false;
		return;
	}

	if (!heat_ctx.posture_hold_active) {
		heat_ctx.posture_hold_active = true;
		heat_ctx.posture_hold_since_ms = now_ms;
		return;
	}

	if ((uint32_t)(now_ms - heat_ctx.posture_hold_since_ms) < APP_HEAT_POSTURE_HOLD_MS) {
		return;
	}

	int32_t eta_inst = ((int32_t)out_above_amb * 1000) / (int32_t)pot_above_amb;
	uint16_t base_eta = heat_ctx.thermal_map.eta_permille[m][a];

	if ((eta_inst >= (int32_t)APP_HEAT_ETA_MIN_PERMILLE) &&
	    (eta_inst <= (int32_t)APP_HEAT_ETA_MAX_PERMILLE) &&
	    (base_eta > 0U)) {
		int32_t meas_scale = clamp_i32((eta_inst * 1000) / (int32_t)base_eta,
					       APP_HEAT_POSTURE_SCALE_MIN_PERMILLE,
					       APP_HEAT_POSTURE_SCALE_MAX_PERMILLE);
		int32_t alpha = (int32_t)APP_HEAT_POSTURE_ALPHA_PERMILLE;
		int32_t keep = 1000 - alpha;
		int32_t new_scale = ((int32_t)heat_ctx.posture_eta_scale_permille * keep +
				     meas_scale * alpha + 500) / 1000;
		int16_t old_pot_ff = *pot_ff_inout;

		heat_ctx.posture_eta_scale_permille = (uint16_t)clamp_i32(
			new_scale,
			APP_HEAT_POSTURE_SCALE_MIN_PERMILLE,
			APP_HEAT_POSTURE_SCALE_MAX_PERMILLE);

		int16_t new_pot_ff = heat_control_calc_pot_ff(target_temp,
							      status->config.mist_level,
							      status->config.air_level,
							      soak_excess_deci_c);
		heat_ctx.outer_i_raw = clamp_i32(heat_ctx.outer_i_raw -
						 ((int32_t)(new_pot_ff - old_pot_ff) * 1000),
						 -i_limit_raw, i_limit_raw);
		*pot_ff_inout = new_pot_ff;
	}
}

/*
 * 固件在线稳态自学习：
 * - 在正常热疗无饱和、无故障且连续 30s 紧锁目标 ±0.3C（出口与锅温均平稳）时，
 *   反算扣除锅底热浸后的当前 [mist][air] 冷基准传热效率 η 与维持功率，按 0.75 旧 + 0.25 新平滑微调；
 * - 同步执行无扰积分补偿（outer_I -= Δpot_ff），学习瞬间锅温目标纹丝不动；
 * - 变化达到门槛后置 dirty 标志，由主循环延迟落盘到 EEPROM（0x40..0x6F）。
 */
static void heat_control_learn_update(const telemetry_status_t *status,
				      int16_t target_temp,
				      int16_t outlet_temp,
				      int16_t kettle_temp,
				      int16_t soak_excess_deci_c,
				      int16_t error_out,
				      int16_t d10_meas,
				      int16_t d10_pot,
				      int32_t i_limit_raw,
				      int16_t *pot_ff_inout,
				      uint32_t now_ms)
{
#if APP_HEAT_LEARN_ENABLED
	uint8_t m = 1U;
	uint8_t a = 1U;

	if (!heat_control_mode_indices(status->config.mist_level,
				       status->config.air_level, &m, &a)) {
		heat_control_reset_learn();
		return;
	}
	if (heat_ctx.learn_cooldown_active &&
	    ((int32_t)(now_ms - heat_ctx.learn_cooldown_until_ms) < 0)) {
		heat_control_reset_learn();
		return;
	}
	heat_ctx.learn_cooldown_active = false;

	int16_t soak_comp = heat_control_calc_soak_comp(soak_excess_deci_c);
	int16_t pot_above_amb = kettle_temp - heat_ctx.ambient_deci_c;
	int16_t out_above_amb = (int16_t)((int32_t)outlet_temp -
					  (int32_t)heat_ctx.ambient_deci_c -
					  (int32_t)soak_comp);
	bool steady = (status->fault == FAULT_NONE) &&
		      !status->maintenance.active &&
		      !heat_ctx.pa5_heat_limited &&
		      !heat_ctx.inner_sat_high &&
		      !heat_ctx.inner_sat_low &&
		      (abs_i16(error_out) <= APP_HEAT_LEARN_ERR_BAND_DECI_C) &&
		      (abs_i16(d10_meas) <= APP_HEAT_LEARN_OUTLET_DRIFT_DECI_C) &&
		      (abs_i16(d10_pot) <= APP_HEAT_LEARN_POT_DRIFT_DECI_C) &&
		      (pot_above_amb >= APP_HEAT_LEARN_MIN_POT_ABOVE_AMB_DECI_C) &&
		      (out_above_amb >= 50);

	if (!steady) {
		heat_control_reset_learn();
		return;
	}

	if (!heat_ctx.learn_active) {
		heat_ctx.learn_active = true;
		heat_ctx.learn_since_ms = now_ms;
		heat_ctx.learn_sum_pot_delta = 0;
		heat_ctx.learn_sum_out_delta = 0;
		heat_ctx.learn_sum_power_permille = 0U;
		heat_ctx.learn_sample_count = 0U;
	}

	heat_ctx.learn_sum_pot_delta += (int64_t)pot_above_amb;
	heat_ctx.learn_sum_out_delta += (int64_t)out_above_amb;
	heat_ctx.learn_sum_power_permille += (uint64_t)heat_ctx.diag.output_permille;
	heat_ctx.learn_sample_count++;

	if (((uint32_t)(now_ms - heat_ctx.learn_since_ms) < APP_HEAT_LEARN_HOLD_MS) ||
	    (heat_ctx.learn_sample_count < 15U) ||
	    (heat_ctx.learn_sum_pot_delta <= 0)) {
		return;
	}

	int64_t eta_meas = (heat_ctx.learn_sum_out_delta * 1000) / heat_ctx.learn_sum_pot_delta;
	int64_t pwr_meas = (int64_t)(heat_ctx.learn_sum_power_permille /
				     heat_ctx.learn_sample_count);

	if ((eta_meas >= (int64_t)APP_HEAT_ETA_MIN_PERMILLE) &&
	    (eta_meas <= (int64_t)APP_HEAT_ETA_MAX_PERMILLE) &&
	    (pwr_meas >= (int64_t)APP_HEAT_POWER_FF_MIN_PERMILLE) &&
	    (pwr_meas <= (int64_t)APP_HEAT_POWER_FF_MAX_PERMILLE)) {
		uint16_t old_eta = heat_ctx.thermal_map.eta_permille[m][a];
		uint16_t old_pwr = heat_ctx.thermal_map.power_ff_permille[m][a];
		int32_t alpha = (int32_t)APP_HEAT_LEARN_ALPHA_PERMILLE;
		int32_t keep = 1000 - alpha;

		int32_t new_eta = ((int32_t)old_eta * keep + (int32_t)eta_meas * alpha + 500) / 1000;
		int32_t pwr_ff_meas = clamp_i32(((int32_t)pwr_meas * 850 + 500) / 1000,
						APP_HEAT_POWER_FF_MIN_PERMILLE,
						APP_HEAT_POWER_FF_MAX_PERMILLE);
		int32_t new_pwr = ((int32_t)old_pwr * keep + pwr_ff_meas * alpha + 500) / 1000;

		new_eta = clamp_i32(new_eta, APP_HEAT_ETA_MIN_PERMILLE, APP_HEAT_ETA_MAX_PERMILLE);
		new_pwr = clamp_i32(new_pwr, APP_HEAT_POWER_FF_MIN_PERMILLE, APP_HEAT_POWER_FF_MAX_PERMILLE);

		int16_t old_pot_ff = *pot_ff_inout;
		heat_ctx.thermal_map.eta_permille[m][a] = (uint16_t)new_eta;
		heat_ctx.thermal_map.power_ff_permille[m][a] = (uint16_t)new_pwr;
		/* 将已吸收进永久 3×3 表的变化同步从短期姿态系数中扣除，避免双重叠加。 */
		if (new_eta > 0) {
			int32_t rebased = ((int32_t)heat_ctx.posture_eta_scale_permille *
					   (int32_t)old_eta + (new_eta / 2)) / new_eta;
			heat_ctx.posture_eta_scale_permille = (uint16_t)clamp_i32(
				rebased,
				APP_HEAT_POSTURE_SCALE_MIN_PERMILLE,
				APP_HEAT_POSTURE_SCALE_MAX_PERMILLE);
		}

		int16_t new_pot_ff = heat_control_calc_pot_ff(target_temp,
							      status->config.mist_level,
							      status->config.air_level,
							      soak_excess_deci_c);
		/* 无扰学习补偿：把前馈基准变化同步扣减到外环积分，保证锅温目标不跳变。 */
		heat_ctx.outer_i_raw = clamp_i32(heat_ctx.outer_i_raw -
						 ((int32_t)(new_pot_ff - old_pot_ff) * 1000),
						 -i_limit_raw, i_limit_raw);
		*pot_ff_inout = new_pot_ff;

		if ((abs_diff_u16((uint16_t)new_eta, heat_ctx.persisted_map.eta_permille[m][a]) >=
		     APP_HEAT_LEARN_SAVE_DELTA_ETA) ||
		    (abs_diff_u16((uint16_t)new_pwr, heat_ctx.persisted_map.power_ff_permille[m][a]) >=
		     APP_HEAT_LEARN_SAVE_DELTA_POWER)) {
			heat_ctx.thermal_map_dirty = true;
		}
		LOG_INF("heat online learn [%u][%u]: eta %u->%d pwr_ff %u->%d",
			(unsigned int)m, (unsigned int)a,
			(unsigned int)old_eta, (int)new_eta,
			(unsigned int)old_pwr, (int)new_pwr);
	}

	heat_control_reset_learn();
	heat_ctx.learn_cooldown_active = true;
	heat_ctx.learn_cooldown_until_ms = now_ms + APP_HEAT_LEARN_COOLDOWN_MS;
#else
	(void)status;
	(void)target_temp;
	(void)outlet_temp;
	(void)kettle_temp;
	(void)soak_excess_deci_c;
	(void)error_out;
	(void)d10_meas;
	(void)d10_pot;
	(void)i_limit_raw;
	(void)pot_ff_inout;
	(void)now_ms;
#endif
}

/*
 * 动态快升功率包络：
 * - 出口温度远离目标（误差 >= 3.0C）时放开至快升上限，加速干锅蓄热与出口升温；
 * - 进入 3.0C..1.0C 逼近区后线性收窄；
 * - 进入目标 1.0C 范围内严格回归稳态上限，保证平稳控温与零超调。
 */
static uint16_t heat_control_calc_running_max_permille(int16_t error_out)
{
	uint16_t steady_max = APP_HEAT_PID_OUTPUT_MAX_PERMILLE;
	uint16_t fast_max = (APP_HEAT_FAST_RISE_MAX_PERMILLE > steady_max) ?
			    APP_HEAT_FAST_RISE_MAX_PERMILLE : steady_max;

	if (error_out <= APP_HEAT_FAST_RISE_START_ERR_DECI_C) {
		return steady_max;
	}
	if (error_out >= APP_HEAT_FAST_RISE_FULL_ERR_DECI_C) {
		return fast_max;
	}

	uint32_t span = (uint32_t)(APP_HEAT_FAST_RISE_FULL_ERR_DECI_C -
				   APP_HEAT_FAST_RISE_START_ERR_DECI_C);
	uint32_t offset = (uint32_t)(error_out - APP_HEAT_FAST_RISE_START_ERR_DECI_C);
	return (uint16_t)(steady_max + (((uint32_t)(fast_max - steady_max) * offset) / span));
}

static void heat_control_reset_outer(void)
{
	heat_ctx.outer_p_raw = 0;
	heat_ctx.outer_i_raw = 0;
	heat_ctx.outer_d_filt_raw = 0;
	heat_ctx.outer_last_meas_deci_c = 0;
	heat_ctx.outer_last_d10_meas = 0;
	memset(heat_ctx.outer_hist_deci_c, 0, sizeof(heat_ctx.outer_hist_deci_c));
	memset(heat_ctx.outer_pot_hist_deci_c, 0, sizeof(heat_ctx.outer_pot_hist_deci_c));
	heat_ctx.last_outer_update_ms = 0U;
	heat_ctx.outer_first_sample = true;
	heat_ctx.mode_valid = false;
	heat_ctx.learn_cooldown_active = false;
	heat_ctx.posture_hold_active = false;
	heat_ctx.posture_hold_since_ms = 0U;
	heat_control_reset_learn();
}

static void heat_control_reset_inner(void)
{
	heat_ctx.inner_p_raw = 0;
	heat_ctx.inner_i_raw = 0;
	heat_ctx.inner_d_filt_raw = 0;
	heat_ctx.inner_last_meas_deci_c = 0;
	heat_ctx.pot_target_deci_c = 0;
	heat_ctx.last_inner_update_ms = 0U;
	heat_ctx.inner_first_sample = true;
	heat_ctx.inner_sat_high = false;
	heat_ctx.inner_sat_low = false;
}

static void heat_control_reset_all(void)
{
	memset(&heat_ctx.diag, 0, sizeof(heat_ctx.diag));
	heat_ctx.diag.phase = HEAT_CONTROL_PHASE_IDLE;
	heat_ctx.started_with_hot_pot = false;
	heat_control_reset_outer();
	heat_control_reset_inner();
}

static void heat_control_prepare_phase(heat_control_phase_t phase)
{
	heat_control_phase_t prev = heat_ctx.diag.phase;

	if (prev == phase) {
		return;
	}

	/* 预热 -> 正式热疗无扰交接：保留内环锅温跟踪状态，仅复位外环起步。 */
	if ((prev == HEAT_CONTROL_PHASE_PB11_FULL_POWER) &&
	    (phase == HEAT_CONTROL_PHASE_PB11_OUTLET)) {
		heat_control_reset_outer();
		heat_ctx.diag.phase = phase;
		return;
	}

	memset(&heat_ctx.diag, 0, sizeof(heat_ctx.diag));
	heat_ctx.diag.phase = phase;
	heat_control_reset_outer();
	heat_control_reset_inner();
}

static bool heat_control_pid_valid(const pid_params_t *pid)
{
	if (pid == NULL) {
		return false;
	}

	return (pid->kp_milli >= 0) && (pid->kp_milli <= APP_HEAT_PID_KP_MAX_MILLI) &&
	       (pid->ki_milli >= 0) && (pid->ki_milli <= APP_HEAT_PID_KI_MAX_MILLI) &&
	       (pid->kd_milli >= 0) && (pid->kd_milli <= APP_HEAT_PID_KD_MAX_MILLI) &&
	       (pid->integral_limit_permille >= 0) &&
	       (pid->integral_limit_permille <= APP_HEAT_PID_I_LIMIT_MAX);
}

/*
 * 内环单步更新：根据干锅目标温度 pot_target_deci_c 和实测 PA5 温度计算 TRIAC 功率 (‰)。
 */
static uint16_t heat_control_step_inner(int16_t pot_target_deci_c,
					int16_t kettle_temp_deci_c,
					uint16_t power_ff_permille,
					uint16_t output_max_permille,
					uint32_t now_ms)
{
	const pid_params_t *pid = &heat_ctx.inner_pid;
	int16_t error_pot = pot_target_deci_c - kettle_temp_deci_c;
	int32_t ff_raw = (int32_t)power_ff_permille * 1000;
	int32_t max_raw = (int32_t)output_max_permille * 1000;
	uint32_t elapsed_ms = (heat_ctx.last_inner_update_ms == 0U) ?
			      APP_HEAT_INNER_PID_PERIOD_MS :
			      (now_ms - heat_ctx.last_inner_update_ms);

	heat_ctx.pot_target_deci_c = pot_target_deci_c;

	if (elapsed_ms >= APP_HEAT_INNER_PID_PERIOD_MS) {
		int32_t i_limit_permille = pid->integral_limit_permille;
		int32_t i_pos_limit_raw;
		int32_t i_neg_limit_raw;
		int64_t integral_raw;
		int32_t candidate_i_raw;
		int32_t output_candidate;

		heat_ctx.last_inner_update_ms = now_ms;
		heat_ctx.inner_p_raw = pid->kp_milli * error_pot;

		if (heat_ctx.inner_first_sample) {
			heat_ctx.inner_d_filt_raw = 0;
		} else {
			int16_t d_meas = kettle_temp_deci_c - heat_ctx.inner_last_meas_deci_c;
			int64_t d_inst = -((int64_t)pid->kd_milli * d_meas * 1000) /
					 (int64_t)elapsed_ms;
			heat_ctx.inner_d_filt_raw =
				(heat_ctx.inner_d_filt_raw + (int32_t)d_inst) / 2;
		}
		heat_ctx.inner_last_meas_deci_c = kettle_temp_deci_c;
		heat_ctx.inner_first_sample = false;

		if (i_limit_permille > (int32_t)output_max_permille) {
			i_limit_permille = (int32_t)output_max_permille;
		}
		i_pos_limit_raw = i_limit_permille * 1000;
		/* 允许负积分最高抵消全部前馈功率，防止前馈偏高时锅温产生静差。 */
		i_neg_limit_raw = -ff_raw;
		if (i_neg_limit_raw < -i_pos_limit_raw) {
			i_neg_limit_raw = -i_pos_limit_raw;
		}

		integral_raw = (int64_t)heat_ctx.inner_i_raw +
			       ((int64_t)pid->ki_milli * error_pot * (int64_t)elapsed_ms) / 1000;
		if (integral_raw > i_pos_limit_raw) {
			integral_raw = i_pos_limit_raw;
		}
		if (integral_raw < i_neg_limit_raw) {
			integral_raw = i_neg_limit_raw;
		}
		candidate_i_raw = (int32_t)integral_raw;

		/* 条件抗积分饱和 + 内环大误差爬坡积分分离（远离目标锅温 > 2.0C 时不正向积风，消除 88->92C 过冲）。 */
		output_candidate = ff_raw + heat_ctx.inner_p_raw + candidate_i_raw +
				   heat_ctx.inner_d_filt_raw;
		bool block_inner_up = ((output_candidate > max_raw) ||
				       (error_pot > APP_HEAT_INNER_I_SEPARATION_DECI_C)) &&
				      (candidate_i_raw > heat_ctx.inner_i_raw);
		bool block_inner_dn = (output_candidate < 0) &&
				      (candidate_i_raw < heat_ctx.inner_i_raw);
		if (!block_inner_up && !block_inner_dn) {
			heat_ctx.inner_i_raw = candidate_i_raw;
		} else {
			/* 确保在上限收缩（如预热->热疗交接）时现有积分同步收敛进新限幅。 */
			heat_ctx.inner_i_raw = clamp_i32(heat_ctx.inner_i_raw,
							 i_neg_limit_raw, i_pos_limit_raw);
		}
	}

	int32_t output_raw = ff_raw + heat_ctx.inner_p_raw + heat_ctx.inner_i_raw +
			     heat_ctx.inner_d_filt_raw;

	heat_ctx.inner_sat_high = output_raw >= max_raw;
	heat_ctx.inner_sat_low = output_raw <= 0;

	if (output_raw <= 0) {
		return 0U;
	}

	uint32_t output_permille = (uint32_t)(output_raw / 1000);
	if (output_permille > output_max_permille) {
		output_permille = output_max_permille;
	}
	return (uint16_t)output_permille;
}

int heat_control_init(void)
{
	memset(&heat_ctx, 0, sizeof(heat_ctx));
	heat_ctx.outlet_pid.kp_milli = APP_HEAT_PID_KP_DEFAULT_MILLI;
	heat_ctx.outlet_pid.ki_milli = APP_HEAT_PID_KI_DEFAULT_MILLI;
	heat_ctx.outlet_pid.kd_milli = APP_HEAT_PID_KD_DEFAULT_MILLI;
	heat_ctx.outlet_pid.integral_limit_permille = APP_HEAT_PID_I_LIMIT_DEFAULT;

	heat_ctx.inner_pid.kp_milli = APP_HEAT_INNER_PID_KP_DEFAULT_MILLI;
	heat_ctx.inner_pid.ki_milli = APP_HEAT_INNER_PID_KI_DEFAULT_MILLI;
	heat_ctx.inner_pid.kd_milli = APP_HEAT_INNER_PID_KD_DEFAULT_MILLI;
	heat_ctx.inner_pid.integral_limit_permille = APP_HEAT_INNER_PID_I_LIMIT_DEFAULT;

	heat_control_get_default_thermal_map(&heat_ctx.thermal_map);
	heat_ctx.persisted_map = heat_ctx.thermal_map;
	heat_ctx.thermal_map_dirty = false;
	heat_ctx.posture_eta_scale_permille = 1000U;
	heat_ctx.has_stopped = false;
	heat_ctx.last_stop_ms = 0U;

	heat_ctx.ambient_deci_c = APP_HEAT_AMBIENT_DEFAULT_DECI_C;
	heat_ctx.ambient_valid = false;

	heat_control_reset_all();
	return triac_control_init();
}

fault_code_t heat_control_step(const telemetry_status_t *status)
{
	heat_control_phase_t phase;
	heat_control_phase_t previous_phase;
	int16_t outlet_temp;
	int16_t kettle_temp;
	int16_t outlet2_temp;
	int16_t target_temp;
	int16_t error_out;
	int16_t soak_excess;
	int16_t pot_ff;
	int16_t pot_min;
	int16_t pot_target;
	uint16_t power_ff;
	uint16_t output_max_permille;
	uint16_t output_permille;
	uint32_t now_ms;
	bool was_limited;

	if (status == NULL) {
		return FAULT_INIT_FAILED;
	}

	outlet_temp = status->sensors.ntc_deci_c[BOARD_NTC_OUTLET1];
	kettle_temp = status->sensors.ntc_deci_c[BOARD_NTC_KETTLE];
	outlet2_temp = status->sensors.ntc_deci_c[BOARD_NTC_OUTLET2];

	if ((status->config.mode != TREATMENT_MODE_HOT) ||
	    ((status->state != TREATMENT_STATE_PREHEATING) &&
	     (status->state != TREATMENT_STATE_RUNNING_HOT))) {
		heat_control_stop();
		return FAULT_NONE;
	}

	/* Wait for the first complete ADC snapshot before driving the heater. */
	if (status->sensors.ntc_raw_max == 0U) {
		heat_control_stop();
		return FAULT_NONE;
	}

	if (status->sensors.ntc_open[BOARD_NTC_OUTLET1] ||
	    status->sensors.ntc_open[BOARD_NTC_KETTLE] ||
	    status->sensors.ntc_open[BOARD_NTC_OUTLET2] ||
	    (outlet_temp <= APP_NTC_OPEN_TEMP_DECI_C) ||
	    (kettle_temp <= APP_NTC_OPEN_TEMP_DECI_C) ||
	    (outlet2_temp <= APP_NTC_OPEN_TEMP_DECI_C)) {
		heat_control_stop();
		return FAULT_SENSOR_NTC_OPEN;
	}

	if (status->sensors.ntc_short[BOARD_NTC_OUTLET1] ||
	    status->sensors.ntc_short[BOARD_NTC_KETTLE] ||
	    status->sensors.ntc_short[BOARD_NTC_OUTLET2]) {
		heat_control_stop();
		return FAULT_SENSOR_NTC_SHORT;
	}

	if ((outlet_temp >= APP_OUTLET_OVER_TEMP_FAULT_DECI_C) ||
	    (outlet2_temp >= APP_OUTLET_OVER_TEMP_FAULT_DECI_C)) {
		heat_control_stop();
		return FAULT_OVER_TEMP;
	}

	now_ms = runtime_now_ms();
	phase = (status->state == TREATMENT_STATE_PREHEATING) ?
		HEAT_CONTROL_PHASE_PB11_FULL_POWER : HEAT_CONTROL_PHASE_PB11_OUTLET;

	target_temp = (int16_t)status->config.target_temp_deci_c;
	error_out = target_temp - outlet_temp;

	previous_phase = heat_ctx.diag.phase;
	/* 从待机或持续保温启动新疗程时检查姿态记忆有效期：冷机、停机超 5 分钟均复位回 1000‰。 */
	if ((previous_phase == HEAT_CONTROL_PHASE_IDLE) ||
	    (previous_phase == HEAT_CONTROL_PHASE_PA5_KEEP_WARM)) {
		bool cold_pot = kettle_temp < APP_HEAT_POSTURE_COLD_RESET_DECI_C;
		bool expired = heat_ctx.has_stopped &&
			       ((uint32_t)(now_ms - heat_ctx.last_stop_ms) >
				APP_HEAT_POSTURE_MEMORY_TTL_MS);

		if (cold_pot || expired || !heat_ctx.has_stopped) {
			heat_ctx.posture_eta_scale_permille = 1000U;
		}
	}
	/* 捕获室温基准用于物理锅温前馈：
	 * - 锅体偏冷（PA5 < 45.0C）时，PB11 在 [10.0C, 32.0C] 均可信任为真实室温；
	 * - 锅体仍带余热（PA5 >= 45.0C）且尚未捕获室温时，仅当 PB11 已冷至 <= 26.0C（如冬季冷喷嘴）
	 *   才采纳，防止热机断电再上电把 28~32C 喷嘴余温误当成盛夏室温。 */
	bool cold_pot_for_amb = kettle_temp < APP_HEAT_POSTURE_COLD_RESET_DECI_C;
	bool amb_from_pb11_ok = (outlet_temp >= APP_HEAT_AMBIENT_MIN_DECI_C) &&
				((cold_pot_for_amb && (outlet_temp <= APP_HEAT_AMBIENT_MAX_DECI_C)) ||
				 (!heat_ctx.ambient_valid && (outlet_temp <= 260)));
	if (((previous_phase == HEAT_CONTROL_PHASE_IDLE) ||
	     (previous_phase == HEAT_CONTROL_PHASE_PA5_KEEP_WARM) ||
	     !heat_ctx.ambient_valid) &&
	    amb_from_pb11_ok) {
		heat_ctx.ambient_deci_c = outlet_temp;
		heat_ctx.ambient_valid = true;
	}
	soak_excess = heat_control_calc_soak_excess(status);
	bool entering_from_rest = (previous_phase == HEAT_CONTROL_PHASE_IDLE) ||
				  (previous_phase == HEAT_CONTROL_PHASE_PA5_KEEP_WARM);
	bool started_hot = entering_from_rest ?
			   ((kettle_temp >= APP_HEAT_PREHEAT_POT_READY_DECI_C) &&
			    (heat_ctx.has_stopped || (outlet_temp >= 260) || (soak_excess >= 30))) :
			   heat_ctx.started_with_hot_pot;
	heat_control_prepare_phase(phase);
	heat_ctx.started_with_hot_pot = started_hot;
	if (previous_phase != phase) {
		LOG_INF("heat cascade phase: PB11=%d PA5=%d soak=%d hot=%u phase=%u",
			outlet_temp, kettle_temp, soak_excess,
			(unsigned int)heat_ctx.started_with_hot_pot, (unsigned int)phase);
	}

	/* 计算当前目标、雾/风档位及 PB10 整锅热浸状态对应的前馈基准锅温。 */
	pot_ff = heat_control_calc_pot_ff(target_temp, status->config.mist_level,
					  status->config.air_level, soak_excess);
	pot_min = heat_control_pot_target_min(target_temp);

	/* PA5 硬安全干锅限温（95.0C 停热，93.0C 恢复），作为 92.0C 串级限幅外的第二道保险。 */
	was_limited = heat_ctx.pa5_heat_limited;
	if (kettle_temp >= APP_HEAT_PA5_STOP_DECI_C) {
		heat_ctx.pa5_heat_limited = true;
	} else if (was_limited && (kettle_temp <= APP_HEAT_PA5_RESUME_DECI_C)) {
		heat_ctx.pa5_heat_limited = false;
	}

	if (heat_ctx.pa5_heat_limited) {
		heat_ctx.diag.enabled = false;
		heat_ctx.diag.saturated = false;
		heat_ctx.diag.measured_temp_deci_c = outlet_temp;
		heat_ctx.diag.target_temp_deci_c = target_temp;
		heat_ctx.diag.error_deci_c = error_out;
		heat_ctx.diag.output_permille = 0U;
		heat_ctx.diag.output_delay_us = (uint16_t)pot_ff;
		heat_ctx.inner_i_raw = 0;
		if (!was_limited) {
			LOG_WRN("PA5 heat cutoff active: temp=%d cutoff=%u phase=%u",
				kettle_temp, (unsigned int)APP_HEAT_PA5_STOP_DECI_C,
				(unsigned int)phase);
		}
		(void)triac_control_stop();
		return FAULT_NONE;
	}

	if (was_limited) {
		LOG_INF("PA5 recovered below heat cutoff: temp=%d resume=%u phase=%u",
			kettle_temp, (unsigned int)APP_HEAT_PA5_RESUME_DECI_C,
			(unsigned int)phase);
	}

	if (phase == HEAT_CONTROL_PHASE_PB11_FULL_POWER) {
		/*
		 * 串级预热阶段：用内环把 PA5 干锅平滑预充到目标工作锅温（略提前 6.0C 蓄热）。
		 * 不再强制拉高到超过 pot_ff+6C 的 60.0C，避免温暖室温设置 35~38°C 低目标时预热过充超调。
		 */
		int32_t pre_target = (int32_t)pot_ff + 60;
		pot_target = clamp_i16(pre_target, pot_min, APP_HEAT_POT_TARGET_MAX_DECI_C);
		power_ff = 0U;
		output_max_permille = APP_HEAT_FULL_POWER_PERMILLE;
		heat_ctx.diag.p_term_raw = heat_ctx.inner_p_raw;
		heat_ctx.diag.i_term_raw = 0;
		heat_ctx.diag.d_term_raw = 0;
	} else {
		/*
		 * 正式热疗阶段：
		 * 1. 中途切换风/雾档时，按新旧效率比缩放外环积分并复位学习计时器，实现无扰切档；
		 * 2. 外环（2s 周期）按 η_ref / η[m][a] 自动增益调度，保证 9 种模式阻尼一致；
		 * 3. 稳态满 30s 后触发在线自学习微调对应 [mist][air] 单元格。
		 */
		uint16_t mode_eta = heat_control_lookup_eta_permille(status->config.mist_level,
								     status->config.air_level);
		int32_t i_limit_raw = heat_ctx.outlet_pid.integral_limit_permille * 1000;

		if (heat_ctx.mode_valid &&
		    ((status->config.mist_level != heat_ctx.last_mist_level) ||
		     (status->config.air_level != heat_ctx.last_air_level))) {
			uint16_t old_eta = heat_control_lookup_eta_permille(
				heat_ctx.last_mist_level, heat_ctx.last_air_level);
			heat_ctx.outer_i_raw = clamp_i32(
				(int32_t)(((int64_t)heat_ctx.outer_i_raw * (int64_t)old_eta) /
					  (int64_t)mode_eta),
				-i_limit_raw, i_limit_raw);
			heat_control_reset_learn();
			heat_ctx.learn_cooldown_active = false;
		}
		heat_ctx.last_mist_level = status->config.mist_level;
		heat_ctx.last_air_level = status->config.air_level;
		heat_ctx.mode_valid = true;

		uint32_t outer_elapsed = (heat_ctx.last_outer_update_ms == 0U) ?
					 APP_HEAT_PID_PERIOD_MS :
					 (now_ms - heat_ctx.last_outer_update_ms);

		if (outer_elapsed >= APP_HEAT_PID_PERIOD_MS) {
			const pid_params_t *opid = &heat_ctx.outlet_pid;
			uint32_t gain_scale = heat_control_gain_scale_permille(mode_eta);
			int32_t kp_eff = (int32_t)(((int64_t)opid->kp_milli * (int64_t)gain_scale) / 1000);
			int32_t ki_eff = (int32_t)(((int64_t)opid->ki_milli * (int64_t)gain_scale) / 1000);
			int64_t integral_raw;
			int32_t candidate_i_raw;
			int32_t pot_candidate;
			int16_t d_meas = 0;
			int16_t d10_meas = 0;
			int16_t d10_pot = 0;

			heat_ctx.last_outer_update_ms = now_ms;
			heat_ctx.outer_p_raw = kp_eff * error_out;

			/* 测量值微分 + 一阶低通滤波 + 逼近目标（10.0C 内）2s/10s 双尺度上升沿预测刹车，防热惯性冲顶。 */
			if (heat_ctx.outer_first_sample) {
				heat_ctx.outer_d_filt_raw = 0;
				heat_ctx.outer_last_d10_meas = 0;
				for (size_t k = 0; k < 5U; ++k) {
					heat_ctx.outer_hist_deci_c[k] = outlet_temp;
					heat_ctx.outer_pot_hist_deci_c[k] = kettle_temp;
				}
			} else {
				d_meas = outlet_temp - heat_ctx.outer_last_meas_deci_c;
				d10_meas = outlet_temp - heat_ctx.outer_hist_deci_c[0];
				d10_pot = kettle_temp - heat_ctx.outer_pot_hist_deci_c[0];
				heat_ctx.outer_last_d10_meas = d10_meas;
				for (size_t k = 0; k < 4U; ++k) {
					heat_ctx.outer_hist_deci_c[k] = heat_ctx.outer_hist_deci_c[k + 1U];
					heat_ctx.outer_pot_hist_deci_c[k] = heat_ctx.outer_pot_hist_deci_c[k + 1U];
				}
				heat_ctx.outer_hist_deci_c[4] = outlet_temp;
				heat_ctx.outer_pot_hist_deci_c[4] = kettle_temp;

				int64_t d_inst = -((int64_t)opid->kd_milli * d_meas * 1000) /
						 (int64_t)outer_elapsed;
				if ((d_meas > 0) && (error_out < APP_HEAT_BRAKE_BAND_DECI_C)) {
					d_inst = d_inst * 3;
				}
				if ((d10_meas > 0) && (error_out < APP_HEAT_BRAKE_BAND_DECI_C)) {
					d_inst -= ((int64_t)opid->kd_milli * (int64_t)d10_meas * 360) / 1000;
				}
				heat_ctx.outer_d_filt_raw =
					(heat_ctx.outer_d_filt_raw + (int32_t)d_inst) / 2;
			}
			heat_ctx.outer_last_meas_deci_c = outlet_temp;
			heat_ctx.outer_first_sample = false;

			/* 连续双向积分（不再在 error <= 0 时清零）；超温且未回落时 2.5 倍快速退积分。 */
			int64_t i_step = ((int64_t)ki_eff * error_out *
					  (int64_t)outer_elapsed) / 1000;
			if ((error_out <= -APP_HEAT_OUTLET_OVERTEMP_CUTOFF_DECI_C) &&
			    (d10_meas >= 0)) {
				i_step = (i_step * 5) / 2;
			}
			integral_raw = (int64_t)heat_ctx.outer_i_raw + i_step;
			if (integral_raw > i_limit_raw) {
				integral_raw = i_limit_raw;
			}
			if (integral_raw < -i_limit_raw) {
				integral_raw = -i_limit_raw;
			}
			candidate_i_raw = (int32_t)integral_raw;

			pot_candidate = (int32_t)pot_ff +
					(heat_ctx.outer_p_raw + candidate_i_raw +
					 heat_ctx.outer_d_filt_raw) / 1000;

			/*
			 * 误差自适应 10s 停滞门控 + 内环跟随抗饱和：
			 * - 当 PA5 实际锅温落后目标锅温 > 3.5C 时，冻结外环正向积风（允许负积分解退回 0）；
			 * - 当加热已归零（inner_sat_low）时，允许正积分解退回 0，仅冻结负向继续深积。
			 */
			int16_t min_climb_10s = 1;
			if (error_out > 10) {
				min_climb_10s = (int16_t)clamp_i32((int32_t)error_out / 10, 1, 6);
			}
			int16_t track_ref = (heat_ctx.pot_target_deci_c > 0) ?
					    heat_ctx.pot_target_deci_c : pot_ff;
			bool inner_lag_up = kettle_temp < (track_ref - APP_HEAT_INNER_LAG_BAND_DECI_C);
			bool still_climbing = (d10_meas >= min_climb_10s);
			bool block_up = ((pot_candidate > APP_HEAT_POT_TARGET_MAX_DECI_C) ||
					 still_climbing ||
					 ((heat_ctx.inner_sat_high || inner_lag_up) &&
					  (candidate_i_raw > 0))) &&
					(candidate_i_raw > heat_ctx.outer_i_raw);
			bool block_down = ((pot_candidate < (int32_t)pot_min) ||
					   (heat_ctx.inner_sat_low && (candidate_i_raw < 0))) &&
					  (candidate_i_raw < heat_ctx.outer_i_raw);

			if (!block_up && !block_down) {
				heat_ctx.outer_i_raw = candidate_i_raw;
			}

			heat_control_posture_update(status, target_temp, outlet_temp, kettle_temp,
						    soak_excess, error_out, d10_meas, d10_pot,
						    i_limit_raw, &pot_ff, now_ms);
			heat_control_learn_update(status, target_temp, outlet_temp, kettle_temp,
						  soak_excess, error_out, d10_meas, d10_pot,
						  i_limit_raw, &pot_ff, now_ms);
		}

		int32_t outer_i_deci_c = heat_ctx.outer_i_raw / 1000;
		int32_t outer_d_deci_c = heat_ctx.outer_d_filt_raw / 1000;
		int32_t delta_pot_deci_c = (heat_ctx.outer_p_raw + heat_ctx.outer_i_raw +
					    heat_ctx.outer_d_filt_raw) / 1000;
		bool hot_pot_ready = (soak_excess >= 80) ||
				     (heat_ctx.started_with_hot_pot &&
				      (kettle_temp >= (pot_ff - 80)));
		/*
		 * 预测早收油轨迹 + 热锅重启防过充：
		 * - 仅在冷锅（!hot_pot_ready）且远离目标（误差 > 6.5C）时允许阶段性提前抬升锅温（最高 +10.0C）；
		 * - 热浸锅/热机二次启动时干锅已处于工作温区，严禁因冷喷嘴瞬态温差把锅壁猛冲到 86~92°C，
		 *   单靠比例项最多超出 (pot_ff + outer_I) +1.0C，并在锅温到位后限制在 20% 稳态功率包络。
		 */
		if (!hot_pot_ready && (error_out > APP_HEAT_EARLY_BOOST_LOW_ERR_DECI_C)) {
			int32_t boost_deci_c;
			if (error_out >= APP_HEAT_EARLY_BOOST_HIGH_ERR_DECI_C) {
				boost_deci_c = APP_HEAT_EARLY_BOOST_MAX_DECI_C;
			} else {
				int32_t span = APP_HEAT_EARLY_BOOST_HIGH_ERR_DECI_C -
					       APP_HEAT_EARLY_BOOST_LOW_ERR_DECI_C;
				boost_deci_c = (APP_HEAT_EARLY_BOOST_MAX_DECI_C *
						(error_out - APP_HEAT_EARLY_BOOST_LOW_ERR_DECI_C)) /
					       span;
			}
			int32_t guided = outer_i_deci_c + boost_deci_c + outer_d_deci_c;
			if (delta_pot_deci_c > (outer_i_deci_c + boost_deci_c)) {
				delta_pot_deci_c = outer_i_deci_c + boost_deci_c;
			}
			if (delta_pot_deci_c < guided) {
				delta_pot_deci_c = guided;
			}
		} else if (delta_pot_deci_c > (outer_i_deci_c + APP_HEAT_OUTER_P_BOOST_MAX_DECI_C)) {
			delta_pot_deci_c = outer_i_deci_c + APP_HEAT_OUTER_P_BOOST_MAX_DECI_C;
		}
		pot_target = clamp_i16((int32_t)pot_ff + delta_pot_deci_c,
				       pot_min, APP_HEAT_POT_TARGET_MAX_DECI_C);
		power_ff = heat_control_calc_power_ff(status->config.mist_level,
						      status->config.air_level);
		output_max_permille = heat_control_calc_running_max_permille(error_out);
		if (hot_pot_ready &&
		    (kettle_temp >= (pot_ff - 50)) &&
		    (output_max_permille > APP_HEAT_PID_OUTPUT_MAX_PERMILLE)) {
			output_max_permille = APP_HEAT_PID_OUTPUT_MAX_PERMILLE;
		}

		heat_ctx.diag.p_term_raw = heat_ctx.outer_p_raw;
		heat_ctx.diag.i_term_raw = heat_ctx.outer_i_raw;
		heat_ctx.diag.d_term_raw = heat_ctx.outer_d_filt_raw;
	}

	output_permille = heat_control_step_inner(pot_target, kettle_temp,
						  power_ff, output_max_permille, now_ms);
	if (phase == HEAT_CONTROL_PHASE_PB11_OUTLET) {
		int16_t d10 = heat_ctx.outer_last_d10_meas;
		bool over_target_cut =
			(error_out <= -APP_HEAT_OUTLET_OVERTEMP_CUTOFF_DECI_C) &&
			(d10 >= -2);
		bool predictive_cut =
			(error_out <= 15) &&
			(d10 > 0) &&
			((outlet_temp + d10) >=
			 (target_temp + APP_HEAT_OUTLET_OVERTEMP_CUTOFF_DECI_C));

		if (over_target_cut || predictive_cut) {
			output_permille = 0U;
			heat_ctx.inner_sat_low = true;
			if (heat_ctx.inner_i_raw > 0) {
				heat_ctx.inner_i_raw = 0;
			}
		}
	}

	heat_ctx.diag.enabled = true;
	heat_ctx.diag.saturated = heat_ctx.inner_sat_high;
	heat_ctx.diag.measured_temp_deci_c = outlet_temp;
	heat_ctx.diag.target_temp_deci_c = target_temp;
	heat_ctx.diag.error_deci_c = error_out;
	heat_ctx.diag.output_permille = output_permille;
	heat_ctx.diag.output_delay_us = (uint16_t)pot_target;

	if (output_permille == 0U) {
		(void)triac_control_stop();
		return FAULT_NONE;
	}

	triac_control_set_output_permille(output_permille);
	triac_control_set_enabled(true);
	return FAULT_NONE;
}

fault_code_t heat_control_keep_warm_step(const telemetry_status_t *status)
{
	int16_t kettle_temp;
	int16_t outlet_protect_temp;
	int16_t error_deci_c;
	int32_t output_raw;
	uint16_t output_permille;
	bool phase_changed;

	if (status == NULL) {
		return FAULT_INIT_FAILED;
	}

	if ((status->state != TREATMENT_STATE_KEEP_WARM) ||
	    !status->config.keep_warm_enabled) {
		heat_control_stop();
		return FAULT_NONE;
	}

	/* Boot-time keep warm waits for the first complete ADC snapshot. */
	if (status->sensors.ntc_raw_max == 0U) {
		heat_control_stop();
		return FAULT_NONE;
	}

	if (status->sensors.ntc_open[BOARD_NTC_KETTLE] ||
	    status->sensors.ntc_open[BOARD_NTC_OUTLET1] ||
	    status->sensors.ntc_open[BOARD_NTC_OUTLET2] ||
	    (status->sensors.ntc_deci_c[BOARD_NTC_KETTLE] <= APP_NTC_OPEN_TEMP_DECI_C) ||
	    (status->sensors.ntc_deci_c[BOARD_NTC_OUTLET1] <= APP_NTC_OPEN_TEMP_DECI_C) ||
	    (status->sensors.ntc_deci_c[BOARD_NTC_OUTLET2] <= APP_NTC_OPEN_TEMP_DECI_C)) {
		heat_control_stop();
		return FAULT_SENSOR_NTC_OPEN;
	}

	if (status->sensors.ntc_short[BOARD_NTC_KETTLE] ||
	    status->sensors.ntc_short[BOARD_NTC_OUTLET1] ||
	    status->sensors.ntc_short[BOARD_NTC_OUTLET2]) {
		heat_control_stop();
		return FAULT_SENSOR_NTC_SHORT;
	}

	kettle_temp = status->sensors.ntc_deci_c[BOARD_NTC_KETTLE];
	outlet_protect_temp = status->sensors.ntc_deci_c[BOARD_NTC_OUTLET2];
	if ((status->sensors.ntc_deci_c[BOARD_NTC_OUTLET1] >= APP_OUTLET_OVER_TEMP_FAULT_DECI_C) ||
	    (outlet_protect_temp >= APP_OUTLET_OVER_TEMP_FAULT_DECI_C)) {
		heat_control_stop();
		return FAULT_OVER_TEMP;
	}

	error_deci_c = APP_KEEP_WARM_TARGET_DECI_C - kettle_temp;
	phase_changed = heat_ctx.diag.phase != HEAT_CONTROL_PHASE_PA5_KEEP_WARM;
	heat_control_prepare_phase(HEAT_CONTROL_PHASE_PA5_KEEP_WARM);
	heat_ctx.diag.measured_temp_deci_c = kettle_temp;
	heat_ctx.diag.target_temp_deci_c = APP_KEEP_WARM_TARGET_DECI_C;
	heat_ctx.diag.error_deci_c = error_deci_c;
	heat_ctx.diag.i_term_raw = 0;
	heat_ctx.diag.d_term_raw = 0;
	heat_ctx.diag.output_delay_us = APP_KEEP_WARM_TARGET_DECI_C;

	if ((error_deci_c <= 0) ||
	    (!heat_ctx.diag.enabled && (error_deci_c < APP_KEEP_WARM_HYSTERESIS_DECI_C))) {
		heat_ctx.diag.enabled = false;
		heat_ctx.diag.saturated = false;
		heat_ctx.diag.p_term_raw = 0;
		heat_ctx.diag.output_permille = 0U;
		if (phase_changed) {
			LOG_INF("keep warm active: PA5=%d target=%d output=0 permille",
				(int)kettle_temp, APP_KEEP_WARM_TARGET_DECI_C);
		}
		(void)triac_control_stop();
		return FAULT_NONE;
	}

	output_raw = APP_KEEP_WARM_KP_MILLI * error_deci_c;
	heat_ctx.diag.p_term_raw = output_raw;
	output_raw /= 1000;
	if (output_raw < 0) {
		output_raw = 0;
	}
	heat_ctx.diag.saturated = output_raw >= (int32_t)APP_KEEP_WARM_OUTPUT_MAX_PERMILLE;
	if (output_raw > (int32_t)APP_KEEP_WARM_OUTPUT_MAX_PERMILLE) {
		output_raw = APP_KEEP_WARM_OUTPUT_MAX_PERMILLE;
	}
	output_permille = (uint16_t)output_raw;
	heat_ctx.diag.enabled = output_permille > 0U;
	heat_ctx.diag.output_permille = output_permille;
	if (phase_changed) {
		LOG_INF("keep warm active: PA5=%d target=%d output=%u permille",
			(int)kettle_temp, APP_KEEP_WARM_TARGET_DECI_C, output_permille);
	}

	if (output_permille == 0U) {
		return triac_control_stop() == 0 ? FAULT_NONE : FAULT_INIT_FAILED;
	}

	triac_control_set_output_permille(output_permille);
	triac_control_set_enabled(true);
	return FAULT_NONE;
}

int heat_control_stop(void)
{
	if ((heat_ctx.diag.phase == HEAT_CONTROL_PHASE_PB11_OUTLET) ||
	    (heat_ctx.diag.phase == HEAT_CONTROL_PHASE_PB11_FULL_POWER)) {
		heat_ctx.last_stop_ms = runtime_now_ms();
		heat_ctx.has_stopped = true;
	}
	heat_control_reset_all();
	heat_ctx.pa5_heat_limited = false;
	return triac_control_stop();
}

void heat_control_reset_posture(void)
{
	heat_ctx.posture_eta_scale_permille = 1000U;
	heat_ctx.posture_hold_active = false;
	heat_ctx.posture_hold_since_ms = 0U;
}

int heat_control_manual_set(uint16_t output_permille)
{
	if (output_permille > 1000U) {
		return -EINVAL;
	}

	if (output_permille == 0U) {
		return heat_control_manual_stop();
	}

	memset(&heat_ctx.diag, 0, sizeof(heat_ctx.diag));
	heat_ctx.diag.enabled = true;
	heat_ctx.diag.phase = HEAT_CONTROL_PHASE_IDLE;
	heat_ctx.diag.output_permille = output_permille;
	heat_ctx.diag.output_delay_us = 0U;

	triac_control_set_output_permille(output_permille);
	return triac_control_set_enabled(true);
}

int heat_control_manual_stop(void)
{
	return heat_control_stop();
}

int heat_control_set_pid(const pid_params_t *pid)
{
	if (!heat_control_pid_valid(pid)) {
		return -EINVAL;
	}

	heat_ctx.outlet_pid = *pid;
	int32_t limit_raw = pid->integral_limit_permille * 1000;
	heat_ctx.outer_i_raw = clamp_i32(heat_ctx.outer_i_raw, -limit_raw, limit_raw);
	heat_ctx.outer_d_filt_raw = 0;

	LOG_INF("cascade outer pid updated kp=%d ki=%d kd=%d i_limit=%d",
		(int)pid->kp_milli, (int)pid->ki_milli, (int)pid->kd_milli,
		(int)pid->integral_limit_permille);
	return 0;
}

void heat_control_get_pid(pid_params_t *pid)
{
	if (pid == NULL) {
		return;
	}
	*pid = heat_ctx.outlet_pid;
}

int heat_control_set_preheat_pid(const pid_params_t *pid)
{
	if (!heat_control_pid_valid(pid)) {
		return -EINVAL;
	}

	heat_ctx.inner_pid = *pid;
	int32_t limit_raw = pid->integral_limit_permille * 1000;
	heat_ctx.inner_i_raw = clamp_i32(heat_ctx.inner_i_raw, -limit_raw, limit_raw);
	heat_ctx.inner_d_filt_raw = 0;

	LOG_INF("cascade inner pot pid updated kp=%d ki=%d kd=%d i_limit=%d",
		(int)pid->kp_milli, (int)pid->ki_milli, (int)pid->kd_milli,
		(int)pid->integral_limit_permille);
	return 0;
}

void heat_control_get_preheat_pid(pid_params_t *pid)
{
	if (pid == NULL) {
		return;
	}
	*pid = heat_ctx.inner_pid;
}

int heat_control_set_thermal_map(const heat_thermal_map_t *map)
{
	if (!heat_control_thermal_map_valid(map)) {
		return -EINVAL;
	}
	heat_ctx.thermal_map = *map;
	heat_ctx.persisted_map = *map;
	heat_ctx.thermal_map_dirty = false;
	return 0;
}

void heat_control_get_thermal_map(heat_thermal_map_t *map)
{
	if (map == NULL) {
		return;
	}
	*map = heat_ctx.thermal_map;
}

bool heat_control_take_thermal_map_dirty(heat_thermal_map_t *map)
{
	if (!heat_ctx.thermal_map_dirty) {
		return false;
	}
	heat_ctx.thermal_map_dirty = false;
	heat_ctx.persisted_map = heat_ctx.thermal_map;
	if (map != NULL) {
		*map = heat_ctx.thermal_map;
	}
	return true;
}

void heat_control_get_diag(heat_control_diag_t *diag)
{
	if (diag == NULL) {
		return;
	}
	*diag = heat_ctx.diag;
}
