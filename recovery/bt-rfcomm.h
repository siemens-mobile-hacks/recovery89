#pragma once

#include <stdbool.h>
#include <stdint.h>

void bt_rfcomm_open(void);
void bt_rfcomm_close(void);
void bt_rfcomm_receive(const uint8_t *frame, uint32_t length);
bool bt_rfcomm_is_connected(void);
uint8_t bt_rfcomm_get_channel(void);
bool bt_rfcomm_poll_disconnect(void);
uint32_t bt_rfcomm_read(uint8_t *data, uint32_t size);
bool bt_rfcomm_write(const void *data, uint32_t size);
