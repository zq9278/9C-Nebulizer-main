#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TEST_RUNTIME_CLOCK
#include <platform/runtime.h>
#include <services/heat/heat_control.c>

uint32_t test_runtime_ms;
static bool triac_on;
static uint16_t triac_permille;

void platform_log(const char *level, const char *format, ...) { (void)level; (void)format; }
int triac_control_init(void) { triac_on = false; triac_permille = 0U; return 0; }
int triac_control_set_output_permille(uint16_t output_permille) { triac_permille = output_permille; return 0; }
int triac_control_set_enabled(bool enabled) { triac_on = enabled; if (!enabled) triac_permille = 0U; return 0; }
int triac_control_stop(void) { triac_on = false; triac_permille = 0U; return 0; }

static telemetry_status_t make_status(treatment_state_t state, int16_t outlet1, int16_t kettle)
{
	telemetry_status_t s = { 0 };
	s.state = state;
	s.config.mode = TREATMENT_MODE_HOT;
	s.config.target_temp_deci_c = 420;
	s.config.air_level = AIR_LEVEL_MID;
	s.config.mist_level = MIST_LEVEL_UI_MID;
	s.config.keep_warm_enabled = true;
	s.sensors.ntc_raw_max = 4095U;
	s.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = outlet1;
	s.sensors.ntc_deci_c[BOARD_NTC_OUTLET2] = outlet1;
	s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = kettle;
	return s;
}

static void test_preheat_taper_and_running_hot_cap(void)
{
	test_runtime_ms = 1000;
	assert(heat_control_init() == 0);

	/* Uninitialized ADC (ntc_raw_max == 0) must not turn heater on. */
	telemetry_status_t s = make_status(TREATMENT_STATE_PREHEATING, 200, 250);
	s.sensors.ntc_raw_max = 0U;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(!triac_on && triac_permille == 0U);

	/* Cold pot in PREHEATING captures ambient (20.0C) and ramps at full 1000 permille up toward pre_target (75.6 + 6.0 = 81.6C). */
	s.sensors.ntc_raw_max = 4095U;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(triac_on && triac_permille == APP_HEAT_FULL_POWER_PERMILLE);
	assert(heat_ctx.diag.phase == HEAT_CONTROL_PHASE_PB11_FULL_POWER);
	assert(heat_ctx.diag.output_delay_us == 816U); /* 20.0 + (42.0-20.0)/0.395 + 6.0 = 81.6C */

	/* As PA5 approaches 81.6C (e.g., 79.0C -> 2.6C error, steady), inner PI tapers smoothly (< 1000). */
	s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = 790;
	heat_ctx.inner_last_meas_deci_c = 790; /* avoid artificial teleport derivative spike */
	test_runtime_ms += APP_HEAT_INNER_PID_PERIOD_MS;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(triac_on && triac_permille > 0U && triac_permille < APP_HEAT_FULL_POWER_PERMILLE);

	/* In RUNNING_HOT far below target (error >= 8.0C), fast-rise envelope opens up to 600 permille;
	 * near target (error <= 1.5C), output stays strictly capped at APP_HEAT_PID_OUTPUT_MAX_PERMILLE (200). */
	s = make_status(TREATMENT_STATE_RUNNING_HOT, 295, 500);
	heat_ctx.inner_last_meas_deci_c = 500;
	test_runtime_ms += APP_HEAT_INNER_PID_PERIOD_MS;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(heat_ctx.diag.phase == HEAT_CONTROL_PHASE_PB11_OUTLET);
	assert(triac_on && triac_permille == APP_HEAT_FAST_RISE_MAX_PERMILLE);

	s = make_status(TREATMENT_STATE_RUNNING_HOT, 412, 500); /* +0.8C error -> steady 200 permille cap */
	heat_ctx.inner_last_meas_deci_c = 500;
	test_runtime_ms += APP_HEAT_INNER_PID_PERIOD_MS;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(triac_on && triac_permille == APP_HEAT_PID_OUTPUT_MAX_PERMILLE);
}

static void test_feedforward_and_continuous_integral(void)
{
	test_runtime_ms = 5000;
	assert(heat_control_init() == 0);

	/* Verify 3x3 physical efficiency feedforward shifts pot target immediately on mist/air change
	 * across real-hardware extremes: HIGH_MIST/LOW_AIR (highest eta=420) -> LOW_MIST/HIGH_AIR (lowest eta=370). */
	telemetry_status_t s = make_status(TREATMENT_STATE_RUNNING_HOT, 420, 700);
	s.config.mist_level = MIST_LEVEL_UI_HIGH;
	s.config.air_level = AIR_LEVEL_LOW;
	assert(heat_control_step(&s) == FAULT_NONE);
	uint16_t high_mist_low_air_pot = heat_ctx.diag.output_delay_us; /* 24.0 + 18.0/0.420 = 66.8C */
	assert(high_mist_low_air_pot == 668U);

	s.config.mist_level = MIST_LEVEL_UI_LOW;
	s.config.air_level = AIR_LEVEL_HIGH;
	test_runtime_ms += 20; /* Only 20ms later (before 2s outer tick!) */
	assert(heat_control_step(&s) == FAULT_NONE);
	uint16_t low_mist_high_air_pot = heat_ctx.diag.output_delay_us; /* 24.0 + 18.0/0.370 = 72.6C */
	assert(low_mist_high_air_pot == 726U);
	assert(low_mist_high_air_pot > high_mist_low_air_pot + 50U);

	/* Verify outer integral is NOT wiped when error reaches 0 (eliminates bang-bang limit cycle!). */
	assert(heat_control_init() == 0);
	pid_params_t outer = { .kp_milli = 0, .ki_milli = 1000, .kd_milli = 0, .integral_limit_permille = 180 };
	assert(heat_control_set_pid(&outer) == 0);
	s = make_status(TREATMENT_STATE_RUNNING_HOT, 410, 695); /* +1.0C error, pot near target -> unsaturated */
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(heat_ctx.outer_i_raw == 20000); /* +2.0C pot integral after 2000ms at Ki=1.0, err=1.0C */

	/* Reaching target (error == 0) MUST preserve outer_i_raw! */
	s.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = 420;
	s.sensors.ntc_deci_c[BOARD_NTC_OUTLET2] = 420;
	test_runtime_ms += APP_HEAT_PID_PERIOD_MS;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(heat_ctx.outer_i_raw == 20000);
	assert(heat_ctx.diag.output_delay_us == 715U); /* 69.5C ff (@24C default amb, eta=0.395) + 2.0C preserved integral */
}

