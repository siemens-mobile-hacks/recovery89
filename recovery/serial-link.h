#pragma once

#include <stdbool.h>
#include <stdint.h>

#define SERIAL_LINK_BOOT_BAUD_RATE	115200

extern uint32_t serial_link_baud_rate;

void serial_link_start(void);
void serial_link_stop(void);
uint32_t serial_link_receive(uint8_t *data, uint32_t size);
bool serial_link_send(const void *data, uint32_t size);
bool serial_link_can_set_speed(uint32_t baud_rate);
void serial_link_set_speed(uint32_t baud_rate);
