#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef bool (*obex_link_send_t)(const void *data, uint32_t size);

bool obex_link_start(bool has_commands, const char *model, obex_link_send_t send);
void obex_link_stop(void);
void obex_link_receive(const uint8_t *data, uint32_t length);
void obex_link_poll(void);
