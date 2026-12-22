#include "bt-rfcomm.h"

#include <pmb887x.h>
#include <string.h>

#include "bt-hci.h"
#include "bt-l2cap.h"
#include "bt-sdp.h"

#define BT_RFCOMM_SABM				0x2F
#define BT_RFCOMM_UA				0x63
#define BT_RFCOMM_DM				0x0F
#define BT_RFCOMM_DISC				0x43
#define BT_RFCOMM_UIH				0xEF
#define BT_RFCOMM_PF				0x10
#define BT_RFCOMM_EA				0x01
#define BT_RFCOMM_CR				0x02
#define BT_RFCOMM_MUX_PN			0x80
#define BT_RFCOMM_MUX_TEST			0x20
#define BT_RFCOMM_MUX_RLS			0x50
#define BT_RFCOMM_MUX_MSC			0xE0
#define BT_RFCOMM_MUX_RPN			0x90
#define BT_RFCOMM_MUX_FCON			0xA0
#define BT_RFCOMM_MUX_FCOFF			0x60
#define BT_RFCOMM_MUX_NSC			0x10
#define BT_RFCOMM_MUX_TYPE_MASK		0xFC
#define BT_RFCOMM_PN_SIZE			8
#define BT_RFCOMM_PN_CFC_REQUEST	0xF0
#define BT_RFCOMM_PN_CFC_ACCEPT		0xE0
#define BT_RFCOMM_MSC_SIGNALS		0x8D
#define BT_RFCOMM_HEADER_MAX		6
#define BT_RFCOMM_FRAME_MAX			(BT_L2CAP_MTU - BT_RFCOMM_HEADER_MAX)
#define BT_RFCOMM_RING_SIZE			8192
#define BT_RFCOMM_CREDIT_STEP		2
#define BT_RFCOMM_CONTROL_SLOTS		4
#define BT_RFCOMM_FCS_GOOD			0xCF
#define BT_RFCOMM_DEFAULT_FRAME		127

struct bt_rfcomm_state {
	bool is_session_open;
	bool is_connected;
	bool is_disconnected;
	bool has_credits;
	uint8_t dlci;
	uint16_t frame_size;
	uint32_t tx_credits;
	uint32_t rx_credits;
	uint32_t read;
	uint32_t write;
};

static struct bt_rfcomm_state bt_rfcomm;
static uint8_t bt_rfcomm_ring[BT_RFCOMM_RING_SIZE];
static uint8_t bt_rfcomm_frame[BT_L2CAP_MTU];
static uint8_t bt_rfcomm_crc[256];

static void bt_rfcomm_make_crc_table(void) {
	for (uint32_t i = 0; i < 256; i++) {
		uint8_t value = i;
		for (uint32_t bit = 0; bit < 8; bit++)
			value = (value & 1) ? (value >> 1) ^ 0xE0 : value >> 1;
		bt_rfcomm_crc[i] = value;
	}
}

static uint8_t bt_rfcomm_fcs(const uint8_t *data, uint32_t length) {
	uint8_t fcs = 0xFF;
	for (uint32_t i = 0; i < length; i++)
		fcs = bt_rfcomm_crc[fcs ^ data[i]];
	return fcs;
}

static bool bt_rfcomm_send_frame(
	uint8_t dlci,
	uint8_t control,
	bool is_response,
	const uint8_t *data,
	uint32_t length,
	int32_t credits
) {
	uint8_t *frame = bt_rfcomm_frame;
	// The phone is always the responder: its commands carry C/R 0 and its responses C/R 1, ETSI TS 07.10 5.2.1.2.
	frame[0] = (dlci << 2) | (is_response ? BT_RFCOMM_CR : 0) | BT_RFCOMM_EA;
	frame[1] = control | (credits >= 0 ? BT_RFCOMM_PF : 0);
	uint32_t size = 2;
	if (length > 127) {
		frame[size++] = length << 1;
		frame[size++] = length >> 7;
	} else {
		frame[size++] = (length << 1) | BT_RFCOMM_EA;
	}
	if (credits >= 0)
		frame[size++] = credits;
	if (length > sizeof(bt_rfcomm_frame) - size - 1)
		return false;
	memcpy(&frame[size], data, length);
	uint32_t covered = (control & ~BT_RFCOMM_PF) == BT_RFCOMM_UIH ? 2 : 3;
	frame[size + length] = 0xFF - bt_rfcomm_fcs(frame, covered);
	return bt_l2cap_send(BT_L2CAP_RFCOMM, frame, size + length + 1);
}

static void bt_rfcomm_send_mux(uint8_t type, bool is_command, const uint8_t *values, uint8_t length) {
	uint8_t message[2 + BT_RFCOMM_PN_SIZE] = { type | (is_command ? BT_RFCOMM_CR : 0) | BT_RFCOMM_EA };
	length = MIN(length, BT_RFCOMM_PN_SIZE);
	message[1] = (length << 1) | BT_RFCOMM_EA;
	memcpy(&message[2], values, length);
	bt_rfcomm_send_frame(0, BT_RFCOMM_UIH, false, message, 2 + length, -1);
}

