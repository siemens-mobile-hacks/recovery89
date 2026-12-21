#include "chaos.h"

#include <pmb887x.h>
#include <string.h>
#include <usb-cdc-acm.h>

#include "bt-hci.h"
#include "bt-rfcomm.h"
#include "serial-link.h"
#include "usb-link.h"

#define CHAOS_FLASH_BASE 0xA0000000
#define CHAOS_BOOTCORE_MAGIC 0x534C
#define CHAOS_FRAME_MS 2000

enum bsl_state {
	BSL_WAIT_AT,
	BSL_WAIT_T,
	BSL_WAIT_START,
	BSL_LENGTH_LOW,
	BSL_LENGTH_HIGH,
	BSL_PAYLOAD,
	BSL_CHECKSUM,
	BSL_DONE,
};

struct chaos_region {
	uint16_t blocks_minus_one;
	uint16_t block_units;
};

struct chaos_info {
	char model[16];
	char manufacturer[16];
	uint8_t imei[16];
	uint8_t hash[16];
	uint32_t address;
	uint32_t phone_id;
	uint16_t boot_version;
	uint8_t reserved[6];
	uint16_t vendor;
	uint16_t device;
	uint8_t chips;
	uint8_t buffer_shift;
	uint8_t command_set_high;
	uint8_t regions;
	struct chaos_region region[10];
};

_Static_assert(sizeof(struct chaos_info) == 128, "Chaos info block");

static struct chaos_info info;
static uint8_t input[CDC_FIFO_SIZE] __attribute__((aligned(32)));
static uint32_t available;
static uint32_t cursor;
static uint8_t block[USB_DMA_CHUNK] __attribute__((aligned(32)));
static uint32_t crc_table[256];
static const uint32_t CHAOS_SPEEDS[] = {
	57600, 115200, 230400, 460800, 614400, 921600, 1228800, 1625000, 1500000, 3250000,
};

static const struct chaos_link *link;
static void (*report_progress)(void);
static struct flash_writer *writer;
static bool connected;
static bool speed_pending;
static enum bsl_state bsl_state;
static uint8_t bsl_checksum;
static stopwatch_t bsl_received;
struct chaos_status chaos_progress;

static void chaos_identify(void) {
	info = (struct chaos_info) { .address = CHAOS_FLASH_BASE };
	if (!flash_get_chip_count())
		return;
	const flash_chip_t *first = flash_get_chip(0);
	uint32_t header = CHAOS_FLASH_BASE + 0x200;
	if (MMIO16(header + 2) != CHAOS_BOOTCORE_MAGIC)
		header = CHAOS_FLASH_BASE + 0x1200;
	if (MMIO16(header + 2) == CHAOS_BOOTCORE_MAGIC) {
		info.boot_version = MMIO16(header);
		uint32_t offset = info.boot_version & 2 ? 4 : 0;
		bool early = header == CHAOS_FLASH_BASE + 0x200;
		uint32_t names = early ? 0x210 : 0x3E000;
		flash_read(FLASH_SPACE_MAIN, CHAOS_FLASH_BASE + names, (uint8_t *) &info, 32);
		flash_read(FLASH_SPACE_MAIN, CHAOS_FLASH_BASE + (early ? 0x65C + offset : 0x3E410), info.imei, 16);
		flash_read(FLASH_SPACE_MAIN, CHAOS_FLASH_BASE + (early ? 0x238 + offset : 0x3E400), info.hash, 16);
	}
	info.vendor = first->vid;
	info.device = first->pid[0];
	info.chips = flash_get_chip_count();
	if (first->write_buffer_size)
		info.buffer_shift = __builtin_ctz(first->write_buffer_size);
	info.command_set_high = first->command_set >> 8;
	for (uint32_t i = 0; i < info.chips; i++) {
		const flash_chip_t *chip = flash_get_chip(i);
		for (uint32_t j = 0; j < chip->region_count && info.regions < ARRAY_SIZE(info.region); j++) {
			info.region[info.regions++] = (struct chaos_region) {
				.blocks_minus_one = chip->regions[j].block_count - 1,
				.block_units = chip->regions[j].block_size / 256,
			};
		}
	}
	uint32_t otp[64];
	uint32_t length = first->command_set == FLASH_COMMAND_SET_AMD ? sizeof(otp) : 16;
	uint32_t otp_address = first->address + (first->command_set == FLASH_COMMAND_SET_AMD ? 0 : 2);
	if (!flash_is_range_valid(FLASH_SPACE_OTP, otp_address, length))
		return;
	flash_read(FLASH_SPACE_OTP, otp_address, (uint8_t *) otp, length);
	info.phone_id = 0x03F7E532;
	for (uint32_t i = 0; i < length / 4 && otp[i] != 0xFFFFFFFF; i++)
		info.phone_id ^= otp[i];
}

