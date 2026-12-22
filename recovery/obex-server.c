#include "obex-server.h"

#include <pmb887x.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "obex-files.h"

#define OBEX_FINAL					0x80
#define OBEX_VERSION				0x10
#define OBEX_CONNECTION_ID			1
#define OBEX_PACKET_HEADER_SIZE		3
#define OBEX_CONNECT_FIELDS_SIZE	4
#define OBEX_SETPATH_FIELDS_SIZE	2
#define OBEX_SETPATH_BACKUP			0x01
#define OBEX_SETPATH_NO_CREATE		0x02
#define OBEX_MIN_PACKET				255
#define OBEX_TYPE_MAX				32
#define OBEX_LISTING_TYPE			"x-obex/folder-listing"
#define OBEX_LISTING_STEP			4096

enum obex_opcode {
	OBEX_CONNECT = 0x00,
	OBEX_DISCONNECT = 0x01,
	OBEX_PUT = 0x02,
	OBEX_GET = 0x03,
	OBEX_SETPATH = 0x05,
	OBEX_ABORT = 0x7F,
};

enum obex_response {
	OBEX_CONTINUE = 0x90,
	OBEX_SUCCESS = 0xA0,
	OBEX_BAD_REQUEST = 0xC0,
	OBEX_FORBIDDEN = 0xC3,
	OBEX_NOT_FOUND = 0xC4,
	OBEX_INTERNAL_ERROR = 0xD0,
	OBEX_NOT_IMPLEMENTED = 0xD1,
};

enum obex_header {
	OBEX_HEADER_NAME = 0x01,
	OBEX_HEADER_TYPE = 0x42,
	OBEX_HEADER_LENGTH = 0xC3,
	OBEX_HEADER_TARGET = 0x46,
	OBEX_HEADER_BODY = 0x48,
	OBEX_HEADER_END_OF_BODY = 0x49,
	OBEX_HEADER_WHO = 0x4A,
	OBEX_HEADER_PARAMETERS = 0x4C,
	OBEX_HEADER_CONNECTION_ID = 0xCB,
};

enum obex_parameter {
	OBEX_PARAMETER_INFO = 0x32,
	OBEX_PARAMETER_OPERATION = 0x34,
	OBEX_PARAMETER_SOURCE = 0x35,
	OBEX_PARAMETER_DESTINATION = 0x36,
};

enum obex_info {
	OBEX_INFO_TOTAL = 0x01,
	OBEX_INFO_FREE = 0x02,
};

enum obex_transfer {
	OBEX_TRANSFER_NONE,
	OBEX_TRANSFER_GET_HEADERS,
	OBEX_TRANSFER_GET_LISTING,
	OBEX_TRANSFER_GET_FILE,
	OBEX_TRANSFER_PUT,
};

struct obex_headers {
	bool has_name;
	bool is_bad_name;
	char name[OBEX_SERVER_NAME_MAX];
	char type[OBEX_TYPE_MAX];
	const uint8_t *target;
	uint32_t target_length;
	const uint8_t *parameters;
	uint32_t parameters_length;
	const uint8_t *body;
	uint32_t body_length;
	bool has_body;
	bool has_end_of_body;
};

struct obex_builder {
	uint8_t *data;
	uint32_t length;
	uint32_t capacity;
};

#define OBEX_TARGET_SIZE	16

// The OBEX File Transfer target: Bluetooth FTP 1.3, section 5.4.
static const uint8_t OBEX_FTP_TARGET[OBEX_TARGET_SIZE] = {
	0xF9, 0xEC, 0x7B, 0xC4, 0x95, 0x3C, 0x11, 0xD2, 0x98, 0x4E, 0x52, 0x54, 0x00, 0xDC, 0x9E, 0x09,
};

// The Siemens FlexMem target, as the stock firmware answers it: fw89 lib/obex/src/server.c, doc/obex.md.
static const uint8_t OBEX_FLEXMEM_TARGET[OBEX_TARGET_SIZE] = {
	0x6B, 0x01, 0xCB, 0x31, 0x41, 0x06, 0x11, 0xD4, 0x9A, 0x77, 0x00, 0x50, 0xDA, 0x3F, 0x47, 0x1F,
};

struct obex_server_status obex_server_status;

