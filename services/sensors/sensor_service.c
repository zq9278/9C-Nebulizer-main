#include <string.h>
#include "sensor_service.h"

#include <errno.h>
#include <stdlib.h>
#include <drivers_app/adc/adc_manager.h>
#include <drivers_app/adc/ntc_convert.h>
#include <drivers_app/adc/ntc_table.h>
#include <drivers_app/gpio/input_gpio.h>
#include <nebulizer/app_config.h>
#include <platform/board_devices.h>
#include <platform/hardware.h>
#include <platform/runtime.h>
#include <platform/log.h>

static const struct board_resources *res;
static uint16_t ntc_filtered[BOARD_NTC_COUNT];
static bool ntc_filter_valid[BOARD_NTC_COUNT];
static uint32_t sample_sequence;

/* 4 线风扇 FG (PA4) 周期测速状态：中断累积相邻有效下降沿微秒周期，500ms 窗口平均换算 RPM。 */
static struct board_gpio_callback fan_tach_cb;
static volatile uint32_t fan_tach_last_edge_us;
static volatile uint32_t fan_tach_last_edge_ms;
static volatile uint32_t fan_tach_period_sum_us;
static volatile uint32_t fan_tach_period_count;
static volatile bool fan_tach_has_prev;
static uint32_t fan_rpm_window_start_ms;
static uint16_t fan_rpm_cached;

static void sensor_service_fan_tach_isr(const struct board_device *port,
					struct board_gpio_callback *cb,
					uint32_t pins)
{
	uint32_t now_us = board_time_us();
	uint32_t now_ms = runtime_now_ms();

	ARG_UNUSED(port);
	ARG_UNUSED(cb);
	ARG_UNUSED(pins);

	/* 下降沿进入中断后复核 PA4 电平：滤除 <2us 的 TRIAC dv/dt 瞬间毛刺（真实 FG 低电平 >1500us）。 */
	if ((res != NULL) && (board_gpio_get(&res->fan_sense) > 0)) {
		return;
	}

	if (fan_tach_has_prev) {
		uint32_t dt_us = now_us - fan_tach_last_edge_us;
		if (dt_us < APP_FAN_TACH_MIN_PERIOD_US) {
			return;
		}
		if (dt_us < (APP_FAN_RPM_STALE_MS * 1000U)) {
			fan_tach_period_sum_us += dt_us;
			fan_tach_period_count++;
		}
	}

	fan_tach_last_edge_us = now_us;
	fan_tach_last_edge_ms = now_ms;
	fan_tach_has_prev = true;
}

static uint16_t sensor_service_update_fan_rpm(uint32_t now_ms)
{
	uint32_t key = runtime_irq_save();
	bool has_prev = fan_tach_has_prev;
	uint32_t last_ms = fan_tach_last_edge_ms;
	uint32_t sum_us = 0U;
	uint32_t count = 0U;
	bool stale = !has_prev || ((uint32_t)(now_ms - last_ms) >= APP_FAN_RPM_STALE_MS);
	bool window_due = !stale && ((uint32_t)(now_ms - fan_rpm_window_start_ms) >= APP_FAN_RPM_WINDOW_MS);

	if (stale) {
		fan_tach_has_prev = false;
		fan_tach_period_sum_us = 0U;
		fan_tach_period_count = 0U;
		fan_rpm_cached = 0U;
		fan_rpm_window_start_ms = now_ms;
	} else if (window_due) {
		sum_us = fan_tach_period_sum_us;
		count = fan_tach_period_count;
		fan_tach_period_sum_us = 0U;
		fan_tach_period_count = 0U;
		fan_rpm_window_start_ms = now_ms;
	}
	runtime_irq_restore(key);

	if (window_due && (count > 0U) && (sum_us > 0U)) {
		uint64_t rpm = (60000000ULL * (uint64_t)count) /
			       ((uint64_t)sum_us * (uint64_t)APP_FAN_TACH_PULSES_PER_REV);
		if (rpm > UINT16_MAX) {
			rpm = UINT16_MAX;
		}
		uint16_t measured = (uint16_t)rpm;
		fan_rpm_cached = (fan_rpm_cached == 0U) ?
				 measured : (uint16_t)(((uint32_t)fan_rpm_cached + measured + 1U) / 2U);
	}

	return fan_rpm_cached;
}