static bool chaos_fill(void) {
	cursor = 0;
	available = link->receive(input, sizeof(input));
	return available != 0;
}

static bool chaos_receive(uint8_t *dest, uint32_t size) {
	stopwatch_t start = stopwatch_get();
	while (size) {
		if (!available && !chaos_fill()) {
			if (stopwatch_elapsed_ms(start) >= CHAOS_FRAME_MS)
				return false;
			continue;
		}
		uint32_t part = MIN(available, size);
		memcpy(dest, input + cursor, part);
		cursor += part;
		available -= part;
		dest += part;
		size -= part;
	}
	return true;
}

static bool chaos_program(const flash_block_t *target, uint32_t address, uint32_t length) {
	static const uint8_t BEGIN[] = { 1, 1 };
	if (!link->send(BEGIN, sizeof(BEGIN)))
		return false;
	if (writer->program(target, writer->data).status != FLASH_STATUS_DONE)
		return link->send("\xEE\xEE", 2);

	uint16_t sum = 0;
	while (length) {
		uint32_t size = MIN(length, sizeof(block));
		flash_read(FLASH_SPACE_MAIN, address, block, size);
		for (uint32_t i = 0; i < size; i += 2)
			sum += block[i] | (block[i + 1] << 8);
		address += size;
		length -= size;
	}
	uint8_t result[] = { 2, 2, 3, 3, sum, sum >> 8, 'O', 'K' };
	return link->send(result, sizeof(result));
}

static bool chaos_range(enum chaos_command command) {
	uint32_t fields[2];
	if (!chaos_receive((uint8_t *) fields, sizeof(fields)))
		return false;
	uint32_t address = __builtin_bswap32(fields[0]);
	uint32_t length = __builtin_bswap32(fields[1]);
	chaos_progress = (struct chaos_status) { .command = command, .address = address, .length = length };
	stopwatch_t start = stopwatch_get();
	bool writing = command == CHAOS_FLASH;
	if (writing && length > FLASH_MAX_BLOCK_SIZE)
		return false;
	bool valid = length && flash_is_range_valid(FLASH_SPACE_MAIN, address, length);
	if (!valid && !writing)
		return false;

	flash_block_t target;
	uint32_t start_offset = 0;
	if (writing && valid) {
		valid = !(length & 1) && flash_get_block(FLASH_SPACE_MAIN, address, &target);
		if (valid) {
			start_offset = address - target.address;
			valid = target.size <= FLASH_MAX_BLOCK_SIZE && length <= target.size - start_offset;
		}
		if (valid && writer)
			flash_read(FLASH_SPACE_MAIN, target.address, writer->data, target.size);
	}

	uint32_t crc = 0xFFFFFFFF;
	uint8_t checksum = 0;
	uint8_t blank = 0xFF;
	for (uint32_t offset = 0; offset < length;) {
		uint32_t size = MIN(length - offset, sizeof(block));
		if (writing) {
			if (!chaos_receive(block, size))
				return false;
			if (valid && writer)
				memcpy(writer->data + start_offset + offset, block, size);
		} else {
			flash_read(FLASH_SPACE_MAIN, address + offset, block, size);
		}

		if (command == CHAOS_CRC) {
			for (uint32_t i = 0; i < size; i++)
				crc = (crc >> 8) ^ crc_table[(crc ^ block[i]) & 0xFF];
		} else if (command == CHAOS_TEST) {
			for (uint32_t i = 0; i < size; i++)
				blank &= block[i];
		} else {
			for (uint32_t i = 0; i < size; i++)
				checksum ^= block[i];
			if (!writing && !link->send(block, size))
				return false;
		}
		offset += size;
		chaos_progress.transferred = offset;
		chaos_progress.elapsed_ms = stopwatch_elapsed_ms(start);
		if (report_progress)
			report_progress();
	}

	if (command == CHAOS_CRC)
		return link->send(&crc, sizeof(crc));
	if (command == CHAOS_TEST) {
		uint8_t result = blank == 0xFF ? 0xFF : 0;
		return link->send(&result, 1);
	}
	if (writing) {
		uint8_t expected;
		if (!chaos_receive(&expected, 1))
			return false;
		if (expected != checksum)
			return link->send("\xBB\xBB", 2);
		if (!valid)
			return link->send("\xFF\xFF", 2);
		if (!writer)
			return link->send("\xEE\xEE", 2);
		return chaos_program(&target, address, length);
	}
	uint8_t end[] = { 'O', 'K', checksum, 0 };
	return link->send(end, sizeof(end));
}

