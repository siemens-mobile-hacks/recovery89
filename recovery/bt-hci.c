#include "bt-hci.h"

#include <pmb887x.h>
#include <string.h>

#include "bt-l2cap.h"
#include "bt-uart.h"

#define BT_HCI_COMMAND				0x01
#define BT_HCI_ACL					0x02
#define BT_HCI_EVENT				0x04
#define BT_HCI_NO_HANDLE			0xFFFF
#define BT_HCI_HANDLE_MASK			0x0FFF
#define BT_HCI_START				0x2000
#define BT_HCI_CONTINUATION			0x1000
#define BT_HCI_BOUNDARY_MASK		0x3000
#define BT_HCI_COMMAND_TIMEOUT_MS	2000
#define BT_HCI_DISCONNECT_MS		50
#define BT_HCI_PACKET_MAX			1028
#define BT_HCI_QUEUE_SLOTS			12
#define BT_HCI_NAME_SIZE			248
#define BT_HCI_KEY_SIZE				16
#define BT_HCI_WORKING_BAUD_RATE	921600
#define BT_HCI_SCAN_INQUIRY_PAGE	0x03
#define BT_HCI_ROLE_SLAVE			0x01
#define BT_HCI_LINK_ACL				0x01
#define BT_HCI_REJECT_RESOURCES		0x0D
#define BT_HCI_AUTHENTICATION_FAIL	0x05

enum bt_hci_opcode {
	BT_HCI_OP_DISCONNECT = 0x0406,
	BT_HCI_OP_ACCEPT_CONNECTION = 0x0409,
	BT_HCI_OP_REJECT_CONNECTION = 0x040A,
	BT_HCI_OP_LINK_KEY_REPLY = 0x040B,
	BT_HCI_OP_LINK_KEY_NEGATIVE_REPLY = 0x040C,
	BT_HCI_OP_PIN_CODE_REPLY = 0x040D,
	BT_HCI_OP_PIN_CODE_NEGATIVE_REPLY = 0x040E,
	BT_HCI_OP_AUTHENTICATION_REQUESTED = 0x0411,
	BT_HCI_OP_SET_CONNECTION_ENCRYPTION = 0x0413,
	BT_HCI_OP_RESET = 0x0C03,
	BT_HCI_OP_WRITE_LOCAL_NAME = 0x0C13,
	BT_HCI_OP_WRITE_SCAN_ENABLE = 0x0C1A,
	BT_HCI_OP_WRITE_CLASS_OF_DEVICE = 0x0C24,
	BT_HCI_OP_READ_BUFFER_SIZE = 0x1005,
	BT_HCI_OP_READ_BD_ADDR = 0x1009,
	BT_HCI_OP_UPDATE_UART_BAUD_RATE = 0xFF36,
};

enum bt_hci_event {
	BT_HCI_EV_CONNECTION_COMPLETE = 0x03,
	BT_HCI_EV_CONNECTION_REQUEST = 0x04,
	BT_HCI_EV_DISCONNECTION_COMPLETE = 0x05,
	BT_HCI_EV_AUTHENTICATION_COMPLETE = 0x06,
	BT_HCI_EV_ENCRYPTION_CHANGE = 0x08,
	BT_HCI_EV_COMMAND_COMPLETE = 0x0E,
	BT_HCI_EV_NUMBER_OF_COMPLETED_PACKETS = 0x13,
	BT_HCI_EV_PIN_CODE_REQUEST = 0x16,
	BT_HCI_EV_LINK_KEY_REQUEST = 0x17,
	BT_HCI_EV_LINK_KEY_NOTIFICATION = 0x18,
};

struct bt_hci_slot {
	uint16_t length;
	uint8_t data[BT_HCI_PDU_MAX];
};

struct bt_hci_reader {
	uint8_t packet[BT_HCI_PACKET_MAX + 5];
	uint32_t received;
	uint32_t needed;
};

struct bt_hci_link {
	uint16_t handle;
	uint8_t key[BT_HCI_KEY_SIZE];
	uint8_t key_peer[BT_HCI_ADDRESS_SIZE];
	bool has_key;
	uint8_t pin_peer[BT_HCI_ADDRESS_SIZE];
};

