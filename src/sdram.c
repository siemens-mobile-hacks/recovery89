#include "sdram.h"

#include <pmb887x.h>

#define SDRAM_CS							1
#define SDRAM_CONTROLLER					0
#define SDRAM_ADDRSEL_MASK0_WINDOW_BITS		27
#define SDRAM_FIRST_ADDRESS_BIT				2
#define SDRAM_WINDOW_BITS					26
#define SDRAM_AWIDTH_COUNT					4
#define SDRAM_BANK_BITS						2
#define SDRAM_BANKM_BASE_BIT				19
#define SDRAM_MIN_ADDRESS_BITS				(SDRAM_BANKM_BASE_BIT + SDRAM_BANK_BITS + 1)
#define SDRAM_TAG							0x5DA7C0DEU

static const uint32_t SDRAM_GEOMETRY = EBU_SDRMCON_AWIDTH | EBU_SDRMCON_PAGEM | EBU_SDRMCON_BANKM;

static uint32_t sdram_get_addrsel(uint32_t base, uint32_t address_bits) {
	uint32_t mask = SDRAM_ADDRSEL_MASK0_WINDOW_BITS - address_bits;
	return base | (mask << EBU_ADDRSEL_MASK_SHIFT) | EBU_ADDRSEL_REGENAB;
}

static uint32_t sdram_measure_address_bits(volatile uint32_t *sdram) {
	sdram[0] = SDRAM_TAG;
	for (uint32_t address_bits = SDRAM_FIRST_ADDRESS_BIT; address_bits < SDRAM_WINDOW_BITS; address_bits++) {
		sdram[BIT(address_bits) / 4] = SDRAM_TAG ^ BIT(address_bits);
		if (sdram[0] != SDRAM_TAG)
			return address_bits;
		for (uint32_t bit = SDRAM_FIRST_ADDRESS_BIT; bit <= address_bits; bit++) {
			if (sdram[BIT(bit) / 4] != (SDRAM_TAG ^ BIT(bit)))
				return address_bits;
		}
	}
	return SDRAM_WINDOW_BITS;
}

/*
 * TC11IB User's Manual, EBU: with a 16-bit port AWIDTH n makes Address(n + 7:0) the column, and PAGEM n
 * compares the page tag from bit n + 8, so the page tag starts right above the column for PAGEM = AWIDTH.
 * BANKM n compares the bank tag from bit 19 + n; the two bank address bits of a four-bank SDRAM are the
 * highest address bits.
 */
uint32_t sdram_configure(uint32_t base) {
	uint32_t addrsel = EBU_ADDRSEL(SDRAM_CS);
	uint32_t sdrmcon = EBU_SDRMCON(SDRAM_CONTROLLER);
	uint32_t timings = sdrmcon & ~SDRAM_GEOMETRY;

	uint32_t address_bits = 0;
	uint32_t awidth = 0;
	EBU_ADDRSEL(SDRAM_CS) = sdram_get_addrsel(base, SDRAM_WINDOW_BITS);
	for (uint32_t candidate = 0; candidate < SDRAM_AWIDTH_COUNT; candidate++) {
		EBU_SDRMCON(SDRAM_CONTROLLER) = timings | (candidate << EBU_SDRMCON_AWIDTH_SHIFT);
		uint32_t candidate_bits = sdram_measure_address_bits((volatile uint32_t *) base);
		if (candidate_bits > address_bits) {
			address_bits = candidate_bits;
			awidth = candidate;
		}
	}

	if (address_bits < SDRAM_MIN_ADDRESS_BITS) {
		EBU_SDRMCON(SDRAM_CONTROLLER) = sdrmcon;
		EBU_ADDRSEL(SDRAM_CS) = addrsel;
		return 0;
	}

	uint32_t bankm = address_bits - SDRAM_BANK_BITS - SDRAM_BANKM_BASE_BIT;
	EBU_SDRMCON(SDRAM_CONTROLLER) = (
		timings |
		(awidth << EBU_SDRMCON_AWIDTH_SHIFT) |
		(awidth << EBU_SDRMCON_PAGEM_SHIFT) |
		(bankm << EBU_SDRMCON_BANKM_SHIFT)
	);
	EBU_ADDRSEL(SDRAM_CS) = sdram_get_addrsel(base, address_bits);
	return BIT(address_bits);
}

uint32_t sdram_get_size(void) {
	uint32_t mask = (EBU_ADDRSEL(SDRAM_CS) & EBU_ADDRSEL_MASK) >> EBU_ADDRSEL_MASK_SHIFT;
	return BIT(SDRAM_ADDRSEL_MASK0_WINDOW_BITS - mask);
}
