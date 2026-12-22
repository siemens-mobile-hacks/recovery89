#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include "sdram.h"

#define HEAP_SDRAM_BASE	0xA8000000

extern uint8_t _heap_start[];

void *_sbrk(ptrdiff_t increment) {
	static uint8_t *heap_end;
	if (!heap_end)
		heap_end = _heap_start;
	uintptr_t limit = HEAP_SDRAM_BASE + sdram_get_size();
	if (increment > (ptrdiff_t) (limit - (uintptr_t) heap_end)) {
		errno = ENOMEM;
		return (void *) -1;
	}
	uint8_t *previous = heap_end;
	heap_end += increment;
	return previous;
}