static char obex_server_folder[OBEX_FILES_PATH_MAX] = "/";
static char obex_server_path[OBEX_FILES_PATH_MAX];
static uint32_t obex_server_peer_max = OBEX_MIN_PACKET;
static enum obex_transfer obex_server_transfer;
static struct obex_headers obex_server_get;
static char *obex_server_listing;
static uint32_t obex_server_listing_length;
static uint32_t obex_server_listing_capacity;
static uint32_t obex_server_offset;
static obex_file_t obex_server_file;
static bool obex_server_has_sent_length;

static uint16_t obex_get16(const uint8_t *data) {
	return (data[0] << 8) | data[1];
}

static void obex_put16(uint8_t *data, uint16_t value) {
	data[0] = value >> 8;
	data[1] = value;
}

static void obex_put32(uint8_t *data, uint32_t value) {
	obex_put16(data, value >> 16);
	obex_put16(&data[2], value & 0xFFFF);
}

static void obex_server_finish_transfer(void) {
	if (obex_server_transfer == OBEX_TRANSFER_GET_FILE || obex_server_transfer == OBEX_TRANSFER_PUT)
		obex_files_close(&obex_server_file);
	free(obex_server_listing);
	obex_server_listing = NULL;
	obex_server_listing_length = 0;
	obex_server_listing_capacity = 0;
	obex_server_transfer = OBEX_TRANSFER_NONE;
	obex_server_status.activity = OBEX_SERVER_IDLE;
}

void obex_server_reset(void) {
	obex_server_finish_transfer();
	strcpy(obex_server_folder, "/");
	obex_server_peer_max = OBEX_MIN_PACKET;
	obex_server_status = (struct obex_server_status) { .activity = OBEX_SERVER_IDLE };
}

uint32_t obex_server_get_packet_length(const uint8_t *data, uint32_t length) {
	return length < OBEX_PACKET_HEADER_SIZE ? 0 : obex_get16(&data[1]);
}

static uint32_t obex_put_utf8(uint32_t code, char *out, uint32_t room) {
	uint32_t size = code < 0x80 ? 1 : code < 0x800 ? 2 : code < 0x10000 ? 3 : 4;
	if (size > room)
		return 0;
	if (size == 1) {
		out[0] = code;
		return 1;
	}
	for (uint32_t i = size - 1; i > 0; i--) {
		out[i] = 0x80 | (code & 0x3F);
		code >>= 6;
	}
	static const uint8_t LEADS[] = { 0, 0, 0xC0, 0xE0, 0xF0 };
	out[0] = LEADS[size] | code;
	return size;
}

static bool obex_decode_text(const uint8_t *data, uint32_t length, char *name, uint32_t capacity) {
	uint32_t used = 0;
	for (uint32_t i = 0; i + 1 < length; i += 2) {
		uint32_t code = obex_get16(&data[i]);
		if (code == 0)
			break;
		if (code >= 0xD800 && code < 0xDC00 && i + 3 < length) {
			uint32_t low = obex_get16(&data[i + 2]);
			code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
			i += 2;
		}
		uint32_t size = obex_put_utf8(code, &name[used], capacity - 1 - used);
		if (size == 0)
			return false;
		used += size;
	}
	name[used] = 0;
	return true;
}

static bool obex_is_valid_name(const char *name) {
	return !strpbrk(name, "/\\") && strcmp(name, ".") != 0 && strcmp(name, "..") != 0;
}

static bool obex_is_valid_path(const char *path) {
	return path[0] == '/' && !strchr(path, '\\') && !strstr(path, "/./") && !strstr(path, "/../") &&
		strcmp(strrchr(path, '/'), "/..") != 0 && strcmp(strrchr(path, '/'), "/.") != 0;
}

static const uint8_t *obex_find_parameter(const struct obex_headers *headers, uint8_t tag, uint32_t *length) {
	for (uint32_t offset = 0; offset + 2 <= headers->parameters_length;) {
		const uint8_t *entry = &headers->parameters[offset];
		if (offset + 2 + entry[1] > headers->parameters_length)
			return NULL;
		if (entry[0] == tag) {
			*length = entry[1];
			return &entry[2];
		}
		offset += 2 + entry[1];
	}
	return NULL;
}

