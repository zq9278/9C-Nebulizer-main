#include "app_events.h"

#include <errno.h>

#include <nebulizer/app_config.h>

static app_event_t app_event_ring[APP_EVENT_QUEUE_LEN];
static size_t app_event_head;
static size_t app_event_tail;
static size_t app_event_count;

void app_events_init(void)
{
	app_event_head = 0U;
	app_event_tail = 0U;
	app_event_count = 0U;
}

int app_event_submit(const app_event_t *evt)
{
	if (evt == NULL) {
		return -EINVAL;
	}
	if (app_event_count >= APP_EVENT_QUEUE_LEN) {
		return -EAGAIN;
	}

	app_event_ring[app_event_head] = *evt;
	if (++app_event_head >= APP_EVENT_QUEUE_LEN) {
		app_event_head = 0U;
	}
	app_event_count++;
	return 0;
}

int app_event_poll(app_event_t *evt)
{
	if ((evt == NULL) || (app_event_count == 0U)) {
		return -EAGAIN;
	}

	*evt = app_event_ring[app_event_tail];
	if (++app_event_tail >= APP_EVENT_QUEUE_LEN) {
		app_event_tail = 0U;
	}
	app_event_count--;
	return 0;
}

size_t app_event_pending_count(void)
{
	return app_event_count;
}
