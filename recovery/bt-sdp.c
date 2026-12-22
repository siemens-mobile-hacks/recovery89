#include "bt-sdp.h"

#include <pmb887x.h>
#include <string.h>

#include "bt-l2cap.h"

#define BT_SDP_HEADER_SIZE				5
#define BT_SDP_LIST_MAX					320
#define BT_SDP_CONTINUATION_SIZE		2
#define BT_SDP_ERROR_HANDLE				0x0002
#define BT_SDP_ERROR_SYNTAX				0x0003
#define BT_SDP_ERROR_CONTINUATION		0x0005
#define BT_SDP_TYPE_UUID				3
#define BT_SDP_TYPE_SEQUENCE			6
#define BT_SDP_UINT16					0x09
#define BT_SDP_UINT32					0x0A
#define BT_SDP_SEQUENCE8				0x35
#define BT_SDP_SEQUENCE16				0x36
#define BT_SDP_SEQUENCE16_HEADER		3

enum bt_sdp_pdu {
	BT_SDP_ERROR_RESPONSE = 0x01,
	BT_SDP_SEARCH_REQUEST = 0x02,
	BT_SDP_SEARCH_RESPONSE = 0x03,
	BT_SDP_ATTRIBUTE_REQUEST = 0x04,
	BT_SDP_ATTRIBUTE_RESPONSE = 0x05,
	BT_SDP_SEARCH_ATTRIBUTE_REQUEST = 0x06,
	BT_SDP_SEARCH_ATTRIBUTE_RESPONSE = 0x07,
};

struct bt_sdp_attribute {
	uint16_t id;
	uint8_t size;
	uint8_t value[24];
};

struct bt_sdp_record {
	uint32_t handle;
	const struct bt_sdp_attribute *attributes;
	uint32_t attribute_count;
	const uint32_t *uuids;
	uint32_t uuid_count;
};

struct bt_sdp_element {
	uint8_t type;
	const uint8_t *data;
	uint32_t size;
	uint32_t total;
};

// The Serial Port Profile record: Bluetooth SPP 1.2, section 6.1.
static const struct bt_sdp_attribute BT_SDP_SERIAL_PORT_RECORD[] = {
	{ 0x0000, 5, { 0x0A, 0x00, 0x01, 0x00, 0x00 } },
	{ 0x0001, 5, { 0x35, 0x03, 0x19, 0x11, 0x01 } },
	{ 0x0004, 14, { 0x35, 0x0C, 0x35, 0x03, 0x19, 0x01, 0x00, 0x35, 0x05, 0x19, 0x00, 0x03, 0x08,
		BT_SDP_SERIAL_PORT_CHANNEL } },
	{ 0x0005, 5, { 0x35, 0x03, 0x19, 0x10, 0x02 } },
	{ 0x0006, 11, { 0x35, 0x09, 0x09, 0x65, 0x6E, 0x09, 0x00, 0x6A, 0x09, 0x01, 0x00 } },
	{ 0x0009, 10, { 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x01, 0x09, 0x01, 0x02 } },
	{ 0x0100, 13, { 0x25, 0x0B, 'S', 'e', 'r', 'i', 'a', 'l', ' ', 'P', 'o', 'r', 't' } },
};

// The OBEX File Transfer record over RFCOMM: Bluetooth FTP 1.3, section 6.1, without the GOEP L2CAP PSM.
static const struct bt_sdp_attribute BT_SDP_FILE_TRANSFER_RECORD[] = {
	{ 0x0000, 5, { 0x0A, 0x00, 0x01, 0x00, 0x01 } },
	{ 0x0001, 5, { 0x35, 0x03, 0x19, 0x11, 0x06 } },
	{ 0x0004, 19, { 0x35, 0x11, 0x35, 0x03, 0x19, 0x01, 0x00, 0x35, 0x05, 0x19, 0x00, 0x03, 0x08,
		BT_SDP_FILE_TRANSFER_CHANNEL, 0x35, 0x03, 0x19, 0x00, 0x08 } },
	{ 0x0005, 5, { 0x35, 0x03, 0x19, 0x10, 0x02 } },
	{ 0x0006, 11, { 0x35, 0x09, 0x09, 0x65, 0x6E, 0x09, 0x00, 0x6A, 0x09, 0x01, 0x00 } },
	{ 0x0009, 10, { 0x35, 0x08, 0x35, 0x06, 0x19, 0x11, 0x06, 0x09, 0x01, 0x00 } },
	{ 0x0100, 20, { 0x25, 0x12, 'O', 'B', 'E', 'X', ' ', 'F', 'i', 'l', 'e', ' ', 'T', 'r', 'a', 'n', 's', 'f',
		'e', 'r' } },
};

