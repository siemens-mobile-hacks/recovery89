#include "bt-l2cap.h"

#include <pmb887x.h>
#include <string.h>

#include "bt-hci.h"
#include "bt-rfcomm.h"
#include "bt-sdp.h"

#define BT_L2CAP_SIGNALING_CID		0x0001
#define BT_L2CAP_FIRST_CID			0x0040
#define BT_L2CAP_SIGNAL_HEADER		4
#define BT_L2CAP_OPTION_MTU			0x01
#define BT_L2CAP_RESULT_SUCCESS		0x0000
#define BT_L2CAP_RESULT_PENDING		0x0001
#define BT_L2CAP_RESULT_NO_PSM		0x0002
#define BT_L2CAP_RESULT_NO_RESOURCES	0x0004
#define BT_L2CAP_STATUS_AUTHENTICATION	0x0001
#define BT_L2CAP_INFO_FEATURES		0x0002
#define BT_L2CAP_INFO_UNSUPPORTED	0x0001
#define BT_L2CAP_SIGNAL_MAX			48

enum bt_l2cap_signal {
	BT_L2CAP_COMMAND_REJECT = 0x01,
	BT_L2CAP_CONNECTION_REQUEST = 0x02,
	BT_L2CAP_CONNECTION_RESPONSE = 0x03,
	BT_L2CAP_CONFIGURE_REQUEST = 0x04,
	BT_L2CAP_CONFIGURE_RESPONSE = 0x05,
	BT_L2CAP_DISCONNECTION_REQUEST = 0x06,
	BT_L2CAP_DISCONNECTION_RESPONSE = 0x07,
	BT_L2CAP_ECHO_REQUEST = 0x08,
	BT_L2CAP_ECHO_RESPONSE = 0x09,
	BT_L2CAP_INFORMATION_REQUEST = 0x0A,
	BT_L2CAP_INFORMATION_RESPONSE = 0x0B,
};

struct bt_l2cap_state {
	uint16_t remote_cid;
	uint16_t remote_mtu;
	uint8_t pending_identifier;
	bool is_pending;
	bool is_connected;
	bool is_configured_in;
	bool is_configured_out;
};

static const uint16_t BT_L2CAP_PSMS[BT_L2CAP_CHANNELS] = {
	[BT_L2CAP_SDP] = 0x0001,
	[BT_L2CAP_RFCOMM] = 0x0003,
};

static struct bt_l2cap_state bt_l2cap_channels[BT_L2CAP_CHANNELS];
static uint8_t bt_l2cap_pdu[BT_HCI_PDU_MAX];
static uint8_t bt_l2cap_identifier;
static bool bt_l2cap_is_encrypted;

static uint16_t bt_l2cap_get16(const uint8_t *data) {
	return data[0] | (data[1] << 8);
}

static void bt_l2cap_put16(uint8_t *data, uint16_t value) {
	data[0] = value;
	data[1] = value >> 8;
}

static bool bt_l2cap_send_cid(uint16_t cid, const uint8_t *data, uint32_t length) {
	if (length > sizeof(bt_l2cap_pdu) - BT_L2CAP_HEADER_SIZE)
		return false;
	bt_l2cap_put16(&bt_l2cap_pdu[0], length);
	bt_l2cap_put16(&bt_l2cap_pdu[2], cid);
	memcpy(&bt_l2cap_pdu[BT_L2CAP_HEADER_SIZE], data, length);
	return bt_hci_queue_pdu(bt_l2cap_pdu, length + BT_L2CAP_HEADER_SIZE);
}

static void bt_l2cap_signal(uint8_t code, uint8_t identifier, const uint8_t *data, uint16_t length) {
	uint8_t signal[BT_L2CAP_SIGNAL_HEADER + BT_L2CAP_SIGNAL_MAX] = { code, identifier };
	length = MIN(length, BT_L2CAP_SIGNAL_MAX);
	bt_l2cap_put16(&signal[2], length);
	memcpy(&signal[BT_L2CAP_SIGNAL_HEADER], data, length);
	bt_l2cap_send_cid(BT_L2CAP_SIGNALING_CID, signal, BT_L2CAP_SIGNAL_HEADER + length);
}

static void bt_l2cap_close(enum bt_l2cap_channel channel) {
	bool was_open = bt_l2cap_channels[channel].is_configured_in && bt_l2cap_channels[channel].is_configured_out;
	bt_l2cap_channels[channel] = (struct bt_l2cap_state) { .remote_mtu = BT_L2CAP_MTU };
	if (was_open && channel == BT_L2CAP_RFCOMM)
		bt_rfcomm_close();
}

void bt_l2cap_reset(void) {
	bt_l2cap_is_encrypted = false;
	for (uint32_t i = 0; i < BT_L2CAP_CHANNELS; i++)
		bt_l2cap_close(i);
}