// A phone, in the major class "phone" and the minor class "cellular": Bluetooth Assigned Numbers, Baseband.
static const uint8_t BT_HCI_CLASS_OF_DEVICE[] = { 0x04, 0x02, 0x00 };

char bt_hci_pin[BT_HCI_PIN_LENGTH + 1];
uint8_t bt_hci_address[BT_HCI_ADDRESS_SIZE];
bool bt_hci_pin_requested;

static struct bt_hci_reader bt_hci_reader;
static struct bt_hci_link bt_hci_link;
static struct bt_hci_slot bt_hci_queue[BT_HCI_QUEUE_SLOTS];
static uint32_t bt_hci_queue_head;
static uint32_t bt_hci_queue_tail;
static uint8_t bt_hci_rx_pdu[BT_HCI_PACKET_MAX];
static uint32_t bt_hci_rx_received;
static uint32_t bt_hci_rx_needed;
static uint16_t bt_hci_acl_size;
static uint16_t bt_hci_acl_buffers;
static uint16_t bt_hci_acl_credits;

static uint16_t bt_hci_get16(const uint8_t *data) {
	return data[0] | (data[1] << 8);
}

static void bt_hci_put16(uint8_t *data, uint16_t value) {
	data[0] = value;
	data[1] = value >> 8;
}

static void bt_hci_command(uint16_t opcode, const void *parameters, uint8_t length) {
	uint8_t header[] = { BT_HCI_COMMAND, opcode, opcode >> 8, length };
	bt_uart_send(header, sizeof(header));
	bt_uart_send(parameters, length);
}

static bool bt_hci_read_packet(void) {
	struct bt_hci_reader *reader = &bt_hci_reader;
	while (true) {
		if (reader->needed == 0)
			reader->needed = 1;
		uint32_t count = bt_uart_receive(&reader->packet[reader->received], reader->needed - reader->received);
		if (count == 0)
			return false;
		reader->received += count;
		if (reader->received < reader->needed)
			continue;
		uint8_t type = reader->packet[0];
		if (reader->received == 1) {
			reader->needed = type == BT_HCI_ACL ? 5 : 3;
			continue;
		}
		uint32_t header = type == BT_HCI_ACL ? 5 : 3;
		if (reader->received == header) {
			uint32_t length = type == BT_HCI_ACL ? bt_hci_get16(&reader->packet[3]) : reader->packet[2];
			reader->needed = header + MIN(length, BT_HCI_PACKET_MAX);
			if (length != 0)
				continue;
		}
		reader->needed = 0;
		reader->received = 0;
		return true;
	}
}

static bool bt_hci_command_wait(uint16_t opcode, const void *parameters, uint8_t length, uint8_t *result) {
	bt_hci_command(opcode, parameters, length);
	stopwatch_t start = stopwatch_get();
	while (stopwatch_elapsed_ms(start) < BT_HCI_COMMAND_TIMEOUT_MS) {
		if (!bt_hci_read_packet())
			continue;
		const uint8_t *packet = bt_hci_reader.packet;
		bool is_complete = packet[0] == BT_HCI_EVENT && packet[1] == BT_HCI_EV_COMMAND_COMPLETE && packet[2] >= 4;
		if (!is_complete || bt_hci_get16(&packet[4]) != opcode)
			continue;
		if (result)
			memcpy(result, &packet[7], packet[2] - 4);
		return packet[6] == 0;
	}
	return false;
}

static void bt_hci_reset_link(void) {
	bt_hci_link.handle = BT_HCI_NO_HANDLE;
	bt_hci_pin_requested = false;
	bt_hci_acl_credits = bt_hci_acl_buffers;
	bt_hci_queue_head = 0;
	bt_hci_queue_tail = 0;
	bt_hci_rx_received = 0;
	bt_hci_rx_needed = 0;
}

static void bt_hci_make_pin(void) {
	uint32_t value = (uint32_t) stopwatch_get();
	for (uint32_t i = 0; i < BT_HCI_PIN_LENGTH; i++) {
		bt_hci_pin[i] = '0' + value % 10;
		value /= 10;
	}
	bt_hci_pin[BT_HCI_PIN_LENGTH] = 0;
}