static const uint32_t BT_SDP_SERIAL_PORT_UUIDS[] = { 0x1101, 0x0100, 0x0003, 0x1002 };
static const uint32_t BT_SDP_FILE_TRANSFER_UUIDS[] = { 0x1106, 0x0100, 0x0003, 0x0008, 0x1002 };

static const struct bt_sdp_record BT_SDP_RECORDS[] = {
	{
		0x00010000, BT_SDP_SERIAL_PORT_RECORD, ARRAY_SIZE(BT_SDP_SERIAL_PORT_RECORD),
		BT_SDP_SERIAL_PORT_UUIDS, ARRAY_SIZE(BT_SDP_SERIAL_PORT_UUIDS),
	},
	{
		0x00010001, BT_SDP_FILE_TRANSFER_RECORD, ARRAY_SIZE(BT_SDP_FILE_TRANSFER_RECORD),
		BT_SDP_FILE_TRANSFER_UUIDS, ARRAY_SIZE(BT_SDP_FILE_TRANSFER_UUIDS),
	},
};

static const uint8_t BT_SDP_BASE_UUID[12] = { 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB };

static uint32_t bt_sdp_record_count = 1;
static uint8_t bt_sdp_list[BT_SDP_LIST_MAX];
static uint8_t bt_sdp_response[BT_L2CAP_MTU];

static uint32_t bt_sdp_get_be(const uint8_t *data, uint32_t size) {
	uint32_t value = 0;
	for (uint32_t i = 0; i < size; i++)
		value = (value << 8) | data[i];
	return value;
}

static void bt_sdp_put16(uint8_t *data, uint16_t value) {
	data[0] = value >> 8;
	data[1] = value;
}

static bool bt_sdp_parse(const uint8_t *data, uint32_t length, struct bt_sdp_element *element) {
	static const uint8_t FIXED_SIZES[] = { 1, 2, 4, 8, 16 };
	if (length < 1)
		return false;
	uint8_t index = data[0] & 0x07;
	uint32_t header = 1;
	uint32_t size;
	if (index < ARRAY_SIZE(FIXED_SIZES)) {
		size = (data[0] >> 3) == 0 ? 0 : FIXED_SIZES[index];
	} else {
		uint32_t field = 1 << (index - 5);
		if (length < 1 + field)
			return false;
		size = bt_sdp_get_be(&data[1], field);
		header += field;
	}
	if (size > length - header)
		return false;
	*element = (struct bt_sdp_element) {
		.type = data[0] >> 3, .data = &data[header], .size = size, .total = header + size,
	};
	return true;
}

static bool bt_sdp_has_uuid(const struct bt_sdp_record *record, const struct bt_sdp_element *uuid) {
	uint32_t value;
	if (uuid->size == 2 || uuid->size == 4)
		value = bt_sdp_get_be(uuid->data, uuid->size);
	else if (uuid->size == 16 && memcmp(&uuid->data[4], BT_SDP_BASE_UUID, sizeof(BT_SDP_BASE_UUID)) == 0)
		value = bt_sdp_get_be(uuid->data, 4);
	else
		return false;
	for (uint32_t i = 0; i < record->uuid_count; i++) {
		if (record->uuids[i] == value)
			return true;
	}
	return false;
}

static bool bt_sdp_match_pattern(
	const struct bt_sdp_record *record,
	const struct bt_sdp_element *pattern,
	bool *is_matched
) {
	if (pattern->type != BT_SDP_TYPE_SEQUENCE)
		return false;
	*is_matched = pattern->size != 0;
	for (uint32_t offset = 0; offset < pattern->size;) {
		struct bt_sdp_element uuid;
		if (!bt_sdp_parse(&pattern->data[offset], pattern->size - offset, &uuid) || uuid.type != BT_SDP_TYPE_UUID)
			return false;
		*is_matched = *is_matched && bt_sdp_has_uuid(record, &uuid);
		offset += uuid.total;
	}
	return true;
}

static bool bt_sdp_is_requested(const struct bt_sdp_element *ids, uint16_t id, bool *is_requested) {
	*is_requested = false;
	for (uint32_t offset = 0; offset < ids->size;) {
		struct bt_sdp_element range;
		if (!bt_sdp_parse(&ids->data[offset], ids->size - offset, &range))
			return false;
		if (range.size == 2 && bt_sdp_get_be(range.data, 2) == id)
			*is_requested = true;
		if (range.size == 4 && bt_sdp_get_be(range.data, 2) <= id && id <= bt_sdp_get_be(&range.data[2], 2))
			*is_requested = true;
		if (range.size != 2 && range.size != 4)
			return false;
		offset += range.total;
	}
	return true;
}