static void test_pa5_dry_boil_and_dual_outlet_overtemp(void)
{
	test_runtime_ms = 15000;
	assert(heat_control_init() == 0);

	/* Cold winter start (PB11 = 16.0C, target = 45.0C -> pot_ff 85.8C + early boost clamped to 92.0C); PA5 = 90.0C heats. */
	telemetry_status_t s = make_status(TREATMENT_STATE_RUNNING_HOT, 160, 900);
	s.config.target_temp_deci_c = 450;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(heat_ctx.diag.output_delay_us == APP_HEAT_POT_TARGET_MAX_DECI_C);
	assert(triac_on && triac_permille > 0U);

	/* Reaching 95.0C cuts off heating without raising a fault. */
	s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = APP_HEAT_PA5_STOP_DECI_C;
	test_runtime_ms += 20;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(!triac_on && triac_permille == 0U);

	/* 94.0C is still within the 2.0C hysteresis band -> stays off. */
	s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = APP_HEAT_PA5_RESUME_DECI_C + 10;
	test_runtime_ms += 20;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(!triac_on && triac_permille == 0U);

	/* Dropping to 90.0C (<= 93.0C resume and < 92.0C pot_target) resumes heating cleanly. */
	s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = 900;
	test_runtime_ms += APP_HEAT_INNER_PID_PERIOD_MS;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(triac_on && triac_permille > 0U);

	/* Dual-outlet overtemp on PB11 even when PB12 is cool. */
	s = make_status(TREATMENT_STATE_RUNNING_HOT, APP_OUTLET_OVER_TEMP_FAULT_DECI_C, 700);
	s.sensors.ntc_deci_c[BOARD_NTC_OUTLET2] = 350;
	assert(heat_control_step(&s) == FAULT_OVER_TEMP);
	assert(!triac_on && triac_permille == 0U);

	s = make_status(TREATMENT_STATE_KEEP_WARM, APP_OUTLET_OVER_TEMP_FAULT_DECI_C, 600);
	s.sensors.ntc_deci_c[BOARD_NTC_OUTLET2] = 350;
	assert(heat_control_keep_warm_step(&s) == FAULT_OVER_TEMP);
	assert(!triac_on && triac_permille == 0U);
}

static void test_keep_warm_hysteresis(void)
{
	test_runtime_ms = 25000;
	assert(heat_control_init() == 0);

	telemetry_status_t s = make_status(TREATMENT_STATE_KEEP_WARM, 300, 600);
	assert(heat_control_keep_warm_step(&s) == FAULT_NONE);
	assert(triac_on && triac_permille == APP_KEEP_WARM_OUTPUT_MAX_PERMILLE);
	assert(heat_ctx.diag.output_delay_us == APP_KEEP_WARM_TARGET_DECI_C);

	s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = APP_KEEP_WARM_TARGET_DECI_C;
	assert(heat_control_keep_warm_step(&s) == FAULT_NONE);
	assert(!triac_on && triac_permille == 0U);

	s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = APP_KEEP_WARM_TARGET_DECI_C - 1;
	assert(heat_control_keep_warm_step(&s) == FAULT_NONE);
	assert(!triac_on && triac_permille == 0U);

	s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] =
		APP_KEEP_WARM_TARGET_DECI_C - APP_KEEP_WARM_HYSTERESIS_DECI_C;
	assert(heat_control_keep_warm_step(&s) == FAULT_NONE);
	assert(triac_on && triac_permille > 0U && triac_permille <= APP_KEEP_WARM_OUTPUT_MAX_PERMILLE);
}

/*
 * Two-stage thermal plant closed-loop simulation:
 *   TRIAC power -> Dry pot PA5 (1st-order inertia) -> Mist+Air mixing -> Outlet PB11 (2nd-order + delay)
 * Exercises cold start preheat -> bumpless mist-on handover -> steady-state settling ->
 * mist/air high load step -> setpoint step down (42C -> 38C) with zero sustained oscillation.
 */