bool bt_hci_start(const char *name) {
	if (!bt_uart_start())
		return false;
	bt_hci_reader = (struct bt_hci_reader) { .received = 0 };
	uint32_t baud_rate = BT_HCI_WORKING_BAUD_RATE;
	uint8_t buffer_size[7];
	static uint8_t local_name[BT_HCI_NAME_SIZE];
	strncpy((char *) local_name, name, sizeof(local_name) - 1);
	uint8_t scan = BT_HCI_SCAN_INQUIRY_PAGE;
	// The stock moves the BRF6150 to 921600 baud with the vendor command 0xFF36 right after its reset and
	// follows on its own side once the command completes: fw89 doc/hw/bluetooth.md, stock start-up trace.
	bool is_ready = bt_hci_command_wait(BT_HCI_OP_RESET, NULL, 0, NULL) &&
		bt_hci_command_wait(BT_HCI_OP_UPDATE_UART_BAUD_RATE, &baud_rate, sizeof(baud_rate), NULL);
	if (is_ready)
		bt_uart_set_speed(BT_HCI_WORKING_BAUD_RATE);
	is_ready = is_ready && bt_hci_command_wait(BT_HCI_OP_READ_BD_ADDR, NULL, 0, bt_hci_address) &&
		bt_hci_command_wait(BT_HCI_OP_READ_BUFFER_SIZE, NULL, 0, buffer_size) &&
		bt_hci_command_wait(BT_HCI_OP_WRITE_LOCAL_NAME, local_name, sizeof(local_name), NULL) &&
		bt_hci_command_wait(BT_HCI_OP_WRITE_CLASS_OF_DEVICE, BT_HCI_CLASS_OF_DEVICE,
			sizeof(BT_HCI_CLASS_OF_DEVICE), NULL) &&
		bt_hci_command_wait(BT_HCI_OP_WRITE_SCAN_ENABLE, &scan, sizeof(scan), NULL);
	if (!is_ready) {
		bt_uart_stop();
		return false;
	}
	bt_hci_acl_size = bt_hci_get16(&buffer_size[0]);
	bt_hci_acl_buffers = bt_hci_get16(&buffer_size[3]);
	bt_hci_link.has_key = false;
	bt_hci_reset_link();
	bt_hci_make_pin();
	bt_l2cap_reset();
	return true;
}

void bt_hci_stop(void) {
	if (bt_hci_link.handle != BT_HCI_NO_HANDLE) {
		uint8_t parameters[3] = { 0, 0, BT_HCI_REJECT_RESOURCES };
		bt_hci_put16(parameters, bt_hci_link.handle);
		bt_hci_command(BT_HCI_OP_DISCONNECT, parameters, sizeof(parameters));
		stopwatch_msleep_wd(BT_HCI_DISCONNECT_MS);
	}
	bt_uart_stop();
}

static void bt_hci_handle_connection(const uint8_t *data, uint8_t length) {
	if (length < 11 || data[0] != 0 || data[9] != BT_HCI_LINK_ACL)
		return;
	bt_hci_link.handle = bt_hci_get16(&data[1]) & BT_HCI_HANDLE_MASK;
	bt_l2cap_reset();
	uint8_t parameters[2];
	bt_hci_put16(parameters, bt_hci_link.handle);
	bt_hci_command(BT_HCI_OP_AUTHENTICATION_REQUESTED, parameters, sizeof(parameters));
}

static void bt_hci_handle_request(const uint8_t *data, uint8_t length) {
	if (length < 10)
		return;
	uint8_t parameters[7];
	memcpy(parameters, data, BT_HCI_ADDRESS_SIZE);
	if (bt_hci_link.handle == BT_HCI_NO_HANDLE && data[9] == BT_HCI_LINK_ACL) {
		parameters[6] = BT_HCI_ROLE_SLAVE;
		bt_hci_command(BT_HCI_OP_ACCEPT_CONNECTION, parameters, sizeof(parameters));
		return;
	}
	parameters[6] = BT_HCI_REJECT_RESOURCES;
	bt_hci_command(BT_HCI_OP_REJECT_CONNECTION, parameters, sizeof(parameters));
}

