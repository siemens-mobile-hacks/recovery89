import assert from "node:assert/strict";
import { setTimeout as delay } from "node:timers/promises";
import { readFileSync } from "node:fs";
import { FFS_RECOVERY, RECOVERY, type Recovery } from "./Recovery.ts";
import { scenario } from "./fixture.ts";

const SDRAM = 0xa8000000;
const EXTRAM = 0xb0000000;
const LARGE_SIZE = 9 << 20;
const BRANCH_TO_SELF = 0xeafffffe;
const ELF_TYPE_EXEC = 2;
const ELF_TYPE_DYN = 3;
const HEADERS_SIZE = 84;
const IMAGE_SIZE = 1 << 20;
const BOOT_INI = "; Recovery89 multiboot\r\ntimeout = 2\r\ndefault = Loop on card\r\n"
	+ "[Missing]\r\nelf = /tools/missing.elf\r\n[Loop on card]\r\nelf = /tools/loop.elf\r\n";
const FFS_BOOT_INI = "[Loop on FFS]\nelf = System\\boot\\loop.elf\n";

scenario("run-elf-card", () => ({ card: { files: { "tools/loop.elf": loopElf() } } }), async phone => {
	await phone.open("Run ELF");
	await phone.waitScreen("/", "tools/");
	await phone.select("tools/");
	await phone.waitTitle("/tools");
	await phone.select("loop.elf");
	await waitForLoop(phone);
});

scenario("run-elf-ffs", () => ({
	card: false,
	ffs: { [FFS_RECOVERY]: readFileSync(RECOVERY), "/loop.elf": loopElf() },
}), async phone => {
	await phone.select("Run ELF");
	await phone.waitScreen("/", "loop.elf", 60);
	await phone.select("loop.elf");
	await waitForLoop(phone);
});

scenario("run-elf-large", () => ({
	card: { sizeMiB: 64, files: { "large.elf": makeElf(ELF_TYPE_EXEC, SDRAM, largeData()) } },
}), async phone => {
	await phone.open("Run ELF");
	await phone.waitScreen("/", "large.elf");
	await phone.select("large.elf");
	await waitForLoop(phone);
	const expected = largeData();
	expected.writeUInt32LE(BRANCH_TO_SELF, 0);
	for (const offset of [0, 0x100000, 0x7ffff0, 0x800000, LARGE_SIZE - 16]) {
		const actual = await phone.memory(SDRAM + offset, 16);
		assert(actual.equals(expected.subarray(offset, offset + 16)), offset.toString(16));
	}
});

scenario("run-elf-extram", () => ({
	card: { files: { "extram.elf": makeElf(ELF_TYPE_EXEC, EXTRAM, Buffer.alloc(4)) } },
}), async phone => {
	await phone.open("Run ELF");
	await phone.waitScreen("/", "extram.elf");
	await phone.select("extram.elf");
	await waitForLoop(phone, EXTRAM);
	const addrsel = (await phone.memory(0xf0000088, 4)).readUInt32LE();
	assert.equal((addrsel & 0xfffff000) >>> 0, EXTRAM);
});

scenario("run-elf-too-large", () => ({
	card: { files: { "huge.elf": makeElf(ELF_TYPE_EXEC, SDRAM, Buffer.alloc(4), 16 << 20) } },
}), async phone => {
	await phone.open("Run ELF");
	await phone.waitScreen("/", "huge.elf");
	await phone.select("huge.elf");
	await phone.waitText("does not fit", 40);
});

scenario("run-img", () => ({ card: { files: { "fw.img": bspImage() } } }), async phone => {
	await phone.open("Run ELF");
	await phone.waitScreen("/", "fw.img");
	await phone.select("fw.img");
	await waitForLoop(phone, EXTRAM);
	const image = bspImage();
	const tail = await phone.memory(EXTRAM + image.length - 16, 16);
	assert(tail.equals(image.subarray(image.length - 16)));
});

scenario("boot-ini-card", () => ({
	card: { files: { "boot/boot.ini": Buffer.from(BOOT_INI), "tools/loop.elf": loopElf() } },
}), async phone => {
	const menu = await phone.screen();
	assert(menu.contains("Missing") && menu.selected("Loop on card", false) && menu.contains("Emergency Recovery"));
	await waitForLoop(phone);
});

scenario("boot-ini-ffs", () => ({
	ffs: { "/System/boot/boot.ini": Buffer.from(FFS_BOOT_INI), "/System/boot/loop.elf": loopElf() },
}), async phone => {
	await phone.press("Down");
	await delay(6000);
	await phone.waitTitle("Boot menu");
	await phone.press("Back");
	await phone.waitTitle("Emergency Recovery");
	await phone.select("Loop on FFS");
	await waitForLoop(phone);
});

function bspImage() {
	const image = Buffer.alloc(IMAGE_SIZE);
	for (let offset = 0; offset < image.length; offset += 4)
		image.writeUInt32LE((offset ^ 0xa5a5a5a5) >>> 0, offset);
	image.writeUInt32LE(BRANCH_TO_SELF, 0);
	const header = Buffer.alloc(32);
	header.write("PMB8876", 0);
	header.writeUInt32LE(EXTRAM, 8);
	header.write("siemens-el71", 12);
	header.copy(image, 4);
	return image;
}

function loopElf() {
	return makeElf(ELF_TYPE_DYN, 0, Buffer.alloc(4));
}

function makeElf(type: number, address: number, data: Buffer, memorySize = data.length) {
	const elf = Buffer.alloc(HEADERS_SIZE + data.length);
	Buffer.from([0x7f, 0x45, 0x4c, 0x46, 1, 1, 1]).copy(elf);
	elf.writeUInt16LE(type, 16);
	elf.writeUInt16LE(40, 18);
	elf.writeUInt32LE(1, 20);
	elf.writeUInt32LE(address, 24);
	elf.writeUInt32LE(52, 28);
	elf.writeUInt16LE(52, 40);
	elf.writeUInt16LE(32, 42);
	elf.writeUInt16LE(1, 44);
	elf.writeUInt32LE(1, 52);
	elf.writeUInt32LE(HEADERS_SIZE, 56);
	elf.writeUInt32LE(address, 60);
	elf.writeUInt32LE(address, 64);
	elf.writeUInt32LE(data.length, 68);
	elf.writeUInt32LE(memorySize, 72);
	elf.writeUInt32LE(5, 76);
	elf.writeUInt32LE(4, 80);
	data.copy(elf, HEADERS_SIZE);
	elf.writeUInt32LE(BRANCH_TO_SELF, HEADERS_SIZE);
	return elf;
}

function largeData() {
	const data = Buffer.alloc(LARGE_SIZE);
	for (let offset = 0; offset < data.length; offset += 4)
		data.writeUInt32LE(offset ^ 0x5a5a5a5a, offset);
	return data;
}

async function waitForLoop(phone: Recovery, address = SDRAM) {
	for (let i = 0; i < 200; i++) {
		const registers = await phone.command("info registers");
		if (Number.parseInt(/R15=([0-9a-f]{8})/i.exec(registers)![1]!, 16) == address)
			return;
		await delay(100);
	}
	assert.fail("The ELF did not start at its load address");
}