static void bt_l2cap_respond_connection(enum bt_l2cap_channel channel, uint8_t identifier, uint16_t result) {
	struct bt_l2cap_state *state = &bt_l2cap_channels[channel];
	uint8_t response[8] = { 0 };
	bt_l2cap_put16(&response[0], BT_L2CAP_FIRST_CID + channel);
	bt_l2cap_put16(&response[2], state->remote_cid);
	bt_l2cap_put16(&response[4], result);
	if (result == BT_L2CAP_RESULT_PENDING)
		bt_l2cap_put16(&response[6], BT_L2CAP_STATUS_AUTHENTICATION);
	bt_l2cap_signal(BT_L2CAP_CONNECTION_RESPONSE, identifier, response, sizeof(response));
	if (result != BT_L2CAP_RESULT_SUCCESS)
		return;
	state->is_connected = true;
	uint8_t request[4] = { 0 };
	bt_l2cap_put16(&request[0], state->remote_cid);
	bt_l2cap_signal(BT_L2CAP_CONFIGURE_REQUEST, ++bt_l2cap_identifier, request, sizeof(request));
}

static void bt_l2cap_handle_connection(uint8_t identifier, const uint8_t *data, uint16_t length) {
	if (length < 4)
		return;
	uint16_t psm = bt_l2cap_get16(&data[0]);
	uint16_t remote_cid = bt_l2cap_get16(&data[2]);
	for (uint32_t channel = 0; channel < BT_L2CAP_CHANNELS; channel++) {
		if (BT_L2CAP_PSMS[channel] != psm)
			continue;
		struct bt_l2cap_state *state = &bt_l2cap_channels[channel];
		if (state->is_connected || state->is_pending) {
			uint8_t response[8] = { 0 };
			bt_l2cap_put16(&response[2], remote_cid);
			bt_l2cap_put16(&response[4], BT_L2CAP_RESULT_NO_RESOURCES);
			bt_l2cap_signal(BT_L2CAP_CONNECTION_RESPONSE, identifier, response, sizeof(response));
			return;
		}
		state->remote_cid = remote_cid;
		if (channel == BT_L2CAP_RFCOMM && !bt_l2cap_is_encrypted) {
			state->is_pending = true;
			state->pending_identifier = identifier;
			bt_l2cap_respond_connection(channel, identifier, BT_L2CAP_RESULT_PENDING);
			return;
		}
		bt_l2cap_respond_connection(channel, identifier, BT_L2CAP_RESULT_SUCCESS);
		return;
	}
	uint8_t response[8] = { 0 };
	bt_l2cap_put16(&response[2], remote_cid);
	bt_l2cap_put16(&response[4], BT_L2CAP_RESULT_NO_PSM);
	bt_l2cap_signal(BT_L2CAP_CONNECTION_RESPONSE, identifier, response, sizeof(response));
}

void bt_l2cap_set_encrypted(void) {
	bt_l2cap_is_encrypted = true;
	struct bt_l2cap_state *state = &bt_l2cap_channels[BT_L2CAP_RFCOMM];
	if (!state->is_pending)
		return;
	state->is_pending = false;
	bt_l2cap_respond_connection(BT_L2CAP_RFCOMM, state->pending_identifier, BT_L2CAP_RESULT_SUCCESS);
}

static struct bt_l2cap_state *bt_l2cap_find_local(uint16_t cid, enum bt_l2cap_channel *channel) {
	if (cid < BT_L2CAP_FIRST_CID || cid >= BT_L2CAP_FIRST_CID + BT_L2CAP_CHANNELS)
		return NULL;
	*channel = cid - BT_L2CAP_FIRST_CID;
	struct bt_l2cap_state *state = &bt_l2cap_channels[*channel];
	return state->is_connected ? state : NULL;
}

static void bt_l2cap_check_open(enum bt_l2cap_channel channel) {
	struct bt_l2cap_state *state = &bt_l2cap_channels[channel];
	if (state->is_configured_in && state->is_configured_out && channel == BT_L2CAP_RFCOMM)
		bt_rfcomm_open();
}

static void bt_l2cap_handle_configure(uint8_t identifier, const uint8_t *data, uint16_t length) {
	enum bt_l2cap_channel channel;
	struct bt_l2cap_state *state = length >= 4 ? bt_l2cap_find_local(bt_l2cap_get16(data), &channel) : NULL;
	if (!state) {
		uint8_t reason[2] = { 0x02, 0x00 };
		bt_l2cap_signal(BT_L2CAP_COMMAND_REJECT, identifier, reason, sizeof(reason));
		return;
	}
	for (uint16_t offset = 4; offset + 2 <= length && offset + 2 + data[offset + 1] <= length;) {
		uint8_t type = data[offset] & 0x7F;
		if (type == BT_L2CAP_OPTION_MTU && data[offset + 1] == 2)
			state->remote_mtu = bt_l2cap_get16(&data[offset + 2]);
		offset += 2 + data[offset + 1];
	}
	uint8_t response[6] = { 0 };
	bt_l2cap_put16(&response[0], state->remote_cid);
	bt_l2cap_signal(BT_L2CAP_CONFIGURE_RESPONSE, identifier, response, sizeof(response));
	bool was_configured = state->is_configured_in;
	state->is_configured_in = true;
	if (!was_configured)
		bt_l2cap_check_open(channel);
}