static void chaos_reset(void) {
	available = 0;
	connected = false;
	speed_pending = false;
	bsl_state = BSL_WAIT_AT;
	chaos_progress = (struct chaos_status) { 0 };
}

static bool chaos_bsl_poll(void) {
	bsl_received = stopwatch_get();
	while (available) {
		uint8_t byte = input[cursor++];
		available--;
		switch (bsl_state) {
			case BSL_WAIT_AT:
				if (byte == 'A')
					bsl_state = BSL_WAIT_T;
				break;
			case BSL_WAIT_T:
				if (byte == 'T') {
					bsl_state = BSL_WAIT_START;
					chaos_progress = (struct chaos_status) { .command = CHAOS_BSL };
					return link->send("\xC0", 1);
				}
				if (byte != 'A')
					bsl_state = BSL_WAIT_AT;
				break;
			case BSL_WAIT_START:
				if (byte == CHAOS_BSL) {
					bsl_state = BSL_LENGTH_LOW;
				} else if (byte == 'A') {
					bsl_state = BSL_WAIT_T;
				}
				break;
			case BSL_LENGTH_LOW:
				chaos_progress = (struct chaos_status) { .command = CHAOS_BSL, .length = byte };
				bsl_state = BSL_LENGTH_HIGH;
				break;
			case BSL_LENGTH_HIGH:
				chaos_progress.length |= (uint32_t) byte << 8;
				bsl_checksum = 0;
				bsl_state = chaos_progress.length ? BSL_PAYLOAD : BSL_CHECKSUM;
				break;
			case BSL_PAYLOAD:
				bsl_checksum ^= byte;
				chaos_progress.transferred++;
				if (chaos_progress.transferred == chaos_progress.length)
					bsl_state = BSL_CHECKSUM;
				break;
			case BSL_CHECKSUM:
				if (byte != bsl_checksum) {
					chaos_progress = (struct chaos_status) { .command = CHAOS_BSL };
					bsl_state = BSL_LENGTH_LOW;
					return link->send("\x1C", 1);
				}
				bsl_state = BSL_DONE;
				chaos_progress.command = CHAOS_HELLO;
				return link->send("\xC1\xA5", 2);
			case BSL_DONE:
				return false;
		}
	}
	return true;
}

void chaos_start(const struct chaos_link *transport, void (*report)(void), struct flash_writer *image) {
	link = transport;
	writer = image;
	report_progress = report;
	chaos_reset();
	for (uint32_t i = 0; i < ARRAY_SIZE(crc_table); i++) {
		uint32_t value = i;
		for (uint32_t bit = 0; bit < 8; bit++)
			value = (value >> 1) ^ ((value & 1) ? 0xEDB88320 : 0);
		crc_table[i] = value;
	}
	chaos_identify();
}