static bool obex_parse_headers(const uint8_t *data, uint32_t length, struct obex_headers *headers) {
	for (uint32_t offset = 0; offset < length;) {
		uint8_t id = data[offset];
		uint32_t size;
		const uint8_t *value;
		uint32_t value_length;
		if ((id & 0xC0) == 0x80) {
			size = 2;
		} else if ((id & 0xC0) == 0xC0) {
			size = 5;
		} else {
			if (length - offset < 3)
				return false;
			size = obex_get16(&data[offset + 1]);
			if (size < 3)
				return false;
		}
		if (size > length - offset)
			return false;
		bool is_sequence = (id & 0x80) == 0;
		value = &data[offset + (is_sequence ? 3 : 1)];
		value_length = size - (is_sequence ? 3 : 1);
		switch (id) {
			case OBEX_HEADER_NAME:
				headers->has_name = true;
				headers->is_bad_name = !obex_decode_text(value, value_length, headers->name, sizeof(headers->name)) ||
					!obex_is_valid_name(headers->name);
				break;
			case OBEX_HEADER_TYPE:
				snprintf(headers->type, sizeof(headers->type), "%.*s", (int) value_length, (const char *) value);
				break;
			case OBEX_HEADER_TARGET:
				headers->target = value;
				headers->target_length = value_length;
				break;
			case OBEX_HEADER_PARAMETERS:
				headers->parameters = value;
				headers->parameters_length = value_length;
				break;
			case OBEX_HEADER_BODY:
			case OBEX_HEADER_END_OF_BODY:
				headers->body = value;
				headers->body_length = value_length;
				headers->has_body = true;
				headers->has_end_of_body = id == OBEX_HEADER_END_OF_BODY;
				break;
		}
		offset += size;
	}
	return true;
}

static void obex_build_start(struct obex_builder *builder, uint8_t *data, uint8_t code) {
	*builder = (struct obex_builder) {
		.data = data,
		.length = OBEX_PACKET_HEADER_SIZE,
		.capacity = MIN(obex_server_peer_max, OBEX_SERVER_PACKET_MAX),
	};
	data[0] = code;
}

static void obex_build_bytes(struct obex_builder *builder, const void *data, uint32_t length) {
	memcpy(&builder->data[builder->length], data, length);
	builder->length += length;
}

static void obex_build_sequence(struct obex_builder *builder, uint8_t id, const void *data, uint32_t length) {
	uint8_t header[3] = { id };
	obex_put16(&header[1], length + sizeof(header));
	obex_build_bytes(builder, header, sizeof(header));
	obex_build_bytes(builder, data, length);
}

static void obex_build_u32(struct obex_builder *builder, uint8_t id, uint32_t value) {
	uint8_t header[5] = { id };
	obex_put32(&header[1], value);
	obex_build_bytes(builder, header, sizeof(header));
}

static uint32_t obex_build_end(struct obex_builder *builder) {
	obex_put16(&builder->data[1], builder->length);
	return builder->length;
}

static uint32_t obex_respond(uint8_t *response, uint8_t code) {
	struct obex_builder builder;
	obex_build_start(&builder, response, code);
	return obex_build_end(&builder);
}

static bool obex_server_join(const char *name) {
	bool is_top = strcmp(obex_server_folder, "/") == 0;
	int length = snprintf(obex_server_path, sizeof(obex_server_path), "%s%s%s", obex_server_folder,
		is_top ? "" : "/", name);
	return length > 0 && (uint32_t) length < sizeof(obex_server_path);
}

