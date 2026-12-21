#include "serial-link.h"

#include <dmac.h>
#include <pmb887x.h>
#include <string.h>
#include <usart.h>

#include "cache.h"

#define SERIAL_LINK_USART				USART0
#define SERIAL_LINK_DMA_CHANNEL			3
#define SERIAL_LINK_CHUNK_SIZE			2048
#define SERIAL_LINK_CHUNKS				16
#define SERIAL_LINK_RING_SIZE			(SERIAL_LINK_CHUNK_SIZE * SERIAL_LINK_CHUNKS)
#define SERIAL_LINK_FRAME_BITS			10
#define SERIAL_LINK_DRAIN_FRAMES		2
#define SERIAL_LINK_BAUD_CLOCK_DIVIDER	16

struct serial_link_item {
	uint32_t source;
	uint32_t destination;
	uint32_t next;
	uint32_t control;
};

struct serial_link_state {
	uint32_t clc;
	uint32_t con;
	uint32_t bg;
	uint32_t fdv;
	uint32_t rxfcon;
	uint32_t txfcon;
	uint32_t dmae;
	uint32_t rxd_pin;
	uint32_t txd_pin;
	uint32_t serial_enable_pin;
};

static uint8_t serial_link_ring[SERIAL_LINK_RING_SIZE] __attribute__((aligned(32)));
static struct serial_link_item serial_link_items[SERIAL_LINK_CHUNKS] __attribute__((aligned(32)));
static struct serial_link_state serial_link_saved;
static uint32_t serial_link_read;
uint32_t serial_link_baud_rate;

static void serial_link_start_dma(void) {
	uint32_t control = SERIAL_LINK_CHUNK_SIZE | DMAC_CH_CONTROL_SB_SIZE_SZ_1 | DMAC_CH_CONTROL_DB_SIZE_SZ_1 |
		DMAC_CH_CONTROL_S_WIDTH_BYTE | DMAC_CH_CONTROL_D_WIDTH_BYTE | USART0_DMA_RX_AHB |
		DMAC_CH_CONTROL_D_AHB1 | DMAC_CH_CONTROL_DI;
	for (uint32_t i = 0; i < SERIAL_LINK_CHUNKS; i++) {
		serial_link_items[i] = (struct serial_link_item) {
			.source = (uint32_t) &USART_RXB(SERIAL_LINK_USART),
			.destination = (uint32_t) &serial_link_ring[i * SERIAL_LINK_CHUNK_SIZE],
			.next = (uint32_t) &serial_link_items[(i + 1) % SERIAL_LINK_CHUNKS],
			.control = control,
		};
	}
	cache_clean_range(serial_link_items, sizeof(serial_link_items));
	cache_flush_range(serial_link_ring, sizeof(serial_link_ring));

	DMAC_CONFIG = DMAC_CONFIG_ENABLE;
	dmac_request_select(USART0_DMA_RX_REQUEST, USART0_DMA_RX_SELECT);
	DMAC_CH_CONFIG(SERIAL_LINK_DMA_CHANNEL) = 0;
	DMAC_TC_CLEAR = BIT(SERIAL_LINK_DMA_CHANNEL);
	DMAC_ERR_CLEAR = BIT(SERIAL_LINK_DMA_CHANNEL);
	DMAC_CH_SRC_ADDR(SERIAL_LINK_DMA_CHANNEL) = serial_link_items[0].source;
	DMAC_CH_DST_ADDR(SERIAL_LINK_DMA_CHANNEL) = serial_link_items[0].destination;
	DMAC_CH_LLI(SERIAL_LINK_DMA_CHANNEL) = serial_link_items[0].next;
	DMAC_CH_CONTROL(SERIAL_LINK_DMA_CHANNEL) = control;
	DMAC_CH_CONFIG(SERIAL_LINK_DMA_CHANNEL) = (USART0_DMA_RX_REQUEST << DMAC_CH_CONFIG_SRC_PERIPH_SHIFT) |
		DMAC_CH_CONFIG_FLOW_CTRL_PER2MEM | DMAC_CH_CONFIG_ENABLE;
	serial_link_read = 0;
}