static uint32_t bt_rfcomm_get_used(void) {
	return bt_rfcomm.write - bt_rfcomm.read;
}

static void bt_rfcomm_grant_credits(void) {
	if (!bt_rfcomm.is_connected || !bt_rfcomm.has_credits)
		return;
	uint32_t room = (BT_RFCOMM_RING_SIZE - bt_rfcomm_get_used()) / bt_rfcomm.frame_size;
	if (room < bt_rfcomm.rx_credits + BT_RFCOMM_CREDIT_STEP || bt_hci_get_free_slots() == 0)
		return;
	uint8_t credits = MIN(room - bt_rfcomm.rx_credits, UINT8_MAX);
	if (bt_rfcomm_send_frame(bt_rfcomm.dlci, BT_RFCOMM_UIH, false, NULL, 0, credits))
		bt_rfcomm.rx_credits += credits;
}

static void bt_rfcomm_handle_pn(const uint8_t *values, uint8_t length) {
	if (length < BT_RFCOMM_PN_SIZE)
		return;
	uint8_t response[BT_RFCOMM_PN_SIZE];
	memcpy(response, values, sizeof(response));
	uint16_t requested = values[4] | (values[5] << 8);
	uint16_t limit = MIN(BT_RFCOMM_FRAME_MAX, bt_l2cap_get_remote_mtu(BT_L2CAP_RFCOMM) - BT_RFCOMM_HEADER_MAX);
	bt_rfcomm.frame_size = MIN(requested, limit);
	bt_rfcomm.has_credits = (values[1] & 0xF0) == BT_RFCOMM_PN_CFC_REQUEST;
	bt_rfcomm.tx_credits = bt_rfcomm.has_credits ? values[7] : 0;
	uint32_t credits = BT_RFCOMM_RING_SIZE / bt_rfcomm.frame_size / 2;
	bt_rfcomm.rx_credits = bt_rfcomm.has_credits ? credits : 0;
	response[1] = bt_rfcomm.has_credits ? BT_RFCOMM_PN_CFC_ACCEPT : 0;
	response[3] = 0;
	response[4] = bt_rfcomm.frame_size;
	response[5] = bt_rfcomm.frame_size >> 8;
	response[6] = 0;
	response[7] = bt_rfcomm.rx_credits;
	bt_rfcomm_send_mux(BT_RFCOMM_MUX_PN, false, response, sizeof(response));
}

static void bt_rfcomm_handle_mux(const uint8_t *data, uint32_t length) {
	if (length < 2 || (data[1] & BT_RFCOMM_EA) == 0)
		return;
	uint8_t type = data[0] & BT_RFCOMM_MUX_TYPE_MASK;
	uint8_t size = data[1] >> 1;
	if (size > length - 2 || (data[0] & BT_RFCOMM_CR) == 0)
		return;
	const uint8_t *values = &data[2];
	switch (type) {
		case BT_RFCOMM_MUX_PN:
			bt_rfcomm_handle_pn(values, size);
			break;
		case BT_RFCOMM_MUX_MSC:
		case BT_RFCOMM_MUX_RPN:
		case BT_RFCOMM_MUX_RLS:
		case BT_RFCOMM_MUX_TEST:
		case BT_RFCOMM_MUX_FCON:
		case BT_RFCOMM_MUX_FCOFF:
			bt_rfcomm_send_mux(type, false, values, size);
			break;
		default: {
			uint8_t command = data[0];
			bt_rfcomm_send_mux(BT_RFCOMM_MUX_NSC, false, &command, 1);
			break;
		}
	}
}

static void bt_rfcomm_handle_data(const uint8_t *data, uint32_t length) {
	if (length > BT_RFCOMM_RING_SIZE - bt_rfcomm_get_used())
		return;
	for (uint32_t i = 0; i < length; i++)
		bt_rfcomm_ring[(bt_rfcomm.write + i) % BT_RFCOMM_RING_SIZE] = data[i];
	bt_rfcomm.write += length;
	if (bt_rfcomm.has_credits && length != 0 && bt_rfcomm.rx_credits != 0)
		bt_rfcomm.rx_credits--;
}

static void bt_rfcomm_handle_sabm(uint8_t dlci) {
	uint8_t channel = dlci >> 1;
	bool is_server_channel = channel == BT_SDP_SERIAL_PORT_CHANNEL || channel == BT_SDP_FILE_TRANSFER_CHANNEL;
	if (dlci != 0 && (!bt_rfcomm.is_session_open || !is_server_channel || bt_rfcomm.is_connected)) {
		bt_rfcomm_send_frame(dlci, BT_RFCOMM_DM | BT_RFCOMM_PF, true, NULL, 0, -1);
		return;
	}
	bt_rfcomm_send_frame(dlci, BT_RFCOMM_UA | BT_RFCOMM_PF, true, NULL, 0, -1);
	if (dlci == 0) {
		bt_rfcomm.is_session_open = true;
		return;
	}
	bt_rfcomm.dlci = dlci;
	bt_rfcomm.is_connected = true;
	bt_rfcomm.read = 0;
	bt_rfcomm.write = 0;
	if (bt_rfcomm.frame_size == 0)
		bt_rfcomm.frame_size = BT_RFCOMM_DEFAULT_FRAME;
	uint8_t signals[2] = { (dlci << 2) | BT_RFCOMM_CR | BT_RFCOMM_EA, BT_RFCOMM_MSC_SIGNALS };
	bt_rfcomm_send_mux(BT_RFCOMM_MUX_MSC, true, signals, sizeof(signals));
}

