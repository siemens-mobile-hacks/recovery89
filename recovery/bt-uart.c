#include "bt-uart.h"

#include <pmb887x.h>
#include <pmic/D1094XX.h>
#include <usart.h>

#include "pasic.h"

#define BT_UART_USART				USART1
#define BT_UART_BOOT_BAUD_RATE		115200
#define BT_UART_RTS_TRIGGER			6
#define BT_UART_RESET_MS			10
#define BT_UART_BOOT_MS				80
#define BT_UART_CTS_TIMEOUT_MS		250
#define BT_UART_FRAME_BITS			10
#define BT_UART_DRAIN_FRAMES		2
#define BT_UART_RESET_LOW			D1094XX_OUTPORT_CONTROL_MODE_OUTPUT
#define BT_UART_RESET_HIGH			(D1094XX_OUTPORT_CONTROL_MODE_OUTPUT | D1094XX_OUTPORT_CONTROL_LEVEL)

struct bt_uart_state {
	uint32_t pins[4];
	uint32_t clk32_pin;
	uint32_t clk32_enable;
	uint8_t outport;
};

static const uint8_t BT_UART_PINS[] = { GPIO_BT_RX, GPIO_BT_TX, GPIO_BT_RTS, GPIO_BT_CTS };

static struct bt_uart_state bt_uart_saved;
static uint32_t bt_uart_baud_rate;

static void bt_uart_configure(void) {
	USART_CLC(BT_UART_USART) = 1 << MOD_CLC_RMC_SHIFT;
	USART_IMSC(BT_UART_USART) = 0;
	USART_CON(BT_UART_USART) = 0;
	USART_WHBABCON(BT_UART_USART) = USART_WHBABCON_CLRABEN;
	USART_ABCON(BT_UART_USART) = 0;
	usart_set_speed(BT_UART_USART, BT_UART_BOOT_BAUD_RATE);
	USART_RXFCON(BT_UART_USART) = USART_RXFCON_RXFEN | USART_RXFCON_RXFFLU;
	USART_TXFCON(BT_UART_USART) = USART_TXFCON_TXFEN | USART_TXFCON_TXFFLU;
	USART_FCCON(BT_UART_USART) = USART_FCCON_CTSEN | USART_FCCON_RTSEN |
		(BT_UART_RTS_TRIGGER << USART_FCCON_RTS_TRIGGER_SHIFT);
	GPIO_PIN(GPIO_BT_RX) = GPIO_IS_ALT0 | GPIO_PS_ALT | GPIO_DIR_IN;
	GPIO_PIN(GPIO_BT_CTS) = GPIO_IS_ALT0 | GPIO_PS_ALT | GPIO_DIR_IN;
	GPIO_PIN(GPIO_BT_RTS) = GPIO_OS_ALT0 | GPIO_PS_ALT | GPIO_DIR_IN;
	// USART1's own TXD pin is LIGHT_PWM3; the BRF6150 listens on IRDA_TX, USART1 TXD as ALT2: fw89 doc/hw/bluetooth.md.
	GPIO_PIN(GPIO_BT_TX) = GPIO_OS_ALT2 | GPIO_PS_ALT | GPIO_DIR_IN;
	USART_CON(BT_UART_USART) = USART_CON_M_ASYNC_8BIT | USART_CON_STP_ONE | USART_CON_REN | USART_CON_FDE |
		USART_CON_CON_R;
	USART_WHBCON(BT_UART_USART) = USART_WHBCON_SETREN;
	bt_uart_baud_rate = BT_UART_BOOT_BAUD_RATE;
}

bool bt_uart_start(void) {
	for (uint32_t i = 0; i < ARRAY_SIZE(BT_UART_PINS); i++)
		bt_uart_saved.pins[i] = GPIO_PIN(BT_UART_PINS[i]);
	bt_uart_saved.clk32_pin = GPIO_PIN(GPIO_CLK32);
	bt_uart_saved.clk32_enable = CGU_CON2 & CGU_CON2_CLK32K_EN;
	bt_uart_saved.outport = pasic_read_outport();

	// The BRF6150 needs its 32 kHz slow clock before the reset pulse, as the stock starts it:
	// fw89 doc/hw/bluetooth.md, stock start-up trace.
	GPIO_PIN(GPIO_CLK32) = GPIO_OS_ALT1 | GPIO_PS_ALT | GPIO_DIR_OUT;
	CGU_CON2 |= CGU_CON2_CLK32K_EN;
	pasic_write_outport(BT_UART_RESET_LOW);
	stopwatch_msleep_wd(BT_UART_RESET_MS);
	bt_uart_configure();
	pasic_write_outport(BT_UART_RESET_HIGH);
	stopwatch_msleep_wd(BT_UART_BOOT_MS);
	stopwatch_t start = stopwatch_get();
	while ((USART_FCSTAT(BT_UART_USART) & USART_FCSTAT_CTS) == 0) {
		if (stopwatch_elapsed_ms(start) >= BT_UART_CTS_TIMEOUT_MS) {
			bt_uart_stop();
			return false;
		}
	}
	return true;
}

void bt_uart_stop(void) {
	pasic_write_outport(BT_UART_RESET_LOW);
	USART_FCCON(BT_UART_USART) = 0;
	USART_CON(BT_UART_USART) = 0;
	USART_CLC(BT_UART_USART) = MOD_CLC_DISR;
	for (uint32_t i = 0; i < ARRAY_SIZE(BT_UART_PINS); i++)
		GPIO_PIN(BT_UART_PINS[i]) = bt_uart_saved.pins[i];
	CGU_CON2 = (CGU_CON2 & ~CGU_CON2_CLK32K_EN) | bt_uart_saved.clk32_enable;
	GPIO_PIN(GPIO_CLK32) = bt_uart_saved.clk32_pin;
	pasic_write_outport(bt_uart_saved.outport);
}

void bt_uart_set_speed(uint32_t baud_rate) {
	while (usart_get_tx_fifo_level(BT_UART_USART) != 0);
	// RIS.TX may come as the last frame starts, so the line is idle only about two frames later:
	// fw89 doc/hw/usart.md facts 5 and 6.
	stopwatch_usleep_wd(BT_UART_DRAIN_FRAMES * BT_UART_FRAME_BITS * 1000000 / bt_uart_baud_rate + 1);
	usart_set_speed(BT_UART_USART, baud_rate);
	bt_uart_baud_rate = baud_rate;
}

uint32_t bt_uart_receive(uint8_t *data, uint32_t size) {
	uint32_t count = 0;
	while (count < size && usart_get_rx_fifo_level(BT_UART_USART) != 0)
		data[count++] = (uint8_t) USART_RXB(BT_UART_USART);
	return count;
}

void bt_uart_send(const void *data, uint32_t size) {
	usart_write(BT_UART_USART, data, size);
}
