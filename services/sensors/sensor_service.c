#include <string.h>
#include "sensor_service.h"

#include <errno.h>
#include <stdlib.h>
#include <drivers_app/adc/adc_manager.h>
#include <drivers_app/adc/ntc_convert.h>
#include <drivers_app/adc/ntc_table.h>
#include <drivers_app/gpio/input_gpio.h>
#include <platform/board_devices.h>
#include <platform/runtime.h>
#include <platform/log.h>

static const struct board_resources *res;
static uint16_t ntc_filtered[BOARD_NTC_COUNT];
static bool ntc_filter_valid[BOARD_NTC_COUNT];
static uint32_t sample_sequence;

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
			snapshot->ntc_open[i] = converted.open_circuit;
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

	return 0;
}
