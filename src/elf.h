#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct elf_reader_t elf_reader_t;
typedef struct elf_span_t elf_span_t;

struct elf_reader_t {
	bool (*read)(void *context, uint32_t offset, void *buffer, uint32_t size);
	void *context;
};

struct elf_span_t {
	uint32_t start;
	uint32_t end;
	bool is_relocatable;
};

bool elf_get_span(const elf_reader_t *reader, elf_span_t *span);
bool elf_load(const elf_reader_t *reader, uint32_t base, uint32_t limit, uint32_t *entry);
