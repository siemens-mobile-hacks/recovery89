#include "bsp-image.h"

#include <pmb887x.h>
#include <string.h>

#define BSP_IMAGE_PROBE_SIZE				128
#define BSP_IMAGE_CJKT_OFFSET				0x3C
#define BSP_IMAGE_CJKT_HEADER_OFFSET		64
#define BSP_IMAGE_BOOTCODE_OFFSET			0x28
#define BSP_IMAGE_BOOTCODE_HEADER_OFFSET	96
#define BSP_IMAGE_HEADER_OFFSET				4
#define BSP_IMAGE_SERVE_STEP				0x10000

static const char BSP_IMAGE_CPU[BSP_IMAGE_CPU_SIZE] = "PMB8876";
static const char BSP_IMAGE_CJKT[4] = "CJKT";
static const char BSP_IMAGE_BOOTCODE[16] = "SIEMENS_BOOTCODE";

static uint32_t bsp_image_get_header_offset(const uint8_t *probe) {
	if (memcmp(&probe[BSP_IMAGE_CJKT_OFFSET], BSP_IMAGE_CJKT, sizeof(BSP_IMAGE_CJKT)) == 0)
		return BSP_IMAGE_CJKT_HEADER_OFFSET;
	if (memcmp(&probe[BSP_IMAGE_BOOTCODE_OFFSET], BSP_IMAGE_BOOTCODE, sizeof(BSP_IMAGE_BOOTCODE)) == 0)
		return BSP_IMAGE_BOOTCODE_HEADER_OFFSET;
	return BSP_IMAGE_HEADER_OFFSET;
}

bool bsp_image_read_header(const elf_reader_t *reader, uint32_t size, struct bsp_image_header *header) {
	uint8_t probe[BSP_IMAGE_PROBE_SIZE] = { 0 };
	if (!reader->read(reader->context, 0, probe, MIN(size, sizeof(probe))))
		return false;

	uint32_t offset = bsp_image_get_header_offset(probe);
	if (size < offset + sizeof(*header))
		return false;
	memcpy(header, &probe[offset], sizeof(*header));
	if (memcmp(header->cpu, BSP_IMAGE_CPU, sizeof(header->cpu)) != 0)
		return false;
	if (header->platform != BSP_IMAGE_PLATFORM_SIEMENS)
		return false;
	return header->load_address <= UINT32_MAX - size;
}

bool bsp_image_load(const elf_reader_t *reader, uint32_t size, uint32_t base, uint32_t limit, uint32_t *entry) {
	struct bsp_image_header header;
	if (!bsp_image_read_header(reader, size, &header))
		return false;
	uint32_t start = header.load_address;
	if (start < base || start > limit || size > limit - start)
		return false;

	uint8_t *destination = (uint8_t *) start;
	for (uint32_t offset = 0; offset < size; offset += BSP_IMAGE_SERVE_STEP) {
		if (!reader->read(reader->context, offset, destination + offset, MIN(size - offset, BSP_IMAGE_SERVE_STEP)))
			return false;
		wdt_serve();
	}
	*entry = start;
	return true;
}
