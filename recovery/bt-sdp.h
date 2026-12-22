#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BT_SDP_SERIAL_PORT_CHANNEL		1
#define BT_SDP_FILE_TRANSFER_CHANNEL	2

void bt_sdp_offer_file_transfer(bool is_offered);
void bt_sdp_receive(const uint8_t *data, uint32_t length);