static void bt_hci_handle_authentication(const uint8_t *data, uint8_t length) {
	if (length < 3 || (bt_hci_get16(&data[1]) & BT_HCI_HANDLE_MASK) != bt_hci_link.handle)
		return;
	bt_hci_pin_requested = false;
	uint8_t parameters[3];
	bt_hci_put16(parameters, bt_hci_link.handle);
	if (data[0] != 0) {
		parameters[2] = BT_HCI_AUTHENTICATION_FAIL;
		bt_hci_command(BT_HCI_OP_DISCONNECT, parameters, sizeof(parameters));
		return;
	}
	parameters[2] = 1;
	bt_hci_command(BT_HCI_OP_SET_CONNECTION_ENCRYPTION, parameters, sizeof(parameters));
}

void bt_hci_reply_pin(const char *pin) {
	if (!bt_hci_pin_requested)
		return;
	bt_hci_pin_requested = false;
	if (!pin) {
		bt_hci_command(BT_HCI_OP_PIN_CODE_NEGATIVE_REPLY, bt_hci_link.pin_peer, BT_HCI_ADDRESS_SIZE);
		return;
	}
	uint8_t parameters[BT_HCI_ADDRESS_SIZE + 1 + BT_HCI_PIN_MAX] = { 0 };
	memcpy(parameters, bt_hci_link.pin_peer, BT_HCI_ADDRESS_SIZE);
	parameters[BT_HCI_ADDRESS_SIZE] = strnlen(pin, BT_HCI_PIN_MAX);
	memcpy(&parameters[BT_HCI_ADDRESS_SIZE + 1], pin, parameters[BT_HCI_ADDRESS_SIZE]);
	bt_hci_command(BT_HCI_OP_PIN_CODE_REPLY, parameters, sizeof(parameters));
}

static void bt_hci_handle_key_request(const uint8_t *data, uint8_t length) {
	if (length < BT_HCI_ADDRESS_SIZE)
		return;
	if (!bt_hci_link.has_key || memcmp(data, bt_hci_link.key_peer, BT_HCI_ADDRESS_SIZE) != 0) {
		bt_hci_command(BT_HCI_OP_LINK_KEY_NEGATIVE_REPLY, data, BT_HCI_ADDRESS_SIZE);
		return;
	}
	uint8_t parameters[BT_HCI_ADDRESS_SIZE + BT_HCI_KEY_SIZE];
	memcpy(parameters, data, BT_HCI_ADDRESS_SIZE);
	memcpy(&parameters[BT_HCI_ADDRESS_SIZE], bt_hci_link.key, BT_HCI_KEY_SIZE);
	bt_hci_command(BT_HCI_OP_LINK_KEY_REPLY, parameters, sizeof(parameters));
}

static void bt_hci_handle_completed(const uint8_t *data, uint8_t length) {
	if (length < 1 || length < 1 + data[0] * 4)
		return;
	for (uint32_t i = 0; i < data[0]; i++) {
		const uint8_t *entry = &data[1 + i * 4];
		if ((bt_hci_get16(entry) & BT_HCI_HANDLE_MASK) == bt_hci_link.handle)
			bt_hci_acl_credits = MIN(bt_hci_acl_credits + bt_hci_get16(&entry[2]), bt_hci_acl_buffers);
	}
}

static void bt_hci_handle_event(uint8_t code, const uint8_t *data, uint8_t length) {
	switch (code) {
		case BT_HCI_EV_CONNECTION_COMPLETE:
			bt_hci_handle_connection(data, length);
			break;
		case BT_HCI_EV_CONNECTION_REQUEST:
			bt_hci_handle_request(data, length);
			break;
		case BT_HCI_EV_DISCONNECTION_COMPLETE:
			if (length >= 3 && (bt_hci_get16(&data[1]) & BT_HCI_HANDLE_MASK) == bt_hci_link.handle) {
				bt_hci_reset_link();
				bt_l2cap_reset();
			}
			break;
		case BT_HCI_EV_AUTHENTICATION_COMPLETE:
			bt_hci_handle_authentication(data, length);
			break;
		case BT_HCI_EV_ENCRYPTION_CHANGE:
			if (length >= 4 && data[0] == 0 && data[3] != 0)
				bt_l2cap_set_encrypted();
			break;
		case BT_HCI_EV_NUMBER_OF_COMPLETED_PACKETS:
			bt_hci_handle_completed(data, length);
			break;
		case BT_HCI_EV_PIN_CODE_REQUEST:
			if (length >= BT_HCI_ADDRESS_SIZE) {
				memcpy(bt_hci_link.pin_peer, data, BT_HCI_ADDRESS_SIZE);
				bt_hci_pin_requested = true;
			}
			break;
		case BT_HCI_EV_LINK_KEY_REQUEST:
			bt_hci_handle_key_request(data, length);
			break;
		case BT_HCI_EV_LINK_KEY_NOTIFICATION:
			if (length >= BT_HCI_ADDRESS_SIZE + BT_HCI_KEY_SIZE) {
				memcpy(bt_hci_link.key_peer, data, BT_HCI_ADDRESS_SIZE);
				memcpy(bt_hci_link.key, &data[BT_HCI_ADDRESS_SIZE], BT_HCI_KEY_SIZE);
				bt_hci_link.has_key = true;
			}
			break;
	}
}

