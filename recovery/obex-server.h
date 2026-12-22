#pragma once

#include <stdbool.h>
#include <stdint.h>

#define OBEX_SERVER_PACKET_MAX	8192
#define OBEX_SERVER_NAME_MAX	128

enum obex_server_activity {
	OBEX_SERVER_IDLE,
	OBEX_SERVER_LISTING,
	OBEX_SERVER_SENDING,
	OBEX_SERVER_RECEIVING,
};

struct obex_server_status {
	enum obex_server_activity activity;
	bool is_connected;
	char name[OBEX_SERVER_NAME_MAX];
	uint32_t done;
	uint32_t total;
};

extern struct obex_server_status obex_server_status;

void obex_server_reset(void);
uint32_t obex_server_get_packet_length(const uint8_t *data, uint32_t length);
uint32_t obex_server_handle(const uint8_t *request, uint32_t length, uint8_t *response);