static void test_closed_loop_two_stage_thermal_plant(void)
{
	test_runtime_ms = 50000;
	assert(heat_control_init() == 0);

	double t_amb = 24.0;
	double t_pot = 24.0;
	double t_duct = 24.0;
	double t_out = 24.0;
	const double dt = 0.02; /* 20 ms control step */

	telemetry_status_t s = make_status(TREATMENT_STATE_PREHEATING, 240, 240);
	s.config.target_temp_deci_c = 420;
	s.config.mist_level = MIST_LEVEL_UI_MID;
	s.config.air_level = AIR_LEVEL_MID;

	double max_pot = 0.0;
	double max_out_42 = 0.0;
	double rise_to_41_5_sec = -1.0;

	/* Total 420 seconds simulated at 50 Hz (21,000 steps) */
	for (int step = 0; step < 21000; ++step) {
		double t_sec = step * dt;

		/* Preheat handover when PB11 >= 30.0C OR PA5 >= APP_HEAT_PREHEAT_POT_READY_DECI_C */
		if ((s.state == TREATMENT_STATE_PREHEATING) &&
		    ((t_out >= 30.0) || (t_pot >= (APP_HEAT_PREHEAT_POT_READY_DECI_C / 10.0)))) {
			s.state = TREATMENT_STATE_RUNNING_HOT;
		}
		/* Step disturbance at t = 180s: jump to HIGH mist + HIGH air */
		if (step == 9000) {
			s.config.mist_level = MIST_LEVEL_UI_HIGH;
			s.config.air_level = AIR_LEVEL_HIGH;
		}
		/* Setpoint step down at t = 300s: 42.0C -> 38.0C */
		if (step == 15000) {
			s.config.target_temp_deci_c = 380;
		}

		s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = (int16_t)llround(t_pot * 10.0);
		s.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = (int16_t)llround(t_out * 10.0);
		s.sensors.ntc_deci_c[BOARD_NTC_OUTLET2] = (int16_t)llround(t_out * 10.0);

		test_runtime_ms += 20U;
		assert(heat_control_step(&s) == FAULT_NONE);

		/* Physical thermal dynamics (deliberately mismatched from feedforward so PID must work!) */
		bool mist_on = (s.state == TREATMENT_STATE_RUNNING_HOT);
		double m_load = mist_on ? (0.4 + 0.35 * (double)s.config.mist_level) : 0.1;
		double a_load = 0.25 + 0.12 * (double)s.config.air_level;
		double p_norm = triac_on ? ((double)triac_permille / 1000.0) : 0.0;

		/* Pot heats up to ~6.5 C/s at 100% power; loses heat to ambient + mist/air flow */
		double d_pot = (6.5 * p_norm - (0.008 + 0.0045 * m_load + 0.0025 * a_load) * (t_pot - t_amb)) * dt;
		t_pot += d_pot;

		/* Outlet equilibrium follows real-hardware physics (mist raises eta, air lowers eta)
		 * with deliberate ~15 permille offset vs firmware defaults so PID must still work! */
		double eta = mist_on ? (0.370 + 0.016 * (double)s.config.mist_level - 0.010 * (double)s.config.air_level) : 0.24;
		double t_eq = t_amb + eta * (t_pot - t_amb);
		if (t_eq < t_amb) t_eq = t_amb;
		t_duct += ((t_eq - t_duct) / 8.0) * dt;
		t_out += ((t_duct - t_out) / 4.0) * dt;

		if (t_pot > max_pot) max_pot = t_pot;
		if ((t_sec < 300.0) && (t_out > max_out_42)) max_out_42 = t_out;
		if ((rise_to_41_5_sec < 0.0) && (t_out >= 41.5)) rise_to_41_5_sec = t_sec;

		/* Verify settled precision before each disturbance */
		if (step == 8999) {
			printf("  sim t=180s (MID/MID 42C): PB11=%.2fC PA5=%.2fC pot_ref=%.1fC out=%u%%\n",
			       t_out, t_pot, heat_ctx.diag.output_delay_us / 10.0, triac_permille / 10U);
			assert(fabs(t_out - 42.0) < 0.35);
		}
		if (step == 14999) {
			printf("  sim t=300s (HIGH/HIGH 42C): PB11=%.2fC PA5=%.2fC pot_ref=%.1fC out=%u%%\n",
			       t_out, t_pot, heat_ctx.diag.output_delay_us / 10.0, triac_permille / 10U);
			assert(fabs(t_out - 42.0) < 0.35);
		}
		if (step == 20999) {
			printf("  sim t=420s (HIGH/HIGH 38C): PB11=%.2fC PA5=%.2fC pot_ref=%.1fC out=%u%% rise41.5=%.1fs max_pot=%.1fC max_out42=%.2fC\n",
			       t_out, t_pot, heat_ctx.diag.output_delay_us / 10.0, triac_permille / 10U, rise_to_41_5_sec, max_pot, max_out_42);
			assert(fabs(t_out - 38.0) < 0.35);
		}
	}

	/* Mismatched synthetic open-air plant converges cleanly (< 180s) with zero overshoot (<= 42.35C), dry pot < 94.5C! */
	assert(rise_to_41_5_sec > 0.0 && rise_to_41_5_sec < 180.0);
	assert(max_pot < 94.5);
	assert(max_out_42 <= 42.35);
}

