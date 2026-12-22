#include "obex-link.h"

#include <ctype.h>
#include <pmb887x.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "obex-server.h"

#define OBEX_LINK_LINE_MAX			128
#define OBEX_LINK_ESCAPE			'+'
#define OBEX_LINK_ESCAPE_COUNT		3
#define OBEX_LINK_GUARD_MS			800
#define OBEX_LINK_STALL_MS			2000
#define OBEX_LINK_PACKET_MIN		3
#define OBEX_LINK_MANUFACTURER		"SIEMENS"
#define OBEX_LINK_REVISION			"Recovery89"
#define OBEX_LINK_SQWE_IDLE			2

enum obex_link_mode {
	OBEX_LINK_COMMANDS,
	OBEX_LINK_OBEX,
};

enum obex_link_result {
	OBEX_LINK_OK,
	OBEX_LINK_ERROR,
	OBEX_LINK_SWITCH,
};

struct obex_link_state {
	enum obex_link_mode mode;
	bool has_commands;
	bool is_echo;
	bool is_quiet;
	bool is_verbose;
	uint8_t sqwe;
	char line[OBEX_LINK_LINE_MAX];
	uint32_t line_length;
	uint32_t received;
	uint32_t escapes;
	stopwatch_t last_byte;
	const char *model;
	obex_link_send_t send;
	uint8_t *request;
	uint8_t *response;
};

static struct obex_link_state obex_link;

static void obex_link_print(const char *text) {
	obex_link.send(text, strlen(text));
}

static void obex_link_info(const char *text) {
	if (obex_link.is_verbose)
		obex_link_print("\r\n");
	obex_link_print(text);
	obex_link_print("\r\n");
}

static void obex_link_result(bool is_ok) {
	if (obex_link.is_quiet)
		return;
	if (obex_link.is_verbose)
		obex_link_print(is_ok ? "\r\nOK\r\n" : "\r\nERROR\r\n");
	else
		obex_link_print(is_ok ? "0\r" : "4\r");
}

static void obex_link_reset_commands(void) {
	obex_link.is_echo = true;
	obex_link.is_quiet = false;
	obex_link.is_verbose = true;
}

static void obex_link_enter(enum obex_link_mode mode) {
	obex_link.mode = mode;
	obex_link.received = 0;
	obex_link.escapes = 0;
	obex_link.line_length = 0;
	obex_server_reset();
}

// The extended commands that Siemens PC tools send before AT^SQWE=3: fw89 lib/obex/src/link.c, doc/obex.md.
static enum obex_link_result obex_link_extended(char prefix, const char *name, const char *argument) {
	bool is_query = strcmp(argument, "?") == 0;
	bool is_test = strcmp(argument, "=?") == 0;
	if (prefix == '+') {
		const char *answer = NULL;
		if (strcmp(name, "CGMI") == 0 || strcmp(name, "GMI") == 0)
			answer = OBEX_LINK_MANUFACTURER;
		else if (strcmp(name, "CGMM") == 0 || strcmp(name, "GMM") == 0)
			answer = obex_link.model;
		else if (strcmp(name, "CGMR") == 0 || strcmp(name, "GMR") == 0)
			answer = OBEX_LINK_REVISION;
		else if (strcmp(name, "IPR") == 0 || strcmp(name, "CMEE") == 0 || strcmp(name, "CSCS") == 0)
			return OBEX_LINK_OK;
		if (!answer || (argument[0] != 0 && !is_test))
			return OBEX_LINK_ERROR;
		if (!is_test)
			obex_link_info(answer);
		return OBEX_LINK_OK;
	}
	if (strcmp(name, "SQWE") != 0)
		return OBEX_LINK_ERROR;
	if (is_test) {
		obex_link_info("^SQWE: (0,3)");
		return OBEX_LINK_OK;
	}
	if (is_query) {
		char text[16];
		snprintf(text, sizeof(text), "^SQWE: %u", obex_link.sqwe);
		obex_link_info(text);
		return OBEX_LINK_OK;
	}
	if (strcmp(argument, "=0") == 0) {
		obex_link.sqwe = 0;
		return OBEX_LINK_OK;
	}
	return strcmp(argument, "=3") == 0 ? OBEX_LINK_SWITCH : OBEX_LINK_ERROR;
}

static enum obex_link_result obex_link_commands(const char *command) {
	enum obex_link_result result = OBEX_LINK_OK;
	while (*command != 0) {
		char letter = toupper((unsigned char) *command);
		if (letter == ' ' || letter == ';') {
			command++;
			continue;
		}
		if (letter == '+' || letter == '^') {
			char name[16];
			char argument[64];
			uint32_t name_length = 0;
			uint32_t argument_length = 0;
			command++;
			while (isalnum((unsigned char) *command) && name_length < sizeof(name) - 1)
				name[name_length++] = toupper((unsigned char) *command++);
			name[name_length] = 0;
			while (*command != 0 && *command != ';' && argument_length < sizeof(argument) - 1)
				argument[argument_length++] = *command++;
			while (argument_length != 0 && argument[argument_length - 1] == ' ')
				argument_length--;
			argument[argument_length] = 0;
			result = obex_link_extended(letter, name, argument);
			if (result != OBEX_LINK_OK)
				return result;
			continue;
		}
		if (!strchr("EQVZIHLMX&", letter))
			return OBEX_LINK_ERROR;
		command++;
		if (letter == '&')
			command++;
		uint32_t value = 0;
		while (isdigit((unsigned char) *command))
			value = value * 10 + (*command++ - '0');
		if ((letter == 'E' || letter == 'Q' || letter == 'V') && value > 1)
			return OBEX_LINK_ERROR;
		if (letter == 'E')
			obex_link.is_echo = value;
		else if (letter == 'Q')
			obex_link.is_quiet = value;
		else if (letter == 'V')
			obex_link.is_verbose = value;
		else if (letter == 'Z')
			obex_link_reset_commands();
		else if (letter == 'I')
			obex_link_info(obex_link.model);
	}
	return result;
}