static void bt_rfcomm_disconnect_channel(void) {
	if (bt_rfcomm.is_connected)
		bt_rfcomm.is_disconnected = true;
	bt_rfcomm.is_connected = false;
	bt_rfcomm.frame_size = 0;
	bt_rfcomm.has_credits = false;
	bt_rfcomm.tx_credits = 0;
	bt_rfcomm.rx_credits = 0;
}

void bt_rfcomm_open(void) {
	bt_rfcomm_make_crc_table();
	bt_rfcomm_disconnect_channel();
	bt_rfcomm.is_session_open = false;
}

void bt_rfcomm_close(void) {
	bt_rfcomm_disconnect_channel();
	bt_rfcomm.is_session_open = false;
}

void bt_rfcomm_receive(const uint8_t *frame, uint32_t length) {
	if (length < 4)
		return;
	uint8_t dlci = frame[0] >> 2;
	uint8_t control = frame[1] & ~BT_RFCOMM_PF;
	uint32_t header = (frame[2] & BT_RFCOMM_EA) ? 3 : 4;
	uint32_t size = frame[2] >> 1;
	if (header == 4)
		size |= frame[3] << 7;
	bool has_credit = control == BT_RFCOMM_UIH && (frame[1] & BT_RFCOMM_PF) && dlci != 0 && bt_rfcomm.has_credits;
	if (header + has_credit + size + 1 != length)
		return;
	uint32_t covered = control == BT_RFCOMM_UIH ? 2 : header;
	if (bt_rfcomm_crc[bt_rfcomm_fcs(frame, covered) ^ frame[length - 1]] != BT_RFCOMM_FCS_GOOD)
		return;
	const uint8_t *data = &frame[header + has_credit];
	switch (control) {
		case BT_RFCOMM_SABM:
			bt_rfcomm_handle_sabm(dlci);
			break;
		case BT_RFCOMM_DISC:
			bt_rfcomm_send_frame(dlci, BT_RFCOMM_UA | BT_RFCOMM_PF, true, NULL, 0, -1);
			if (dlci == 0)
				bt_rfcomm_close();
			else if (dlci == bt_rfcomm.dlci)
				bt_rfcomm_disconnect_channel();
			break;
		case BT_RFCOMM_UIH:
			if (dlci == 0) {
				bt_rfcomm_handle_mux(data, size);
				break;
			}
			if (dlci != bt_rfcomm.dlci || !bt_rfcomm.is_connected)
				break;
			if (has_credit)
				bt_rfcomm.tx_credits += frame[header];
			bt_rfcomm_handle_data(data, size);
			break;
	}
}

bool bt_rfcomm_is_connected(void) {
	return bt_rfcomm.is_connected;
}

uint8_t bt_rfcomm_get_channel(void) {
	return bt_rfcomm.dlci >> 1;
}

bool bt_rfcomm_poll_disconnect(void) {
	bool is_disconnected = bt_rfcomm.is_disconnected;
	bt_rfcomm.is_disconnected = false;
	return is_disconnected;
}

uint32_t bt_rfcomm_read(uint8_t *data, uint32_t size) {
	bt_hci_poll();
	uint32_t count = MIN(bt_rfcomm_get_used(), size);
	for (uint32_t i = 0; i < count; i++)
		data[i] = bt_rfcomm_ring[(bt_rfcomm.read + i) % BT_RFCOMM_RING_SIZE];
	bt_rfcomm.read += count;
	bt_rfcomm_grant_credits();
	return count;
}

bool bt_rfcomm_write(const void *data, uint32_t size) {
	const uint8_t *bytes = data;
	while (size) {
		if (!bt_rfcomm.is_connected)
			return false;
		bt_hci_poll();
		bool has_credit = !bt_rfcomm.has_credits || bt_rfcomm.tx_credits != 0;
		if (!has_credit || bt_hci_get_free_slots() <= BT_RFCOMM_CONTROL_SLOTS)
			continue;
		uint32_t part = MIN(size, bt_rfcomm.frame_size);
		if (!bt_rfcomm_send_frame(bt_rfcomm.dlci, BT_RFCOMM_UIH, false, bytes, part, -1))
			return false;
		if (bt_rfcomm.has_credits)
			bt_rfcomm.tx_credits--;
		bytes += part;
		size -= part;
	}
	return true;
}