static uint32_t obex_server_connect(const uint8_t *request, uint32_t length, uint8_t *response) {
	struct obex_headers headers = { .has_name = false };
	if (length < OBEX_PACKET_HEADER_SIZE + OBEX_CONNECT_FIELDS_SIZE)
		return obex_respond(response, OBEX_BAD_REQUEST);
	const uint8_t *fields = &request[OBEX_PACKET_HEADER_SIZE];
	uint32_t used = OBEX_PACKET_HEADER_SIZE + OBEX_CONNECT_FIELDS_SIZE;
	if (!obex_parse_headers(&request[used], length - used, &headers))
		return obex_respond(response, OBEX_BAD_REQUEST);
	const uint8_t *target = NULL;
	if (headers.target_length == OBEX_TARGET_SIZE && memcmp(headers.target, OBEX_FTP_TARGET, OBEX_TARGET_SIZE) == 0)
		target = OBEX_FTP_TARGET;
	if (headers.target_length == OBEX_TARGET_SIZE && memcmp(headers.target, OBEX_FLEXMEM_TARGET, OBEX_TARGET_SIZE) == 0)
		target = OBEX_FLEXMEM_TARGET;
	if (!target)
		return obex_respond(response, OBEX_NOT_FOUND);
	obex_server_reset();
	obex_server_peer_max = MAX(obex_get16(&fields[2]), OBEX_MIN_PACKET);
	obex_server_status.is_connected = true;

	struct obex_builder builder;
	obex_build_start(&builder, response, OBEX_SUCCESS);
	uint8_t parameters[OBEX_CONNECT_FIELDS_SIZE] = { OBEX_VERSION, 0 };
	obex_put16(&parameters[2], OBEX_SERVER_PACKET_MAX);
	obex_build_bytes(&builder, parameters, sizeof(parameters));
	obex_build_u32(&builder, OBEX_HEADER_CONNECTION_ID, OBEX_CONNECTION_ID);
	obex_build_sequence(&builder, OBEX_HEADER_WHO, target, OBEX_TARGET_SIZE);
	return obex_build_end(&builder);
}

static uint32_t obex_server_setpath(const uint8_t *request, uint32_t length, uint8_t *response) {
	struct obex_headers headers = { .has_name = false };
	uint32_t used = OBEX_PACKET_HEADER_SIZE + OBEX_SETPATH_FIELDS_SIZE;
	if (length < used || !obex_parse_headers(&request[used], length - used, &headers) || headers.is_bad_name)
		return obex_respond(response, OBEX_BAD_REQUEST);
	uint8_t flags = request[OBEX_PACKET_HEADER_SIZE];
	bool has_name = headers.has_name && headers.name[0] != 0;
	if (flags & OBEX_SETPATH_BACKUP) {
		if (strcmp(obex_server_folder, "/") == 0)
			return obex_respond(response, OBEX_NOT_FOUND);
		char *slash = strrchr(obex_server_folder, '/');
		*(slash == obex_server_folder ? &slash[1] : slash) = 0;
	} else if (!has_name) {
		strcpy(obex_server_folder, "/");
	}
	if (!has_name)
		return obex_respond(response, OBEX_SUCCESS);
	if (!obex_server_join(headers.name))
		return obex_respond(response, OBEX_BAD_REQUEST);
	enum obex_files_kind kind = obex_files_stat(obex_server_path);
	if (kind == OBEX_FILES_FILE)
		return obex_respond(response, OBEX_NOT_FOUND);
	if (kind == OBEX_FILES_MISSING) {
		if (flags & OBEX_SETPATH_NO_CREATE)
			return obex_respond(response, OBEX_NOT_FOUND);
		if (!obex_files_mkdir(obex_server_path))
			return obex_respond(response, OBEX_FORBIDDEN);
	}
	strcpy(obex_server_folder, obex_server_path);
	return obex_respond(response, OBEX_SUCCESS);
}

static bool obex_listing_append(const char *text, uint32_t length) {
	if (obex_server_listing_length + length > obex_server_listing_capacity) {
		uint32_t capacity = obex_server_listing_capacity + MAX(length, OBEX_LISTING_STEP);
		char *grown = realloc(obex_server_listing, capacity);
		if (!grown)
			return false;
		obex_server_listing = grown;
		obex_server_listing_capacity = capacity;
	}
	memcpy(&obex_server_listing[obex_server_listing_length], text, length);
	obex_server_listing_length += length;
	return true;
}

static bool obex_listing_print(const char *text) {
	return obex_listing_append(text, strlen(text));
}

static bool obex_listing_escape(const char *text) {
	for (; *text != 0; text++) {
		const char *escaped = NULL;
		switch (*text) {
			case '&':
				escaped = "&amp;";
				break;
			case '<':
				escaped = "&lt;";
				break;
			case '>':
				escaped = "&gt;";
				break;
			case '"':
				escaped = "&quot;";
				break;
		}
		if (escaped ? !obex_listing_print(escaped) : !obex_listing_append(text, 1))
			return false;
	}
	return true;
}