int sensor_service_init(void)
{
	int ret;

	res = board_get_resources();
	if (res == NULL) {
		return -ENODEV;
	}

	memset(ntc_filtered, 0, sizeof(ntc_filtered));
	memset(ntc_filter_valid, 0, sizeof(ntc_filter_valid));
	sample_sequence = 0U;
	fan_tach_last_edge_us = 0U;
	fan_tach_last_edge_ms = 0U;
	fan_tach_period_sum_us = 0U;
	fan_tach_period_count = 0U;
	fan_tach_has_prev = false;
	fan_rpm_cached = 0U;
	fan_rpm_window_start_ms = runtime_now_ms();

	ret = input_gpio_init(&res->liquid_level, 0U);
	if (ret != 0) {
		return ret;
	}

	ret = input_gpio_init(&res->hall1, 0U);
	if (ret != 0) {
		return ret;
	}

	ret = input_gpio_init(&res->hall2, 0U);
	if (ret != 0) {
		return ret;
	}

	ret = input_gpio_init(&res->gx1832, 0U);
	if (ret != 0) {
		return ret;
	}

	ret = input_gpio_init(&res->fan_sense, 0U);
	if (ret != 0) {
		return ret;
	}

	board_gpio_callback_init(&fan_tach_cb, sensor_service_fan_tach_isr,
				 BIT(res->fan_sense.pin));
	ret = board_gpio_callback_add(res->fan_sense.port, &fan_tach_cb);
	if (ret != 0) {
		return ret;
	}
	ret = board_gpio_interrupt_configure(&res->fan_sense, GPIO_INT_EDGE_FALLING);
	if (ret != 0) {
		return ret;
	}

	ret = adc_manager_init();
	if (ret != 0) {
		return ret;
	}

	size_t ntc_table_count = 0U;
	const struct ntc_table_entry *ntc_table = ntc_table_get_default(&ntc_table_count);
	if ((ntc_table != NULL) && (ntc_table_count > 0U)) {
		const struct ntc_table_entry *last = &ntc_table[ntc_table_count - 1U];
		LOG_INF("ntc table max %d.%d C resistance=%u ohm",
			last->temp_deci_c / 10,
			abs(last->temp_deci_c % 10),
			(unsigned int)(last->resistance_deciohms / 10U));
	}

	return 0;
}

static uint16_t sensor_service_filter(size_t idx, uint16_t raw)
{
	if (!ntc_filter_valid[idx]) {
		ntc_filter_valid[idx] = true;
		ntc_filtered[idx] = raw;
		return raw;
	}

	/* +2 实现四舍五入，避免整数截断导致滤波值长期偏低 1~3 LSB。 */
	ntc_filtered[idx] = (uint16_t)(((uint32_t)ntc_filtered[idx] * 3U + raw + 2U) / 4U);
	return ntc_filtered[idx];
}

int sensor_service_sample(sensor_snapshot_t *snapshot)
{
	struct adc_manager_sample sample = { 0 };
	int ret;

	if (snapshot == NULL) {
		return -EINVAL;
	}

	ret = adc_manager_sample_all(&sample);
	if (ret != 0) {
		return ret;
	}

	memset(snapshot, 0, sizeof(*snapshot));
	snapshot->sample_uptime_ms = runtime_now_ms();
	snapshot->sequence = ++sample_sequence;
	snapshot->ntc_raw_max = sample.raw_max;

	for (size_t i = 0; i < BOARD_NTC_COUNT; ++i) {
		struct ntc_convert_result converted;
		uint16_t filtered;

		snapshot->ntc_raw[i] = sample.raw[i];
		filtered = sensor_service_filter(i, sample.raw[i]);
		converted = ntc_convert_from_raw_for_channel((enum board_ntc_id)i,
			filtered, sample.raw_max, 10000U);
		snapshot->ntc_deci_c[i] = converted.temp_deci_c;

		if (board_ntc_is_enabled((enum board_ntc_id)i)) {
			bool safety_channel = (i == BOARD_NTC_OUTLET1) ||
					      (i == BOARD_NTC_OUTLET2) ||
					      (i == BOARD_NTC_KETTLE);
			snapshot->ntc_open[i] = converted.open_circuit ||
						(safety_channel &&
						 (converted.temp_deci_c <= APP_NTC_OPEN_TEMP_DECI_C));
			snapshot->ntc_short[i] = converted.short_circuit;
		} else {
			snapshot->ntc_open[i] = false;
			snapshot->ntc_short[i] = false;
		}
	}

	input_gpio_read(&res->liquid_level, &snapshot->liquid_present);
	input_gpio_read(&res->hall1, &snapshot->cover_closed);
	/* PA12/HALL2 is temporarily unused during bring-up. */
	input_gpio_read(&res->gx1832, &snapshot->gx1832_active);
	snapshot->fan_rpm = sensor_service_update_fan_rpm(snapshot->sample_uptime_ms);

	return 0;
}