bool chaos_poll(void) {
	link->poll();
	bool is_hangup = link->poll_hangup();
	if (link->poll_reset() || (bsl_state == BSL_DONE && is_hangup))
		chaos_reset();
	if (!link->is_ready())
		return true;
	if (bsl_state != BSL_WAIT_AT && bsl_state != BSL_DONE && stopwatch_elapsed_ms(bsl_received) >= CHAOS_FRAME_MS)
		chaos_reset();
	if (!available && !chaos_fill())
		return true;
	if (bsl_state != BSL_DONE)
		return chaos_bsl_poll();
	uint8_t command = input[cursor++];
	available--;
	if (command == CHAOS_PING) {
		connected = true;
		if (chaos_progress.command == CHAOS_HELLO)
			chaos_progress = (struct chaos_status) { .command = CHAOS_PING };
		bool ok = link->send(speed_pending ? "H" : "R", 1);
		speed_pending = false;
		return ok;
	}
	if (!connected || speed_pending || command == CHAOS_KEEPALIVE)
		return true;
	switch (command) {
		case CHAOS_SET_SPEED: {
			uint8_t code;
			if (!chaos_receive(&code, 1))
				return false;
			if (code >= ARRAY_SIZE(CHAOS_SPEEDS) || !link->can_set_speed(CHAOS_SPEEDS[code]))
				return true;
			speed_pending = true;
			if (!link->send("h", 1))
				return false;
			link->set_speed(CHAOS_SPEEDS[code]);
			return true;
		}
		case CHAOS_INFO:
			chaos_progress = (struct chaos_status) { .command = CHAOS_INFO };
			return link->send(&info, sizeof(info)) && link->send(&info, 0);
		case CHAOS_QUIT:
			if (!link->restart())
				return false;
			chaos_reset();
			return true;
		case CHAOS_READ:
		case CHAOS_TEST:
		case CHAOS_CRC:
		case CHAOS_FLASH:
			if (!chaos_range(command))
				chaos_reset();
			return true;
	}
	return true;
}

static bool chaos_usb_is_ready(void) {
	return usb_link_configured;
}

static bool chaos_usb_poll_hangup(void) {
	static bool previous_dtr;
	bool dtr = usb_link_dtr;
	bool is_hangup = previous_dtr && !dtr;
	previous_dtr = dtr;
	return is_hangup;
}

static uint32_t chaos_usb_receive(uint8_t *data, uint32_t size) {
	uint32_t packet;
	if (!usb_link_has_packet(&packet) || packet > size || !usb_link_receive(data, packet))
		return 0;
	return packet;
}

static bool chaos_any_speed(__attribute__((unused)) uint32_t baud_rate) {
	return true;
}

static void chaos_keep_speed(__attribute__((unused)) uint32_t baud_rate) {
}

static void chaos_no_poll(void) {
}

static bool chaos_no_event(void) {
	return false;
}

static bool chaos_end_session(void) {
	return false;
}

static bool chaos_wait_for_session(void) {
	return true;
}

const struct chaos_link chaos_usb_link = {
	.poll = chaos_no_poll,
	.is_ready = chaos_usb_is_ready,
	.poll_reset = usb_link_poll_reset,
	.poll_hangup = chaos_usb_poll_hangup,
	.receive = chaos_usb_receive,
	.send = usb_link_send,
	.can_set_speed = chaos_any_speed,
	.set_speed = chaos_keep_speed,
	.restart = chaos_end_session,
};

static bool chaos_serial_is_ready(void) {
	return true;
}

static bool chaos_serial_restart(void) {
	serial_link_set_speed(SERIAL_LINK_BOOT_BAUD_RATE);
	return true;
}

const struct chaos_link chaos_serial_link = {
	.poll = chaos_no_poll,
	.is_ready = chaos_serial_is_ready,
	.poll_reset = chaos_no_event,
	.poll_hangup = chaos_no_event,
	.receive = serial_link_receive,
	.send = serial_link_send,
	.can_set_speed = serial_link_can_set_speed,
	.set_speed = serial_link_set_speed,
	.restart = chaos_serial_restart,
};

const struct chaos_link chaos_bluetooth_link = {
	.poll = bt_hci_poll,
	.is_ready = bt_rfcomm_is_connected,
	.poll_reset = bt_rfcomm_poll_disconnect,
	.poll_hangup = chaos_no_event,
	.receive = bt_rfcomm_read,
	.send = bt_rfcomm_write,
	.can_set_speed = chaos_any_speed,
	.set_speed = chaos_keep_speed,
	.restart = chaos_wait_for_session,
};