static void obex_link_line(void) {
	obex_link.line[obex_link.line_length] = 0;
	const char *start = obex_link.line;
	while (*start != 0 && !isalnum((unsigned char) *start))
		start++;
	obex_link.line_length = 0;
	if (toupper((unsigned char) start[0]) != 'A' || toupper((unsigned char) start[1]) != 'T')
		return;
	enum obex_link_result result = obex_link_commands(&start[2]);
	obex_link_result(result != OBEX_LINK_ERROR);
	if (result == OBEX_LINK_SWITCH) {
		obex_link_enter(OBEX_LINK_OBEX);
		obex_link.sqwe = 3;
	}
}

static void obex_link_command_byte(uint8_t byte) {
	if (obex_link.is_echo && byte != '\n')
		obex_link.send(&byte, 1);
	if (byte == '\r') {
		obex_link_line();
		return;
	}
	if (byte == '\b' && obex_link.line_length != 0)
		obex_link.line_length--;
	else if (byte >= ' ' && obex_link.line_length < OBEX_LINK_LINE_MAX - 1)
		obex_link.line[obex_link.line_length++] = byte;
}

static void obex_link_obex_byte(uint8_t byte) {
	obex_link.request[obex_link.received++] = byte;
	uint32_t length = obex_server_get_packet_length(obex_link.request, obex_link.received);
	if (length != 0 && (length < OBEX_LINK_PACKET_MIN || length > OBEX_SERVER_PACKET_MAX)) {
		obex_link.received = 0;
		return;
	}
	if (length == 0 || obex_link.received < length)
		return;
	obex_link.received = 0;
	obex_link.send(obex_link.response, obex_server_handle(obex_link.request, length, obex_link.response));
}

static void obex_link_data_byte(uint8_t byte, uint32_t quiet_ms) {
	bool is_escape = obex_link.has_commands && byte == OBEX_LINK_ESCAPE &&
		obex_link.escapes < OBEX_LINK_ESCAPE_COUNT && (obex_link.escapes != 0 || quiet_ms >= OBEX_LINK_GUARD_MS);
	if (is_escape) {
		obex_link.escapes++;
		return;
	}
	bool is_command = obex_link.has_commands && obex_link.escapes == 0 && obex_link.received == 0 &&
		!obex_server_status.is_connected && isalpha(byte);
	if (is_command) {
		obex_link_enter(OBEX_LINK_COMMANDS);
		obex_link_command_byte(byte);
		return;
	}
	for (; obex_link.escapes != 0; obex_link.escapes--)
		obex_link_obex_byte(OBEX_LINK_ESCAPE);
	obex_link_obex_byte(byte);
}

bool obex_link_start(bool has_commands, const char *model, obex_link_send_t send) {
	obex_link_stop();
	obex_link.request = malloc(OBEX_SERVER_PACKET_MAX);
	obex_link.response = malloc(OBEX_SERVER_PACKET_MAX);
	obex_link.has_commands = has_commands;
	obex_link.model = model;
	obex_link.send = send;
	obex_link.sqwe = OBEX_LINK_SQWE_IDLE;
	obex_link.last_byte = stopwatch_get();
	obex_link_reset_commands();
	obex_link_enter(has_commands ? OBEX_LINK_COMMANDS : OBEX_LINK_OBEX);
	return obex_link.request && obex_link.response;
}

void obex_link_stop(void) {
	obex_server_reset();
	free(obex_link.request);
	free(obex_link.response);
	obex_link.request = NULL;
	obex_link.response = NULL;
}

void obex_link_receive(const uint8_t *data, uint32_t length) {
	for (uint32_t i = 0; i < length; i++) {
		uint32_t quiet_ms = stopwatch_elapsed_ms(obex_link.last_byte);
		obex_link.last_byte = stopwatch_get();
		if (obex_link.mode == OBEX_LINK_COMMANDS)
			obex_link_command_byte(data[i]);
		else
			obex_link_data_byte(data[i], quiet_ms);
	}
}

void obex_link_poll(void) {
	if (obex_link.mode != OBEX_LINK_OBEX)
		return;
	uint32_t quiet_ms = stopwatch_elapsed_ms(obex_link.last_byte);
	if (obex_link.escapes == OBEX_LINK_ESCAPE_COUNT && quiet_ms >= OBEX_LINK_GUARD_MS) {
		obex_link_enter(OBEX_LINK_COMMANDS);
		obex_link.sqwe = 0;
		return;
	}
	if ((obex_link.escapes != 0 || obex_link.received != 0) && quiet_ms >= OBEX_LINK_STALL_MS) {
		obex_link.escapes = 0;
		obex_link.received = 0;
	}
}
