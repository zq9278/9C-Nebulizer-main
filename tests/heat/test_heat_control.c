#include <assert.h>
#include <math.h>
#include <stdio.h>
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

	/* Cold pot in PREHEATING captures ambient (20.0C) and ramps at full 1000 permille up toward pre_target (73.0 + 6.0 = 79.0C). */
	s.sensors.ntc_raw_max = 4095U;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(triac_on && triac_permille == APP_HEAT_FULL_POWER_PERMILLE);
	assert(heat_ctx.diag.phase == HEAT_CONTROL_PHASE_PB11_FULL_POWER);
	assert(heat_ctx.diag.output_delay_us == 788U); /* 20.0 + (42.0-20.0)/0.416 + 6.0 = 78.8C */

	/* As PA5 approaches 78.8C (e.g., 76.0C -> 2.8C error, steady), inner PI tapers smoothly (< 1000). */
	s.sensors.ntc_deci_c[BOARD_NTC_KETTLE] = 760;
	heat_ctx.inner_last_meas_deci_c = 760; /* avoid artificial teleport derivative spike */
	test_runtime_ms += APP_HEAT_INNER_PID_PERIOD_MS;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(triac_on && triac_permille > 0U && triac_permille < APP_HEAT_FULL_POWER_PERMILLE);

	/* In RUNNING_HOT far below target (error >= 4.0C), fast-rise envelope opens up to 600 permille;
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

	/* Verify feedforward shifts pot target immediately on mist/air change. */
	telemetry_status_t s = make_status(TREATMENT_STATE_RUNNING_HOT, 420, 700);
	s.config.mist_level = MIST_LEVEL_UI_LOW;
	s.config.air_level = AIR_LEVEL_LOW;
	assert(heat_control_step(&s) == FAULT_NONE);
	uint16_t low_pot = heat_ctx.diag.output_delay_us;

	s.config.mist_level = MIST_LEVEL_UI_HIGH;
	s.config.air_level = AIR_LEVEL_HIGH;
	test_runtime_ms += 20; /* Only 20ms later (before 2s outer tick!) */
	assert(heat_control_step(&s) == FAULT_NONE);
	uint16_t high_pot = heat_ctx.diag.output_delay_us;
	assert(high_pot == low_pot + 55U); /* (-2.0-1.0) -> (+1.5+1.0) = +5.5C immediate feedforward */

	/* Verify outer integral is NOT wiped when error reaches 0 (eliminates bang-bang limit cycle!). */
	assert(heat_control_init() == 0);
	pid_params_t outer = { .kp_milli = 0, .ki_milli = 1000, .kd_milli = 0, .integral_limit_permille = 180 };
	assert(heat_control_set_pid(&outer) == 0);
	s = make_status(TREATMENT_STATE_RUNNING_HOT, 410, 670); /* +1.0C error, pot near target -> unsaturated */
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(heat_ctx.outer_i_raw == 20000); /* +2.0C pot integral after 2000ms at Ki=1.0, err=1.0C */

	/* Reaching target (error == 0) MUST preserve outer_i_raw! */
	s.sensors.ntc_deci_c[BOARD_NTC_OUTLET1] = 420;
	s.sensors.ntc_deci_c[BOARD_NTC_OUTLET2] = 420;
	test_runtime_ms += APP_HEAT_PID_PERIOD_MS;
	assert(heat_control_step(&s) == FAULT_NONE);
	assert(heat_ctx.outer_i_raw == 20000);
	assert(heat_ctx.diag.output_delay_us == 692U); /* 67.2C ff (@24C default amb, eta=0.416) + 2.0C preserved integral */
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

		/* Outlet equilibrium depends on pot temp, mist cooling, and airflow, with 2nd-order lag (tau=8s + 4s) */
		double eta = mist_on ? (0.48 - 0.025 * (double)s.config.mist_level - 0.01 * (double)s.config.air_level) : 0.24;
		double evap = mist_on ? (0.3 * (double)s.config.mist_level) : 0.0;
		double t_eq = t_amb + eta * (t_pot - t_amb) - evap;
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
}

int main(void)
{
	test_preheat_taper_and_running_hot_cap();
	test_feedforward_and_continuous_integral();
	test_pa5_dry_boil_and_dual_outlet_overtemp();
	test_keep_warm_hysteresis();
	test_closed_loop_two_stage_thermal_plant();
	test_closed_loop_real_measured_plant();
	puts("test_heat_control: PASS (cascade PB11->PA5->TRIAC, ambient physics FF, rate-gated anti-windup, real-plant sim)");
	return 0;
}
