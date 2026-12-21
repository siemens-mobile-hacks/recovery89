#pragma once

#include <stdbool.h>
#include <stdint.h>

#define BT_L2CAP_HEADER_SIZE	4
#define BT_L2CAP_MTU			672

enum bt_l2cap_channel {
	BT_L2CAP_SDP,
	BT_L2CAP_RFCOMM,
	BT_L2CAP_CHANNELS,
};

void bt_l2cap_reset(void);
void bt_l2cap_set_encrypted(void);
void bt_l2cap_receive(const uint8_t *pdu, uint32_t length);
bool bt_l2cap_send(enum bt_l2cap_channel channel, const uint8_t *data, uint32_t length);
uint16_t bt_l2cap_get_remote_mtu(enum bt_l2cap_channel channel);