void serial_link_start(void) {
	serial_link_saved = (struct serial_link_state) {
		.clc = USART_CLC(SERIAL_LINK_USART),
		.con = USART_CON(SERIAL_LINK_USART),
		.bg = USART_BG(SERIAL_LINK_USART),
		.fdv = USART_FDV(SERIAL_LINK_USART),
		.rxfcon = USART_RXFCON(SERIAL_LINK_USART),
		.txfcon = USART_TXFCON(SERIAL_LINK_USART),
		.dmae = USART_DMAE(SERIAL_LINK_USART),
		.rxd_pin = GPIO_PIN(GPIO_USART0_RXD),
		.txd_pin = GPIO_PIN(GPIO_USART0_TXD),
		.serial_enable_pin = GPIO_PIN(GPIO_SERIAL_EN),
	};
	// The connector's serial lines pass a switch enabled by SERIAL_EN, which the stock drives high:
	// fw89 doc/hw/board-el71.md facts 58 and 114, board-s68.md fact 64.
	GPIO_PIN(GPIO_SERIAL_EN) = GPIO_PS_MANUAL | GPIO_DIR_OUT | GPIO_DATA_HIGH;
	// The stock leaves autobaud detection on, which overrides the baud rate generator: fw89 doc/hw/usart.md fact 7.
	USART_WHBABCON(SERIAL_LINK_USART) = USART_WHBABCON_CLRABEN;
	USART_ABCON(SERIAL_LINK_USART) = 0;
	usart_init(SERIAL_LINK_USART, SERIAL_LINK_BOOT_BAUD_RATE);
	serial_link_baud_rate = SERIAL_LINK_BOOT_BAUD_RATE;
	USART_RXFCON(SERIAL_LINK_USART) = USART_RXFCON_RXFEN | USART_RXFCON_RXFFLU | (1 << USART_RXFCON_RXFITL_SHIFT);
	USART_DMAE(SERIAL_LINK_USART) = USART_DMAE_RX;
	serial_link_start_dma();
}

void serial_link_stop(void) {
	DMAC_CH_CONFIG(SERIAL_LINK_DMA_CHANNEL) = 0;
	USART_DMAE(SERIAL_LINK_USART) = serial_link_saved.dmae;
	USART_CON(SERIAL_LINK_USART) = 0;
	USART_BG(SERIAL_LINK_USART) = serial_link_saved.bg;
	USART_FDV(SERIAL_LINK_USART) = serial_link_saved.fdv;
	USART_RXFCON(SERIAL_LINK_USART) = serial_link_saved.rxfcon;
	USART_TXFCON(SERIAL_LINK_USART) = serial_link_saved.txfcon;
	USART_CON(SERIAL_LINK_USART) = serial_link_saved.con;
	USART_CLC(SERIAL_LINK_USART) = serial_link_saved.clc;
	GPIO_PIN(GPIO_USART0_RXD) = serial_link_saved.rxd_pin;
	GPIO_PIN(GPIO_USART0_TXD) = serial_link_saved.txd_pin;
	GPIO_PIN(GPIO_SERIAL_EN) = serial_link_saved.serial_enable_pin;
}

static uint32_t serial_link_get_write_offset(void) {
	return DMAC_CH_DST_ADDR(SERIAL_LINK_DMA_CHANNEL) - (uint32_t) serial_link_ring;
}

uint32_t serial_link_receive(uint8_t *data, uint32_t size) {
	uint32_t write = serial_link_get_write_offset() % SERIAL_LINK_RING_SIZE;
	uint32_t end = write >= serial_link_read ? write : SERIAL_LINK_RING_SIZE;
	uint32_t count = MIN(end - serial_link_read, size);
	if (count == 0)
		return 0;
	cache_flush_range(&serial_link_ring[serial_link_read], count);
	memcpy(data, &serial_link_ring[serial_link_read], count);
	serial_link_read = (serial_link_read + count) % SERIAL_LINK_RING_SIZE;
	return count;
}

bool serial_link_send(const void *data, uint32_t size) {
	usart_write(SERIAL_LINK_USART, data, size);
	return true;
}

bool serial_link_can_set_speed(uint32_t baud_rate) {
	return baud_rate <= cpu_get_fpi1_freq() / SERIAL_LINK_BAUD_CLOCK_DIVIDER;
}

void serial_link_set_speed(uint32_t baud_rate) {
	while (usart_get_tx_fifo_level(SERIAL_LINK_USART) != 0);
	// RIS.TX may come as the last frame starts, so the line is idle only about two frames later:
	// fw89 doc/hw/usart.md facts 5 and 6.
	stopwatch_usleep_wd(SERIAL_LINK_DRAIN_FRAMES * SERIAL_LINK_FRAME_BITS * 1000000 / serial_link_baud_rate + 1);
	usart_set_speed(SERIAL_LINK_USART, baud_rate);
	serial_link_baud_rate = baud_rate;
}
