#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#define SYSTEM_STACK_SIZE	0x10000

extern uint8_t end[];
extern uint8_t _stack_sys[];

void *_sbrk(ptrdiff_t increment) {
	static uint8_t *heap_end = end;
	uintptr_t limit = (uintptr_t) _stack_sys - SYSTEM_STACK_SIZE;
	if (increment > (ptrdiff_t) (limit - (uintptr_t) heap_end)) {
		errno = ENOMEM;
		return (void *) -1;
	}
	uint8_t *previous = heap_end;
	heap_end += increment;
	return previous;
}
