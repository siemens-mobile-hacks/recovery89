#include <string.h>

#include "test.h"
#include "bsp-image.h"

#define IMAGE_SIZE	256

static uint8_t image[IMAGE_SIZE];
static uint8_t loaded[IMAGE_SIZE];

static bool read_image(__attribute__((unused)) void *_context, uint32_t offset, void *data, uint32_t size) {
	if (offset > sizeof(image) || size > sizeof(image) - offset)
		return false;
	memcpy(data, &image[offset], size);
	return true;
}

static void make_image(uint32_t header_offset, const char *cpu, uint8_t platform, uint32_t load_address) {
	memset(image, 0xFF, sizeof(image));
	struct bsp_image_header header = { .platform = platform, .load_address = load_address };
	memcpy(header.cpu, cpu, sizeof(header.cpu));
	strcpy(header.board, "siemens-el71");
	memcpy(&image[header_offset], &header, sizeof(header));
}

void run_tests(void) {
	const elf_reader_t reader = { .read = read_image };
	struct bsp_image_header header;

	make_image(4, "PMB8876", BSP_IMAGE_PLATFORM_SIEMENS, 0xB0000000);
	test_check("a plain image has its header after the first instruction",
		bsp_image_read_header(&reader, sizeof(image), &header) && header.load_address == 0xB0000000 &&
		!strcmp(header.board, "siemens-el71"));

	make_image(64, "PMB8876", BSP_IMAGE_PLATFORM_SIEMENS, 0xA8000000);
	memcpy(&image[0x3C], "CJKT", 4);
	test_check("a CJKT image has its header at 64",
		bsp_image_read_header(&reader, sizeof(image), &header) && header.load_address == 0xA8000000);

	make_image(96, "PMB8876", BSP_IMAGE_PLATFORM_SIEMENS, 0xA8000000);
	memcpy(&image[0x28], "SIEMENS_BOOTCODE", 16);
	test_check("a Siemens bootcode image has its header at 96",
		bsp_image_read_header(&reader, sizeof(image), &header) && header.load_address == 0xA8000000);

	make_image(4, "PMB8875", BSP_IMAGE_PLATFORM_SIEMENS, 0xB0000000);
	test_check("an image for another CPU is refused", !bsp_image_read_header(&reader, sizeof(image), &header));
	make_image(4, "PMB8876", BSP_IMAGE_PLATFORM_APOXI, 0xB0000000);
	test_check("an APOXI image is refused", !bsp_image_read_header(&reader, sizeof(image), &header));
	make_image(4, "PMB8876", BSP_IMAGE_PLATFORM_SIEMENS, 0xFFFFFF80);
	test_check("an image that wraps around the address space is refused",
		!bsp_image_read_header(&reader, sizeof(image), &header));

	uint32_t base = (uint32_t) loaded;
	uint32_t entry = 0;
	make_image(4, "PMB8876", BSP_IMAGE_PLATFORM_SIEMENS, base);
	image[IMAGE_SIZE - 1] = 0x5A;
	test_check("the whole image is loaded at its address and entered there",
		bsp_image_load(&reader, sizeof(image), base, base + sizeof(loaded), &entry) && entry == base &&
		!memcmp(loaded, image, sizeof(image)));
	test_check("an image that ends past the limit is refused",
		!bsp_image_load(&reader, sizeof(image), base, base + sizeof(loaded) - 1, &entry));
}