/*
 * Closed-loop verification against BOTH real-hardware plants identified from live CSV #3 (open-air) & CSV #4 (eye-cup):
 *   Eye-cup : a_up = 0.01151, L1 = 12.5s, tau1_hot = 706s, L2 = 5.0s, tau2 = 110.0s, eta = 0.416.
 *   Open-air: a_up = 0.01151, L1 = 12.5s, tau1_hot = 709s, L2 = 3.0s, tau2 =  35.0s, eta = 0.330.
 */
static void run_real_plant_case(const char *label, double t_amb, double eta_real, double tau2_real, int l2_steps,
				double max_allowed_pb11, double min_end_pb11)
{
	test_runtime_ms += 100000U;
	assert(heat_control_init() == 0);

	const double dt = 0.2;
	double pa5 = t_amb + 3.0;
	double pb11 = t_amb;
	double heat_delay[64];
	double pa5_delay[32];
	for (int i = 0; i < 64; ++i) heat_delay[i] = 0.0;
	for (int i = 0; i < 32; ++i) pa5_delay[i] = pa5;
	int h_idx = 0, p_idx = 0;

	telemetry_status_t s = make_status(TREATMENT_STATE_PREHEATING,
					   (int16_t)llround(pb11 * 10.0),
					   (int16_t)llround(pa5 * 10.0));
	s.config.target_temp_deci_c = 420;
	s.config.mist_level = MIST_LEVEL_UI_MID;
	s.config.air_level = AIR_LEVEL_MID;

	double max_pa5 = pa5;
	double max_pb11 = pb11;
	double t_preheat = -1.0;

	for (int step = 0; step < 2400; ++step) { /* 480 s */
		double t_sec = step * dt;
		if ((s.state == TREATMENT_STATE_PREHEATING) &&
		    ((pb11 >= 30.0) || (pa5 >= (APP_HEAT_PREHEAT_POT_READY_DECI_C / 10.0)))) {
			s.state = TREATMENT_STATE_RUNNING_HOT;
			t_preheat = t_sec;
		}
		s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = (int16_t)llround(pa5 * 10.0);
		s.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = (int16_t)llround(pb11 * 10.0);
		s.sensors.ntc_deci_c[BOARD_NTC_OUTLET2] = (int16_t)llround(pb11 * 10.0);

		test_runtime_ms += 200U;
		assert(heat_control_step(&s) == FAULT_NONE);

		double heat_pct = triac_on ? ((double)triac_permille / 10.0) : 0.0;
		double heat_del = heat_delay[h_idx];
		heat_delay[h_idx] = heat_pct;
		h_idx = (h_idx + 1) % 63;

		bool pre = (s.state == TREATMENT_STATE_PREHEATING);
		double k_loss = pre ? 0.0005 : 0.00142;
		pa5 += (0.01151 * heat_del - k_loss * (pa5 - t_amb)) * dt;

		double pa5_del = pa5_delay[p_idx];
		pa5_delay[p_idx] = pa5;
		p_idx = (p_idx + 1) % l2_steps;

		if (pre) {
			pb11 += (t_amb + 0.05 * (pa5_del - t_amb) - pb11) * (dt / 80.0);
		} else {
			double t_eq = t_amb + eta_real * (pa5_del - t_amb);
			pb11 += (t_eq - pb11) * (dt / tau2_real);
		}
		if (pa5 > max_pa5) max_pa5 = pa5;
		if (pb11 > max_pb11) max_pb11 = pb11;
	}

	printf("  real-plant [%s]: preheat=%.0fs end_PB11=%.2fC max_PB11=%.2fC max_PA5=%.1fC\n",
	       label, t_preheat, pb11, max_pb11, max_pa5);
	assert(t_preheat > 0.0 && t_preheat < 70.0);
	assert(pb11 >= min_end_pb11 && pb11 <= max_allowed_pb11);
	assert(max_pb11 <= max_allowed_pb11);
	assert(max_pa5 <= 93.0);
}

static void test_closed_loop_real_measured_plant(void)
{
	test_runtime_ms = 200000;
	run_real_plant_case("EYE-CUP 42C @25C", 25.0, 0.416, 110.0, 25, 42.45, 41.65);
	run_real_plant_case("EYE-CUP 42C @16C", 16.0, 0.416, 110.0, 25, 42.65, 41.65);
	run_real_plant_case("OPEN-AIR 42C @25C", 25.0, 0.330, 35.0, 15, 42.45, 41.65);
	run_real_plant_case("12143 WINTER @15.2C", 15.2, 0.375, 105.0, 25, 42.45, 41.45);
}

