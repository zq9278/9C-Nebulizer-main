#include <assert.h>
#include <stdio.h>
#include <services/mist/mist_water_filter.h>
int main(void) {
    const uint32_t low_ms = APP_MIST_LOW_WATER_CONFIRM_MS;
    const uint32_t ok_ms = APP_MIST_WATER_RESTORE_MS;
    mist_water_filter_t f = {0};
    assert(!mist_water_filter_report(&f, true, 0));
    assert(!mist_water_filter_report(&f, true, low_ms - 1U));
    assert(!mist_water_filter_report(&f, false, low_ms - 1U));
    assert(!mist_water_filter_report(&f, true, low_ms - 1U));
    assert(!mist_water_filter_report(&f, true, low_ms * 2U - 2U));
    assert(mist_water_filter_report(&f, true, low_ms * 2U - 1U));
    uint32_t t = low_ms * 2U;
    assert(mist_water_filter_report(&f, false, t));
    assert(mist_water_filter_report(&f, false, t + ok_ms - 1U));
    assert(mist_water_filter_report(&f, true, t + ok_ms - 1U));
    assert(mist_water_filter_report(&f, false, t + ok_ms - 1U));
    assert(mist_water_filter_report(&f, false, t + ok_ms * 2U - 2U));
    assert(!mist_water_filter_report(&f, false, t + ok_ms * 2U - 1U));
    t += ok_ms * 2U;
    assert(!mist_water_filter_report(&f, true, t));
    f.pending = false; /* offline */
    assert(!mist_water_filter_report(&f, true, t + 30000U));
    assert(mist_water_filter_report(&f, true, t + 30000U + low_ms));
    assert(mist_water_filter_report(&f, false, t + 30000U + low_ms + 1U));
    f.pending = false;
    assert(mist_water_filter_report(&f, false, t + 60000U));
    assert(!mist_water_filter_report(&f, false, t + 60000U + ok_ms));
    f = (mist_water_filter_t){0};
    uint32_t start = UINT32_MAX - 100U;
    assert(!mist_water_filter_report(&f, true, start));
    assert(!mist_water_filter_report(&f, true, start + low_ms - 1U));
    assert(mist_water_filter_report(&f, true, start + low_ms));
    puts("test_mist_water_filter: PASS (2s/5s, opposite report, offline, wrap)");
    return 0;
}