static bool obex_listing_add(__attribute__((unused)) void *context, const obex_files_entry_t *entry) {
	char attributes[64] = "";
	if (!entry->is_directory)
		snprintf(attributes, sizeof(attributes), " size=\"%lu\"", entry->size);
	if (entry->fat_time != 0) {
		uint32_t date = entry->fat_time >> 16;
		uint32_t time = entry->fat_time & 0xFFFF;
		uint32_t used = strlen(attributes);
		snprintf(&attributes[used], sizeof(attributes) - used, " modified=\"%04lu%02lu%02luT%02lu%02lu%02lu\"",
			1980 + (date >> 9), (date >> 5) & 0x0F, date & 0x1F, time >> 11, (time >> 5) & 0x3F, (time & 0x1F) * 2);
	}
	return obex_listing_print(entry->is_directory ? "<folder name=\"" : "<file name=\"") &&
		obex_listing_escape(entry->name) && obex_listing_print("\"") && obex_listing_print(attributes) &&
		obex_listing_print("/>\n");
}

static bool obex_server_build_listing(const char *folder) {
	static const char HEADER[] = "<?xml version=\"1.0\"?>\n"
		"<!DOCTYPE folder-listing SYSTEM \"obex-folder-listing.dtd\">\n"
		"<folder-listing version=\"1.0\">\n";
	if (!obex_listing_print(HEADER))
		return false;
	if (strcmp(folder, "/") != 0 && !obex_listing_print("<parent-folder/>\n"))
		return false;
	return obex_files_list(folder, obex_listing_add, NULL) && obex_listing_print("</folder-listing>\n");
}

static uint32_t obex_server_start_get(uint8_t *response) {
	struct obex_headers *headers = &obex_server_get;
	if (headers->is_bad_name)
		return obex_respond(response, OBEX_BAD_REQUEST);
	bool is_listing = strcmp(headers->type, OBEX_LISTING_TYPE) == 0;
	const char *path = obex_server_folder;
	if (headers->has_name && headers->name[0] != 0) {
		if (!obex_server_join(headers->name))
			return obex_respond(response, OBEX_BAD_REQUEST);
		path = obex_server_path;
	}
	snprintf(obex_server_status.name, sizeof(obex_server_status.name), "%s", path);
	obex_server_offset = 0;
	obex_server_has_sent_length = false;
	if (is_listing) {
		obex_server_transfer = OBEX_TRANSFER_GET_LISTING;
		obex_server_status.activity = OBEX_SERVER_LISTING;
		if (!obex_server_build_listing(path)) {
			obex_server_finish_transfer();
			return obex_respond(response, OBEX_NOT_FOUND);
		}
		obex_server_status.total = obex_server_listing_length;
		return 0;
	}
	if (!headers->has_name || !obex_files_open(path, &obex_server_file))
		return obex_respond(response, OBEX_NOT_FOUND);
	obex_server_transfer = OBEX_TRANSFER_GET_FILE;
	obex_server_status.activity = OBEX_SERVER_SENDING;
	obex_server_status.total = obex_server_file.size;
	return 0;
}

static uint32_t obex_server_continue_get(uint8_t *response) {
	struct obex_builder builder;
	obex_build_start(&builder, response, OBEX_CONTINUE);
	bool is_file = obex_server_transfer == OBEX_TRANSFER_GET_FILE;
	uint32_t total = is_file ? obex_server_file.size : obex_server_listing_length;
	if (!obex_server_has_sent_length) {
		obex_build_u32(&builder, OBEX_HEADER_LENGTH, total);
		obex_server_has_sent_length = true;
	}
	uint32_t room = builder.capacity - builder.length - OBEX_PACKET_HEADER_SIZE;
	uint32_t chunk = MIN(total - obex_server_offset, room);
	uint8_t *body = &builder.data[builder.length + OBEX_PACKET_HEADER_SIZE];
	if (is_file) {
		uint32_t read;
		if (!obex_files_read(&obex_server_file, body, chunk, &read) || read != chunk) {
			obex_server_finish_transfer();
			return obex_respond(response, OBEX_INTERNAL_ERROR);
		}
	} else {
		memcpy(body, &obex_server_listing[obex_server_offset], chunk);
	}
	obex_server_offset += chunk;
	obex_server_status.done = obex_server_offset;
	bool is_last = obex_server_offset == total;
	uint8_t header[OBEX_PACKET_HEADER_SIZE] = { is_last ? OBEX_HEADER_END_OF_BODY : OBEX_HEADER_BODY };
	obex_put16(&header[1], chunk + OBEX_PACKET_HEADER_SIZE);
	memcpy(&builder.data[builder.length], header, sizeof(header));
	builder.length += OBEX_PACKET_HEADER_SIZE + chunk;
	if (is_last) {
		response[0] = OBEX_SUCCESS;
		obex_server_finish_transfer();
	}
	return obex_build_end(&builder);
}

