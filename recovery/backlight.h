#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "pasic.h"

#define BACKLIGHT_DEFAULT_TIMEOUT_S	30

void backlight_start(const pasic_t *pasic);
void backlight_set_timeout(uint32_t seconds);
bool backlight_wake(void);
void backlight_poll(void);