static bool bt_sdp_build_attributes(
	const struct bt_sdp_record *record,
	const struct bt_sdp_element *ids,
	uint8_t *list,
	uint32_t *length
) {
	if (ids->type != BT_SDP_TYPE_SEQUENCE)
		return false;
	uint32_t size = 2;
	for (uint32_t i = 0; i < record->attribute_count; i++) {
		const struct bt_sdp_attribute *attribute = &record->attributes[i];
		bool is_requested;
		if (!bt_sdp_is_requested(ids, attribute->id, &is_requested))
			return false;
		if (!is_requested)
			continue;
		list[size] = BT_SDP_UINT16;
		bt_sdp_put16(&list[size + 1], attribute->id);
		memcpy(&list[size + 3], attribute->value, attribute->size);
		size += 3 + attribute->size;
	}
	list[0] = BT_SDP_SEQUENCE8;
	list[1] = size - 2;
	*length = size;
	return true;
}

static void bt_sdp_send(uint8_t pdu, const uint8_t *transaction, uint32_t length) {
	bt_sdp_response[0] = pdu;
	memcpy(&bt_sdp_response[1], transaction, 2);
	bt_sdp_put16(&bt_sdp_response[3], length);
	bt_l2cap_send(BT_L2CAP_SDP, bt_sdp_response, BT_SDP_HEADER_SIZE + length);
}

static void bt_sdp_send_error(const uint8_t *transaction, uint16_t error) {
	bt_sdp_put16(&bt_sdp_response[BT_SDP_HEADER_SIZE], error);
	bt_sdp_send(BT_SDP_ERROR_RESPONSE, transaction, 2);
}

static void bt_sdp_send_list(
	uint8_t pdu,
	const uint8_t *transaction,
	const uint8_t *tail,
	uint32_t tail_length,
	uint32_t list_length,
	uint16_t maximum
) {
	bool has_offset = tail_length >= 1 + BT_SDP_CONTINUATION_SIZE && tail[0] == BT_SDP_CONTINUATION_SIZE;
	uint32_t offset = has_offset ? bt_sdp_get_be(&tail[1], BT_SDP_CONTINUATION_SIZE) : 0;
	bool is_first = tail_length >= 1 && tail[0] == 0;
	if ((!has_offset && !is_first) || offset > list_length) {
		bt_sdp_send_error(transaction, BT_SDP_ERROR_CONTINUATION);
		return;
	}
	uint32_t room = bt_l2cap_get_remote_mtu(BT_L2CAP_SDP) - BT_SDP_HEADER_SIZE - 2 - 1 - BT_SDP_CONTINUATION_SIZE;
	uint32_t chunk = MIN(MIN(list_length - offset, maximum), room);
	uint8_t *body = &bt_sdp_response[BT_SDP_HEADER_SIZE];
	bt_sdp_put16(body, chunk);
	memcpy(&body[2], &bt_sdp_list[offset], chunk);
	uint32_t size = 2 + chunk;
	if (offset + chunk < list_length) {
		body[size] = BT_SDP_CONTINUATION_SIZE;
		bt_sdp_put16(&body[size + 1], offset + chunk);
		size += 1 + BT_SDP_CONTINUATION_SIZE;
	} else {
		body[size++] = 0;
	}
	bt_sdp_send(pdu, transaction, size);
}

static void bt_sdp_search(const uint8_t *transaction, const uint8_t *data, uint32_t length) {
	struct bt_sdp_element pattern;
	if (!bt_sdp_parse(data, length, &pattern) || length < pattern.total + 2) {
		bt_sdp_send_error(transaction, BT_SDP_ERROR_SYNTAX);
		return;
	}
	uint32_t maximum = bt_sdp_get_be(&data[pattern.total], 2);
	uint8_t *body = &bt_sdp_response[BT_SDP_HEADER_SIZE];
	uint16_t count = 0;
	for (uint32_t i = 0; i < bt_sdp_record_count && count < maximum; i++) {
		bool is_matched;
		if (!bt_sdp_match_pattern(&BT_SDP_RECORDS[i], &pattern, &is_matched)) {
			bt_sdp_send_error(transaction, BT_SDP_ERROR_SYNTAX);
			return;
		}
		if (!is_matched)
			continue;
		bt_sdp_put16(&body[4 + count * 4], BT_SDP_RECORDS[i].handle >> 16);
		bt_sdp_put16(&body[6 + count * 4], BT_SDP_RECORDS[i].handle & 0xFFFF);
		count++;
	}
	bt_sdp_put16(&body[0], count);
	bt_sdp_put16(&body[2], count);
	uint32_t size = 4 + count * 4;
	body[size++] = 0;
	bt_sdp_send(BT_SDP_SEARCH_RESPONSE, transaction, size);
}