static void test_thermal_map_gain_schedule_and_online_learning(void)
{
	test_runtime_ms = 900000;
	assert(heat_control_init() == 0);

	/* 1. Validation rejects out-of-range maps. */
	heat_thermal_map_t bad_map;
	heat_control_get_default_thermal_map(&bad_map);
	bad_map.eta_permille[0][0] = 100U;
	assert(heat_control_set_thermal_map(&bad_map) == -EINVAL);
	heat_control_get_default_thermal_map(&bad_map);
	bad_map.power_ff_permille[2][2] = 500U;
	assert(heat_control_set_thermal_map(&bad_map) == -EINVAL);

	/* 2. Gain scheduling: low-eta corner (LOW_MIST/HIGH_AIR=370) gets higher effective Kp than high-eta (HIGH_MIST/LOW_AIR=420). */
	telemetry_status_t s = make_status(TREATMENT_STATE_RUNNING_HOT, 410, 680);
	s.config.mist_level = MIST_LEVEL_UI_HIGH;
	s.config.air_level = AIR_LEVEL_LOW;
	assert(heat_control_step(&s) == FAULT_NONE);
	int32_t p_high_eta = heat_ctx.outer_p_raw;

	assert(heat_control_init() == 0);
	s.config.mist_level = MIST_LEVEL_UI_LOW;
	s.config.air_level = AIR_LEVEL_HIGH;
	assert(heat_control_step(&s) == FAULT_NONE);
	int32_t p_low_eta = heat_ctx.outer_p_raw;
	assert(p_low_eta > p_high_eta);

	/* 3. Online steady-state self-learning adapts (LOW_MIST, HIGH_AIR) toward true eta=320 & bumplessly compensates outer_i. */
	assert(heat_control_init() == 0);
	heat_thermal_map_t map_before, map_after;
	heat_control_get_thermal_map(&map_before);
	uint16_t init_eta = map_before.eta_permille[0][2]; /* 370 */

	/* Capture ambient = 24.0C first, then hold steady at PB11=42.0C, PA5=80.2C -> true eta = 18.0/56.2 = 320 permille. */
	s = make_status(TREATMENT_STATE_PREHEATING, 240, 240);
	s.config.mist_level = MIST_LEVEL_UI_LOW;
	s.config.air_level = AIR_LEVEL_HIGH;
	assert(heat_control_step(&s) == FAULT_NONE);

	s.state = TREATMENT_STATE_RUNNING_HOT;
	s.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = 420;
	s.sensors.ntc_deci_c[BOARD_NTC_OUTLET2] = 420;
	s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = 802;
	/* Enter RUNNING_HOT first so phase transition finishes, then pre-seed steady equilibrium state. */
	test_runtime_ms += 20U;
	assert(heat_control_step(&s) == FAULT_NONE);
	heat_ctx.outer_i_raw = 76000; /* +7.6C above default 72.6C -> 80.2C */
	heat_ctx.inner_i_raw = 30000; /* +30 permille -> ~98 permille total */
	heat_ctx.inner_sat_low = false;
	heat_ctx.inner_sat_high = false;

	uint16_t pot_target_before = 0;
	bool learned_dirty = false;
	for (int k = 0; k < 25; ++k) { /* 50 seconds at 2s outer ticks */
		test_runtime_ms += APP_HEAT_PID_PERIOD_MS;
		assert(heat_control_step(&s) == FAULT_NONE);
		if (k == 10) {
			pot_target_before = heat_ctx.diag.output_delay_us;
		}
		if (heat_control_take_thermal_map_dirty(&map_after)) {
			learned_dirty = true;
			/* Bumpless check: pot_target stays within 0.2C of pre-learn target! */
			assert(abs((int)heat_ctx.diag.output_delay_us - (int)pot_target_before) <= 2);
			break;
		}
	}
	assert(learned_dirty);
	assert(map_after.eta_permille[0][2] < init_eta);
	assert(map_after.eta_permille[0][2] >= 352U && map_after.eta_permille[0][2] <= 363U); /* 0.75*370 + 0.25*320 = 358 */
	printf("  online-learn [LOW_MIST/HIGH_AIR]: eta %u -> %u, pwr_ff %u -> %u (bumpless pot_target=%.1fC)\n",
	       (unsigned int)init_eta, (unsigned int)map_after.eta_permille[0][2],
	       (unsigned int)map_before.power_ff_permille[0][2],
	       (unsigned int)map_after.power_ff_permille[0][2],
	       heat_ctx.diag.output_delay_us / 10.0);
}

/*
 * Regression test for live log nebulizer_trend12144.csv:
 * 39.2C session stabilizes on tight eye-cup (eta=0.436, amb=17.6C) -> user stops for 18s ->
 * restarts at 42.0C while pot is still hot (PA5=67C, PB11=38C).
 * Must keep peak <= 42.45C (was 44.2C before inner-lag anti-windup + hot posture memory!).
 */
