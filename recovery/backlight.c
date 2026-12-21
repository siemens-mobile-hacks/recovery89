#include "backlight.h"

#include <pmb887x.h>

#define BACKLIGHT_LEVEL	10

static const pasic_t *backlight_pasic;
static uint32_t backlight_timeout_ms = BACKLIGHT_DEFAULT_TIMEOUT_S * 1000;
static stopwatch_t backlight_activity;
static bool backlight_is_off;

void backlight_start(const pasic_t *pasic) {
	backlight_pasic = pasic;
	backlight_activity = stopwatch_get();
	pasic_set_backlight(pasic, BACKLIGHT_LEVEL);
}

void backlight_set_timeout(uint32_t seconds) {
	backlight_timeout_ms = seconds * 1000;
}

bool backlight_wake(void) {
	backlight_activity = stopwatch_get();
	if (!backlight_is_off)
		return false;
	pasic_set_backlight(backlight_pasic, BACKLIGHT_LEVEL);
	backlight_is_off = false;
	return true;
}

void backlight_poll(void) {
	if (!backlight_pasic || backlight_is_off || backlight_timeout_ms == 0)
		return;
	if (stopwatch_elapsed_ms(backlight_activity) < backlight_timeout_ms)
		return;
	pasic_set_backlight(backlight_pasic, 0);
	backlight_is_off = true;
}