static void bt_sdp_attributes(const uint8_t *transaction, const uint8_t *data, uint32_t length) {
	struct bt_sdp_element ids;
	if (length < 6 || !bt_sdp_parse(&data[6], length - 6, &ids)) {
		bt_sdp_send_error(transaction, BT_SDP_ERROR_SYNTAX);
		return;
	}
	const struct bt_sdp_record *record = NULL;
	for (uint32_t i = 0; i < bt_sdp_record_count; i++) {
		if (BT_SDP_RECORDS[i].handle == bt_sdp_get_be(data, 4))
			record = &BT_SDP_RECORDS[i];
	}
	if (!record) {
		bt_sdp_send_error(transaction, BT_SDP_ERROR_HANDLE);
		return;
	}
	uint32_t list_length;
	if (!bt_sdp_build_attributes(record, &ids, bt_sdp_list, &list_length)) {
		bt_sdp_send_error(transaction, BT_SDP_ERROR_SYNTAX);
		return;
	}
	uint32_t used = 6 + ids.total;
	bt_sdp_send_list(BT_SDP_ATTRIBUTE_RESPONSE, transaction, &data[used], length - used, list_length,
		bt_sdp_get_be(&data[4], 2));
}

static void bt_sdp_search_attributes(const uint8_t *transaction, const uint8_t *data, uint32_t length) {
	struct bt_sdp_element pattern;
	struct bt_sdp_element ids;
	if (!bt_sdp_parse(data, length, &pattern) || length < pattern.total + 2) {
		bt_sdp_send_error(transaction, BT_SDP_ERROR_SYNTAX);
		return;
	}
	uint32_t used = pattern.total + 2;
	if (!bt_sdp_parse(&data[used], length - used, &ids)) {
		bt_sdp_send_error(transaction, BT_SDP_ERROR_SYNTAX);
		return;
	}
	uint32_t list_length = BT_SDP_SEQUENCE16_HEADER;
	for (uint32_t i = 0; i < bt_sdp_record_count; i++) {
		bool is_matched;
		uint32_t record_length;
		bool is_valid = bt_sdp_match_pattern(&BT_SDP_RECORDS[i], &pattern, &is_matched) &&
			bt_sdp_build_attributes(&BT_SDP_RECORDS[i], &ids, &bt_sdp_list[list_length], &record_length);
		if (!is_valid) {
			bt_sdp_send_error(transaction, BT_SDP_ERROR_SYNTAX);
			return;
		}
		if (is_matched)
			list_length += record_length;
	}
	bt_sdp_list[0] = BT_SDP_SEQUENCE16;
	bt_sdp_put16(&bt_sdp_list[1], list_length - BT_SDP_SEQUENCE16_HEADER);
	used += ids.total;
	bt_sdp_send_list(BT_SDP_SEARCH_ATTRIBUTE_RESPONSE, transaction, &data[used], length - used, list_length,
		bt_sdp_get_be(&data[pattern.total], 2));
}

void bt_sdp_offer_file_transfer(bool is_offered) {
	bt_sdp_record_count = is_offered ? ARRAY_SIZE(BT_SDP_RECORDS) : 1;
}

void bt_sdp_receive(const uint8_t *data, uint32_t length) {
	if (length < BT_SDP_HEADER_SIZE)
		return;
	const uint8_t *transaction = &data[1];
	uint32_t size = bt_sdp_get_be(&data[3], 2);
	if (size > length - BT_SDP_HEADER_SIZE) {
		bt_sdp_send_error(transaction, BT_SDP_ERROR_SYNTAX);
		return;
	}
	const uint8_t *parameters = &data[BT_SDP_HEADER_SIZE];
	switch (data[0]) {
		case BT_SDP_SEARCH_REQUEST:
			bt_sdp_search(transaction, parameters, size);
			break;
		case BT_SDP_ATTRIBUTE_REQUEST:
			bt_sdp_attributes(transaction, parameters, size);
			break;
		case BT_SDP_SEARCH_ATTRIBUTE_REQUEST:
			bt_sdp_search_attributes(transaction, parameters, size);
			break;
		default:
			bt_sdp_send_error(transaction, BT_SDP_ERROR_SYNTAX);
			break;
	}
}