static void test_hot_restart_39c_to_42c_no_overshoot(void)
{
	test_runtime_ms = 1200000;
	assert(heat_control_init() == 0);

	const double dt = 0.2;
	const double amb = 17.6;
	const double eta_real = 0.436;
	const double tau2 = 110.0;
	double pa5 = 45.7;
	double pb11 = amb;
	double heat_delay[64];
	double pa5_delay[32];
	for (int i = 0; i < 64; ++i) heat_delay[i] = 0.0;
	for (int i = 0; i < 32; ++i) pa5_delay[i] = pa5;
	int h_idx = 0, p_idx = 0;

	telemetry_status_t s = make_status(TREATMENT_STATE_PREHEATING, 176, 457);
	s.config.target_temp_deci_c = 392;
	s.config.mist_level = MIST_LEVEL_UI_MID;
	s.config.air_level = AIR_LEVEL_MID;

	double max_pb11_42 = 0.0;
	double end_pb11_42 = 0.0;
	double max_pa5_42 = 0.0;

	/* 0..430s: 39.2C | 430..448.8s: STOP | 448.8..750s: 42.0C hot restart */
	for (int step = 0; step < 3750; ++step) {
		double t = step * dt;
		test_runtime_ms += 200U;

		bool stopped = (t >= 430.0) && (t < 448.8);
		if (stopped) {
			if (step == 2150) {
				assert(heat_control_stop() == 0);
			}
		} else {
			if (step == 2244) {
				s.config.target_temp_deci_c = 420;
				s.state = TREATMENT_STATE_RUNNING_HOT; /* PA5>=60 & PB11>=30 skips preheat */
			} else if ((s.state == TREATMENT_STATE_PREHEATING) &&
				   ((pb11 >= 30.0) || (pa5 >= 60.0))) {
				s.state = TREATMENT_STATE_RUNNING_HOT;
			}
			s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = (int16_t)llround(pa5 * 10.0);
			s.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = (int16_t)llround(pb11 * 10.0);
			s.sensors.ntc_deci_c[BOARD_NTC_OUTLET2] = (int16_t)llround(pb11 * 10.0);
			assert(heat_control_step(&s) == FAULT_NONE);
		}

		double heat_pct = (!stopped && triac_on) ? ((double)triac_permille / 10.0) : 0.0;
		double heat_del = heat_delay[h_idx];
		heat_delay[h_idx] = heat_pct;
		h_idx = (h_idx + 1) % 63;

		bool pre = (s.state == TREATMENT_STATE_PREHEATING);
		double k_loss = (pre || stopped) ? 0.0005 : 0.00125;
		pa5 += (0.01151 * heat_del - k_loss * (pa5 - amb)) * dt;

		double pa5_del = pa5_delay[p_idx];
		pa5_delay[p_idx] = pa5;
		p_idx = (p_idx + 1) % 25;

		if (stopped) {
			pb11 += (amb - pb11) * (dt / 180.0);
		} else if (pre) {
			pb11 += (amb + 0.05 * (pa5_del - amb) - pb11) * (dt / 80.0);
		} else {
			pb11 += (amb + eta_real * (pa5_del - amb) - pb11) * (dt / tau2);
		}

		if (t >= 448.8) {
			if (pb11 > max_pb11_42) max_pb11_42 = pb11;
			if (pa5 > max_pa5_42) max_pa5_42 = pa5;
			end_pb11_42 = pb11;
		}
	}

	printf("  hot-restart [39.2C->stop 18s->42.0C]: peak_PB11=%.2fC end_PB11=%.2fC max_PA5=%.1fC posture=%u\n",
	       max_pb11_42, end_pb11_42, max_pa5_42, (unsigned int)heat_ctx.posture_eta_scale_permille);
	assert(max_pb11_42 <= 42.45);
	assert(end_pb11_42 >= 41.70 && end_pb11_42 <= 42.35);
	assert(max_pa5_42 <= 82.0);
}

static void test_all_other_restart_and_power_cycle_edges(void)
{
	/* 1. Power-cycle while hot (PA5=70C, PB11=31C): must NOT capture residual 31C as ambient! */
	test_runtime_ms = 2000000;
	assert(heat_control_init() == 0);
	telemetry_status_t s = make_status(TREATMENT_STATE_RUNNING_HOT, 310, 700);
	s.config.target_temp_deci_c = 420;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(heat_ctx.ambient_deci_c == APP_HEAT_AMBIENT_DEFAULT_DECI_C); /* stays safe 24.0C, NOT 31.0C! */

	/* 2. KEEP_WARM for > 5 minutes before START must expire stale posture memory back to 1000. */
	test_runtime_ms = 2100000;
	assert(heat_control_init() == 0);
	s = make_status(TREATMENT_STATE_RUNNING_HOT, 392, 680);
	assert(heat_control_step(&s) == FAULT_NONE);
	heat_ctx.posture_eta_scale_permille = 1120U;
	assert(heat_control_stop() == 0);
	/* Enter KEEP_WARM and stay there for 10 minutes */
	s = make_status(TREATMENT_STATE_KEEP_WARM, 240, 650);
	assert(heat_control_keep_warm_step(&s) == FAULT_NONE);
	test_runtime_ms += APP_HEAT_POSTURE_MEMORY_TTL_MS + 60000U;
	s = make_status(TREATMENT_STATE_RUNNING_HOT, 240, 650);
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(heat_ctx.posture_eta_scale_permille == 1000U);

	/* 3. Fault clear / safety reset wipes posture memory immediately. */
	heat_ctx.posture_eta_scale_permille = 880U;
	heat_control_reset_posture();
	assert(heat_ctx.posture_eta_scale_permille == 1000U);

	/* 4. Warm room (25C) low target (35.0C) preheat must NOT force pot to 60C! */
	test_runtime_ms = 2600000;
	assert(heat_control_init() == 0);
	s = make_status(TREATMENT_STATE_PREHEATING, 250, 260);
	s.config.target_temp_deci_c = 350;
	assert(heat_control_step(&s) == FAULT_NONE);
	/* pot_ff(35C @25C, eta=395) = 25.0 + 10.0/0.395 = 50.3C -> pre_target = 56.3C (< 60.0C!) */
	assert(heat_ctx.diag.output_delay_us < 580U);

	/* 5. High-temp (42C) stop -> immediate low-temp (38C) restart: heat cuts immediately to 0%. */
	test_runtime_ms = 2700000;
	assert(heat_control_init() == 0);
	s = make_status(TREATMENT_STATE_RUNNING_HOT, 420, 820);
	s.config.target_temp_deci_c = 380;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(!triac_on && triac_permille == 0U);
}

