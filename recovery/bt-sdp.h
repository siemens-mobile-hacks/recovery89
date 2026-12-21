#pragma once

#include <stdint.h>

#define BT_SDP_RFCOMM_CHANNEL	1

void bt_sdp_receive(const uint8_t *data, uint32_t length);