static const char *obex_server_info_root(const uint8_t *value, uint32_t length) {
	static char root[OBEX_SERVER_NAME_MAX];
	if (length >= 2 && value[1] <= length - 2 && obex_decode_text(&value[2], value[1], root, sizeof(root)) &&
		root[0] == '\\') {
		root[0] = '/';
		return root;
	}
	if (strcmp(obex_server_folder, "/") != 0)
		return obex_server_folder;
	return obex_files_stat("/SD") == OBEX_FILES_DIRECTORY ? "/SD" : "/FFS";
}

static uint32_t obex_server_info(const uint8_t *value, uint32_t length, uint8_t *response) {
	if (length < 1 || (value[0] != OBEX_INFO_TOTAL && value[0] != OBEX_INFO_FREE))
		return obex_respond(response, OBEX_BAD_REQUEST);
	uint32_t total;
	uint32_t available;
	if (!obex_files_get_space(obex_server_info_root(value, length), &total, &available))
		return obex_respond(response, OBEX_NOT_FOUND);
	uint8_t parameter[6] = { OBEX_PARAMETER_INFO, 4 };
	obex_put32(&parameter[2], value[0] == OBEX_INFO_TOTAL ? total : available);
	struct obex_builder builder;
	obex_build_start(&builder, response, OBEX_SUCCESS);
	obex_build_sequence(&builder, OBEX_HEADER_PARAMETERS, parameter, sizeof(parameter));
	return obex_build_end(&builder);
}

static uint32_t obex_server_move(const struct obex_headers *headers, uint8_t *response) {
	static char source[OBEX_FILES_PATH_MAX];
	static char destination[OBEX_FILES_PATH_MAX];
	uint32_t operation_length;
	uint32_t source_length;
	uint32_t destination_length;
	const uint8_t *operation = obex_find_parameter(headers, OBEX_PARAMETER_OPERATION, &operation_length);
	const uint8_t *from = obex_find_parameter(headers, OBEX_PARAMETER_SOURCE, &source_length);
	const uint8_t *to = obex_find_parameter(headers, OBEX_PARAMETER_DESTINATION, &destination_length);
	if (!operation || operation_length != 4 || memcmp(operation, "move", 4) != 0 || !from || !to)
		return obex_respond(response, OBEX_NOT_IMPLEMENTED);
	bool is_valid = obex_decode_text(from, source_length, source, sizeof(source)) &&
		obex_decode_text(to, destination_length, destination, sizeof(destination)) &&
		obex_is_valid_path(source) && obex_is_valid_path(destination);
	if (!is_valid)
		return obex_respond(response, OBEX_BAD_REQUEST);
	if (obex_files_stat(source) == OBEX_FILES_MISSING)
		return obex_respond(response, OBEX_NOT_FOUND);
	return obex_respond(response, obex_files_rename(source, destination) ? OBEX_SUCCESS : OBEX_FORBIDDEN);
}

