#pragma once

#include <stdbool.h>
#include <stdint.h>

bool bt_uart_start(void);
void bt_uart_stop(void);
void bt_uart_set_speed(uint32_t baud_rate);
uint32_t bt_uart_receive(uint8_t *data, uint32_t size);
void bt_uart_send(const void *data, uint32_t size);