static void bt_hci_handle_acl(const uint8_t *packet) {
	uint16_t flags = bt_hci_get16(&packet[0]);
	uint16_t length = MIN(bt_hci_get16(&packet[2]), BT_HCI_PACKET_MAX);
	const uint8_t *data = &packet[4];
	if ((flags & BT_HCI_HANDLE_MASK) != bt_hci_link.handle)
		return;
	if ((flags & BT_HCI_BOUNDARY_MASK) != BT_HCI_CONTINUATION) {
		if (length < 4)
			return;
		bt_hci_rx_received = 0;
		bt_hci_rx_needed = bt_hci_get16(data) + 4;
	}
	if (bt_hci_rx_needed == 0 || bt_hci_rx_needed > sizeof(bt_hci_rx_pdu) ||
		length > bt_hci_rx_needed - bt_hci_rx_received) {
		bt_hci_rx_needed = 0;
		return;
	}
	memcpy(&bt_hci_rx_pdu[bt_hci_rx_received], data, length);
	bt_hci_rx_received += length;
	if (bt_hci_rx_received != bt_hci_rx_needed)
		return;
	bt_hci_rx_needed = 0;
	bt_l2cap_receive(bt_hci_rx_pdu, bt_hci_rx_received);
}

static void bt_hci_transmit(void) {
	while (bt_hci_queue_tail != bt_hci_queue_head) {
		const struct bt_hci_slot *slot = &bt_hci_queue[bt_hci_queue_tail % BT_HCI_QUEUE_SLOTS];
		uint32_t fragments = (slot->length + bt_hci_acl_size - 1) / bt_hci_acl_size;
		if (fragments > bt_hci_acl_credits)
			return;
		for (uint32_t offset = 0; offset < slot->length; offset += bt_hci_acl_size) {
			uint16_t size = MIN(slot->length - offset, bt_hci_acl_size);
			uint8_t header[5] = { BT_HCI_ACL };
			bt_hci_put16(&header[1], bt_hci_link.handle | (offset ? BT_HCI_CONTINUATION : BT_HCI_START));
			bt_hci_put16(&header[3], size);
			bt_uart_send(header, sizeof(header));
			bt_uart_send(&slot->data[offset], size);
		}
		bt_hci_acl_credits -= fragments;
		bt_hci_queue_tail++;
	}
}

void bt_hci_poll(void) {
	while (bt_hci_read_packet()) {
		const uint8_t *packet = bt_hci_reader.packet;
		if (packet[0] == BT_HCI_EVENT)
			bt_hci_handle_event(packet[1], &packet[3], packet[2]);
		else if (packet[0] == BT_HCI_ACL)
			bt_hci_handle_acl(&packet[1]);
	}
	if (bt_hci_link.handle != BT_HCI_NO_HANDLE)
		bt_hci_transmit();
}

uint32_t bt_hci_get_free_slots(void) {
	return BT_HCI_QUEUE_SLOTS - (bt_hci_queue_head - bt_hci_queue_tail);
}

bool bt_hci_queue_pdu(const uint8_t *pdu, uint32_t length) {
	if (length > BT_HCI_PDU_MAX || bt_hci_get_free_slots() == 0 || bt_hci_link.handle == BT_HCI_NO_HANDLE)
		return false;
	struct bt_hci_slot *slot = &bt_hci_queue[bt_hci_queue_head % BT_HCI_QUEUE_SLOTS];
	memcpy(slot->data, pdu, length);
	slot->length = length;
	bt_hci_queue_head++;
	return true;
}