static uint32_t obex_server_get_request(const uint8_t *request, uint32_t length, bool is_final, uint8_t *response) {
	if (obex_server_transfer == OBEX_TRANSFER_GET_LISTING || obex_server_transfer == OBEX_TRANSFER_GET_FILE)
		return obex_server_continue_get(response);
	if (obex_server_transfer != OBEX_TRANSFER_GET_HEADERS) {
		obex_server_finish_transfer();
		obex_server_get = (struct obex_headers) { .has_name = false };
		obex_server_transfer = OBEX_TRANSFER_GET_HEADERS;
	}
	uint32_t used = OBEX_PACKET_HEADER_SIZE;
	if (!obex_parse_headers(&request[used], length - used, &obex_server_get)) {
		obex_server_finish_transfer();
		return obex_respond(response, OBEX_BAD_REQUEST);
	}
	uint32_t info_length;
	const uint8_t *info = obex_find_parameter(&obex_server_get, OBEX_PARAMETER_INFO, &info_length);
	if (info && is_final) {
		obex_server_transfer = OBEX_TRANSFER_NONE;
		return obex_server_info(info, info_length, response);
	}
	if (!is_final)
		return obex_respond(response, OBEX_CONTINUE);
	uint32_t refused = obex_server_start_get(response);
	if (refused) {
		obex_server_transfer = OBEX_TRANSFER_NONE;
		return refused;
	}
	return obex_server_continue_get(response);
}

static uint32_t obex_server_put_request(const uint8_t *request, uint32_t length, bool is_final, uint8_t *response) {
	struct obex_headers headers = { .has_name = false };
	uint32_t used = OBEX_PACKET_HEADER_SIZE;
	if (!obex_parse_headers(&request[used], length - used, &headers) || headers.is_bad_name) {
		obex_server_finish_transfer();
		return obex_respond(response, OBEX_BAD_REQUEST);
	}
	uint32_t operation_length;
	if (obex_server_transfer != OBEX_TRANSFER_PUT &&
		obex_find_parameter(&headers, OBEX_PARAMETER_OPERATION, &operation_length)) {
		return obex_server_move(&headers, response);
	}
	if (obex_server_transfer != OBEX_TRANSFER_PUT) {
		obex_server_finish_transfer();
		if (!headers.has_name || headers.name[0] == 0 || !obex_server_join(headers.name))
			return obex_respond(response, OBEX_BAD_REQUEST);
		if (is_final && !headers.has_body) {
			bool is_removed = obex_files_remove(obex_server_path);
			return obex_respond(response, is_removed ? OBEX_SUCCESS : OBEX_NOT_FOUND);
		}
		if (!obex_files_create(obex_server_path, &obex_server_file))
			return obex_respond(response, OBEX_FORBIDDEN);
		obex_server_transfer = OBEX_TRANSFER_PUT;
		obex_server_status.activity = OBEX_SERVER_RECEIVING;
		snprintf(obex_server_status.name, sizeof(obex_server_status.name), "%s", obex_server_path);
		obex_server_status.done = 0;
		obex_server_status.total = 0;
	}
	if (headers.body_length && !obex_files_write(&obex_server_file, headers.body, headers.body_length)) {
		obex_server_finish_transfer();
		return obex_respond(response, OBEX_INTERNAL_ERROR);
	}
	obex_server_status.done = obex_server_file.size;
	if (!is_final)
		return obex_respond(response, OBEX_CONTINUE);
	obex_server_transfer = OBEX_TRANSFER_NONE;
	obex_server_status.activity = OBEX_SERVER_IDLE;
	return obex_respond(response, obex_files_close(&obex_server_file) ? OBEX_SUCCESS : OBEX_INTERNAL_ERROR);
}

uint32_t obex_server_handle(const uint8_t *request, uint32_t length, uint8_t *response) {
	uint8_t opcode = request[0] & ~OBEX_FINAL;
	bool is_final = (request[0] & OBEX_FINAL) != 0;
	if (opcode == OBEX_CONNECT)
		return obex_server_connect(request, length, response);
	if (!obex_server_status.is_connected)
		return obex_respond(response, OBEX_BAD_REQUEST);
	switch (opcode) {
		case OBEX_DISCONNECT:
			obex_server_reset();
			return obex_respond(response, OBEX_SUCCESS);
		case OBEX_ABORT:
			obex_server_finish_transfer();
			return obex_respond(response, OBEX_SUCCESS);
		case OBEX_SETPATH:
			obex_server_finish_transfer();
			return obex_server_setpath(request, length, response);
		case OBEX_GET:
			return obex_server_get_request(request, length, is_final, response);
		case OBEX_PUT:
			return obex_server_put_request(request, length, is_final, response);
	}
	obex_server_finish_transfer();
	return obex_respond(response, OBEX_NOT_IMPLEMENTED);
}