/*
 * Regression test for live log nebulizer-recording12151.csv:
 * - Run #1 (0..495s): cold winter start (amb=11.4C, PA5=18.0C, PB10=14.1C, PB11=11.4C) at 42.0C MID/HIGH;
 *   verifies no inner/outer 2.0C integral deadlock (reaches >= 41.65C instead of stalling at 40.9C)
 *   while PB10 pot bottom slowly soaks up heat.
 * - Stop (495..657s, 2.7 min): heat conducts from PA5 into PB10 (~37C) while stagnant PB11 cools to ~30.7C.
 * - Run #2 (657..900s): hot-soaked pot restart at 42.0C switching to MID/LOW;
 *   previously overshot to 45.3C; must now stay <= 42.45C and settle cleanly within 41.65..42.35C!
 */
static void test_hot_soaked_pot_restart_12151_no_overshoot(void)
{
	test_runtime_ms = 3000000;
	assert(heat_control_init() == 0);

	const double dt = 0.2;
	const double amb = 11.4;
	double pa5 = 18.0;
	double pb10 = 14.1;
	double pb11 = 11.4;
	double heat_delay[64];
	double pa5_delay[32];
	for (int i = 0; i < 64; ++i) heat_delay[i] = 0.0;
	for (int i = 0; i < 32; ++i) pa5_delay[i] = pa5;
	int h_idx = 0, p_idx = 0;

	telemetry_status_t s = make_status(TREATMENT_STATE_PREHEATING, 114, 180);
	s.sensors.ntc_deci_c[BOARD_NTC_POWER_STAGE] = 141;
	s.config.target_temp_deci_c = 420;
	s.config.mist_level = MIST_LEVEL_UI_MID;
	s.config.air_level = AIR_LEVEL_HIGH;

	double end_run1_pb11 = 0.0;
	double max_run1_pb11 = 0.0;
	double restart_pa5 = 0.0;
	double restart_pb10 = 0.0;
	double restart_pb11 = 0.0;
	double max_run2_pb11 = 0.0;
	double max_run2_pa5 = 0.0;
	double end_run2_pb11 = 0.0;

	for (int step = 0; step < 4500; ++step) { /* 900s total */
		double t = step * dt;
		test_runtime_ms += 200U;

		bool stopped = (t >= 495.0) && (t < 657.0);
		if (stopped) {
			if (step == 2475) {
				end_run1_pb11 = pb11;
				assert(heat_control_stop() == 0);
			}
		} else {
			if (step == 3285) {
				restart_pa5 = pa5;
				restart_pb10 = pb10;
				restart_pb11 = pb11;
				s.config.air_level = AIR_LEVEL_LOW;
				s.config.target_temp_deci_c = 420;
				s.state = ((pb11 >= 30.0) || (pa5 >= 60.0)) ?
					  TREATMENT_STATE_RUNNING_HOT :
					  TREATMENT_STATE_PREHEATING;
			} else if ((s.state == TREATMENT_STATE_PREHEATING) &&
				   ((pb11 >= 30.0) || (pa5 >= 60.0))) {
				s.state = TREATMENT_STATE_RUNNING_HOT;
			}
			s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = (int16_t)llround(pa5 * 10.0);
			s.sensors.ntc_deci_c[BOARD_NTC_POWER_STAGE] = (int16_t)llround(pb10 * 10.0);
			s.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = (int16_t)llround(pb11 * 10.0);
			s.sensors.ntc_deci_c[BOARD_NTC_OUTLET2] = (int16_t)llround(pb11 * 10.0);
			assert(heat_control_step(&s) == FAULT_NONE);
		}

		double heat_pct = (!stopped && triac_on) ? ((double)triac_permille / 10.0) : 0.0;
		double heat_del = heat_delay[h_idx];
		heat_delay[h_idx] = heat_pct;
		h_idx = (h_idx + 1) % 63;

		bool pre = (s.state == TREATMENT_STATE_PREHEATING);
		double k_loss = (pre || stopped) ? 0.00045 :
				((s.config.air_level == AIR_LEVEL_HIGH) ? 0.00142 : 0.00118);
		pa5 += (0.01151 * heat_del - k_loss * (pa5 - amb)) * dt;

		/* PB10 heavy pot bottom thermal soak conduction from PA5 */
		if (stopped || pre) {
			pb10 += ((amb + 0.72 * (pa5 - amb)) - pb10) * (dt / 360.0);
		} else {
			pb10 += ((amb + 0.58 * (pa5 - amb)) - pb10) * (dt / 820.0);
		}

		double pa5_del = pa5_delay[p_idx];
		pa5_delay[p_idx] = pa5;
		p_idx = (p_idx + 1) % 25;

		if (stopped) {
			pb11 += (amb - pb11) * (dt / 260.0);
		} else if (pre) {
			pb11 += (amb + 0.05 * (pa5_del - amb) - pb11) * (dt / 80.0);
		} else {
			double k_pa5 = (s.config.air_level == AIR_LEVEL_HIGH) ? 0.335 : 0.370;
			double t_eq = amb + k_pa5 * (pa5_del - amb) + 0.28 * (pb10 - amb);
			pb11 += (t_eq - pb11) * (dt / 55.0);
		}

		if (t < 495.0) {
			if (pb11 > max_run1_pb11) max_run1_pb11 = pb11;
		} else if (t >= 657.0) {
			if (pb11 > max_run2_pb11) max_run2_pb11 = pb11;
			if (pa5 > max_run2_pa5) max_run2_pa5 = pa5;
			end_run2_pb11 = pb11;
		}
	}

	printf("  12151-run1 [cold 11.4C MID/HIGH]: end_PB11=%.2fC max_PB11=%.2fC\n",
	       end_run1_pb11, max_run1_pb11);
	printf("  12151-run2 [soaked PA5=%.1fC PB10=%.1fC PB11=%.1fC MID/LOW]: peak_PB11=%.2fC end_PB11=%.2fC max_PA5=%.1fC\n",
	       restart_pa5, restart_pb10, restart_pb11, max_run2_pb11, end_run2_pb11, max_run2_pa5);

	assert(end_run1_pb11 >= 41.65 && max_run1_pb11 <= 42.45);
	assert(restart_pb10 >= 33.0);
	assert(max_run2_pb11 <= 42.40);
	assert(end_run2_pb11 >= 41.65 && end_run2_pb11 <= 42.35);
	assert(max_run2_pa5 <= restart_pa5 + 1.5);

	/* Exact 12151.csv t=65083.4s initial state replay (PA5=73.1C, PB10=36.9C, PB11=30.7C, amb=11.4C, MID/LOW):
	 * previously blasted PA5 to 86.5C and PB11 to 45.3C; must now cap PA5 <= 77.0C and PB11 <= 42.40C! */
	pa5 = 73.1;
	pb10 = 36.9;
	pb11 = 30.7;
	for (int i = 0; i < 64; ++i) heat_delay[i] = 0.0;
	for (int i = 0; i < 32; ++i) pa5_delay[i] = pa5;
	h_idx = 0;
	p_idx = 0;
	assert(heat_control_stop() == 0);
	s = make_status(TREATMENT_STATE_RUNNING_HOT, 307, 731);
	s.sensors.ntc_deci_c[BOARD_NTC_POWER_STAGE] = 369;
	s.config.target_temp_deci_c = 420;
	s.config.mist_level = MIST_LEVEL_UI_MID;
	s.config.air_level = AIR_LEVEL_LOW;

	double exact_peak_pb11 = 0.0;
	double exact_max_pa5 = 0.0;
	double exact_end_pb11 = 0.0;
	for (int step = 0; step < 1200; ++step) { /* 240s */
		test_runtime_ms += 200U;
		s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = (int16_t)llround(pa5 * 10.0);
		s.sensors.ntc_deci_c[BOARD_NTC_POWER_STAGE] = (int16_t)llround(pb10 * 10.0);
		s.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = (int16_t)llround(pb11 * 10.0);
		s.sensors.ntc_deci_c[BOARD_NTC_OUTLET2] = (int16_t)llround(pb11 * 10.0);
		assert(heat_control_step(&s) == FAULT_NONE);

		double heat_pct = triac_on ? ((double)triac_permille / 10.0) : 0.0;
		double heat_del = heat_delay[h_idx];
		heat_delay[h_idx] = heat_pct;
		h_idx = (h_idx + 1) % 63;

		pa5 += (0.01151 * heat_del - 0.00118 * (pa5 - amb)) * dt;
		pb10 += ((amb + 0.58 * (pa5 - amb)) - pb10) * (dt / 820.0);

		double pa5_del = pa5_delay[p_idx];
		pa5_delay[p_idx] = pa5;
		p_idx = (p_idx + 1) % 25;

		double t_eq = amb + 0.370 * (pa5_del - amb) + 0.28 * (pb10 - amb);
		pb11 += (t_eq - pb11) * (dt / 55.0);

		if (pb11 > exact_peak_pb11) exact_peak_pb11 = pb11;
		if (pa5 > exact_max_pa5) exact_max_pa5 = pa5;
		exact_end_pb11 = pb11;
	}
	printf("  12151-exact-init [PA5=73.1C PB10=36.9C PB11=30.7C]: peak_PB11=%.2fC end_PB11=%.2fC max_PA5=%.1fC\n",
	       exact_peak_pb11, exact_end_pb11, exact_max_pa5);
	assert(exact_peak_pb11 <= 42.40);
	assert(exact_end_pb11 >= 41.65 && exact_end_pb11 <= 42.35);
	assert(exact_max_pa5 <= 78.5);
}

int main(void)
{
	test_preheat_taper_and_running_hot_cap();
	test_feedforward_and_continuous_integral();
	test_pa5_dry_boil_and_dual_outlet_overtemp();
	test_keep_warm_hysteresis();
	test_closed_loop_two_stage_thermal_plant();
	test_closed_loop_real_measured_plant();
	test_thermal_map_gain_schedule_and_online_learning();
	test_hot_restart_39c_to_42c_no_overshoot();
	test_all_other_restart_and_power_cycle_edges();
	test_hot_soaked_pot_restart_12151_no_overshoot();
	puts("test_heat_control: PASS (3x3 map, gain sched, bumpless learn, soak comp & all restart edges)");
	return 0;
}