static void bt_l2cap_handle_configured(const uint8_t *data, uint16_t length) {
	enum bt_l2cap_channel channel;
	struct bt_l2cap_state *state = length >= 6 ? bt_l2cap_find_local(bt_l2cap_get16(data), &channel) : NULL;
	if (!state || bt_l2cap_get16(&data[4]) != BT_L2CAP_RESULT_SUCCESS || state->is_configured_out)
		return;
	state->is_configured_out = true;
	bt_l2cap_check_open(channel);
}

static void bt_l2cap_handle_disconnection(uint8_t identifier, const uint8_t *data, uint16_t length) {
	enum bt_l2cap_channel channel;
	struct bt_l2cap_state *state = length >= 4 ? bt_l2cap_find_local(bt_l2cap_get16(data), &channel) : NULL;
	if (!state)
		return;
	bt_l2cap_signal(BT_L2CAP_DISCONNECTION_RESPONSE, identifier, data, 4);
	bt_l2cap_close(channel);
}

static void bt_l2cap_handle_information(uint8_t identifier, const uint8_t *data, uint16_t length) {
	if (length < 2)
		return;
	uint8_t response[8] = { data[0], data[1] };
	uint16_t size = 4;
	if (bt_l2cap_get16(data) == BT_L2CAP_INFO_FEATURES)
		size = 8;
	else
		bt_l2cap_put16(&response[2], BT_L2CAP_INFO_UNSUPPORTED);
	bt_l2cap_signal(BT_L2CAP_INFORMATION_RESPONSE, identifier, response, size);
}

static void bt_l2cap_handle_signal(uint8_t code, uint8_t identifier, const uint8_t *data, uint16_t length) {
	switch (code) {
		case BT_L2CAP_CONNECTION_REQUEST:
			bt_l2cap_handle_connection(identifier, data, length);
			break;
		case BT_L2CAP_CONFIGURE_REQUEST:
			bt_l2cap_handle_configure(identifier, data, length);
			break;
		case BT_L2CAP_CONFIGURE_RESPONSE:
			bt_l2cap_handle_configured(data, length);
			break;
		case BT_L2CAP_DISCONNECTION_REQUEST:
			bt_l2cap_handle_disconnection(identifier, data, length);
			break;
		case BT_L2CAP_ECHO_REQUEST:
			bt_l2cap_signal(BT_L2CAP_ECHO_RESPONSE, identifier, data, length);
			break;
		case BT_L2CAP_INFORMATION_REQUEST:
			bt_l2cap_handle_information(identifier, data, length);
			break;
		case BT_L2CAP_COMMAND_REJECT:
		case BT_L2CAP_CONNECTION_RESPONSE:
		case BT_L2CAP_DISCONNECTION_RESPONSE:
		case BT_L2CAP_ECHO_RESPONSE:
		case BT_L2CAP_INFORMATION_RESPONSE:
			break;
		default: {
			uint8_t reason[2] = { 0 };
			bt_l2cap_signal(BT_L2CAP_COMMAND_REJECT, identifier, reason, sizeof(reason));
			break;
		}
	}
}

void bt_l2cap_receive(const uint8_t *pdu, uint32_t length) {
	if (length < BT_L2CAP_HEADER_SIZE)
		return;
	uint16_t cid = bt_l2cap_get16(&pdu[2]);
	const uint8_t *data = &pdu[BT_L2CAP_HEADER_SIZE];
	uint32_t size = length - BT_L2CAP_HEADER_SIZE;
	if (cid == BT_L2CAP_SIGNALING_CID) {
		while (size >= BT_L2CAP_SIGNAL_HEADER) {
			uint16_t signal_length = bt_l2cap_get16(&data[2]);
			if (signal_length > size - BT_L2CAP_SIGNAL_HEADER)
				return;
			bt_l2cap_handle_signal(data[0], data[1], &data[BT_L2CAP_SIGNAL_HEADER], signal_length);
			data += BT_L2CAP_SIGNAL_HEADER + signal_length;
			size -= BT_L2CAP_SIGNAL_HEADER + signal_length;
		}
		return;
	}
	enum bt_l2cap_channel channel;
	if (!bt_l2cap_find_local(cid, &channel))
		return;
	if (channel == BT_L2CAP_SDP)
		bt_sdp_receive(data, size);
	else
		bt_rfcomm_receive(data, size);
}

bool bt_l2cap_send(enum bt_l2cap_channel channel, const uint8_t *data, uint32_t length) {
	const struct bt_l2cap_state *state = &bt_l2cap_channels[channel];
	if (!state->is_connected)
		return false;
	return bt_l2cap_send_cid(state->remote_cid, data, length);
}

uint16_t bt_l2cap_get_remote_mtu(enum bt_l2cap_channel channel) {
	return bt_l2cap_channels[channel].remote_mtu;
}
