import assert from "node:assert/strict";
import { mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { test } from "vitest";
import { prepareFlash, ROOT, STUB, type Recovery } from "./Recovery.ts";
import { image, scenario } from "./fixture.ts";

const bootScreen = join(ROOT, "../patches/patches/EL71v45/10773-BS_SM_Black_EL71sw45_fixed2.vkp");
const start = 0x500000;

test("vkp", () => {
	const work = mkdtempSync(join(tmpdir(), "recovery-"));
	const output = join(work, "patched.bin");
	const expected = readFileSync(image);
	expected.writeUInt32LE(0xeb0063f7, 0x101c); // bl 0xA001A000
	expected.set(readFileSync(STUB), 0x1a000);
	try {
		prepareFlash(image, output);
		assert(readFileSync(output).equals(expected), "The VKP must change only the hook and the loader");
	} finally {
		rmSync(work, { recursive: true });
	}
});

scenario("vkp-conflict", () => {
	const original = readFileSync(bootScreen, "latin1");
	const conflict = original.replace("05C233A: 00 01", "05C233A: 02 01");
	return { card: { files: { "10773.vkp": bootScreen, "conflict.vkp": Buffer.from(conflict, "latin1") } } };
}, async phone => {
	const original = await openPatch(phone, "10773.vkp");
	assert(original.contains("4743") && original.contains("can be applied") && original.softkey("Apply"));
	await phone.press("Back");

	const screen = await openPatch(phone, "conflict.vkp");
	assert(screen.contains("cannot be applied") && screen.contains("A05C233A, line 23."));
	assert(!screen.softkey("Apply") && !screen.softkey("Revert"));
});

scenario("vkp-progress", () => {
	const original = readFileSync(image);
	const lines = [];
	for (let block = 0; block < 16; block++) {
		for (const offset of [0, 8]) {
			const address = 0x1000000 + block * 0x80000 + offset;
			const old = original[address]!;
			lines.push(hex(address, 8) + ": " + hex(old) + " " + hex(old ^ 255));
		}
	}
	return { card: { files: { "sparse.vkp": Buffer.from(lines.join("\n")) } } };
}, async phone => {
	await openPatch(phone, "sparse.vkp");
	await confirm(phone);
	await phone.waitScreen("Apply patch", "/4.0 MB");
	await phone.shot("progress");
	await phone.waitScreen("Apply patch", "MD5 verified.", 120);
});

scenario("vkp-apply-revert", () => ({
	card: { files: { "patches/test.vkp": makePatch(readFileSync(image)).text } },
}), async phone => {
	const original = readFileSync(phone.flash);
	const { writes } = makePatch(original);
	await phone.open("Apply patch (VKP)");
	await phone.waitTitle("/");
	await phone.select("patches/");
	await phone.waitTitle("/patches");
	await phone.press("Back");
	await phone.waitTitle("/");
	await phone.press("Back");
	const summary = await openPatch(phone, "patches/test.vkp");
	assert(summary.contains("can be applied") && summary.softkey("Apply") && summary.contains("8, 48 bytes"));
	await confirm(phone);
	await phone.waitScreen("Apply patch", "MD5 verified.", 120);
	const applied = Buffer.from(original);
	for (const [offset, bytes] of writes)
		bytes.copy(applied, offset);
	for (const [offset, bytes] of writes) {
		const actual = await phone.memory(0xa0000000 + offset, bytes.length);
		assert(actual.equals(applied.subarray(offset, offset + bytes.length)), hex(offset));
	}
	await phone.press("Mark");
	const screen = await openPatch(phone, "patches/test.vkp");
	assert(screen.contains("is applied") && screen.softkey("Revert"));
	await confirm(phone);
	await phone.waitScreen("Revert patch", "MD5 verified.", 120);
	await phone.stop();
	original.writeUInt16BE(0xdead, start + 0x300);
	assert(readFileSync(phone.flash).equals(original), "Revert must preserve only the non-undoable write");
});

scenario("vkp-ffs", () => ({ ffs: { "/test.vkp": makePatch(readFileSync(image)).text } }), async phone => {
	const original = readFileSync(phone.flash);
	const { writes } = makePatch(original);
	await phone.waitTitle("Emergency Recovery");
	await phone.open("Apply patch (VKP)", "Phone memory");
	await phone.waitTitle("/", 60);
	await phone.select("test.vkp");
	const summary = await phone.waitText("The patch", 60);
	assert(summary.contains("can be applied"));
	await confirm(phone);
	await phone.waitScreen("Apply patch", "MD5 verified.", 120);
	const applied = Buffer.from(original);
	for (const [offset, bytes] of writes)
		bytes.copy(applied, offset);
	for (const [offset, bytes] of writes) {
		const actual = await phone.memory(0xa0000000 + offset, bytes.length);
		assert(actual.equals(applied.subarray(offset, offset + bytes.length)), hex(offset));
	}
});

async function openPatch(phone: Recovery, name: string) {
	await phone.waitTitle("Emergency Recovery");
	await phone.open("Apply patch (VKP)");
	await phone.waitTitle("/");
	if (name.startsWith("patches/")) {
		await phone.select("patches/");
		await phone.waitTitle("/patches");
	}
	await phone.select(name.split("/").pop()!);
	return phone.waitText("The patch", 60);
}

async function confirm(phone: Recovery) {
	await phone.press("Start");
	await phone.waitText("Do not remove the battery");
	await phone.press("Start");
}

function hex(value: number, digits = 2) {
	return value.toString(16).padStart(digits, "0");
}

function makePatch(original: Buffer) {
	let erased = 0x600000;
	const blank = Buffer.alloc(16, 255);
	while (erased < 0x2000000 && !original.subarray(erased, erased + blank.length).equals(blank))
		erased += 0x1000;
	assert(erased < 0x2000000);
	const writes = new Map<number, Buffer>();
	const lines: string[] = [];
	function record(offset: number, data: string, value = data, base = 0, old?: string) {
		const bytes = Buffer.from(data, "hex");
		const before = old ?? original.toString("hex", offset, offset + bytes.length);
		lines.push(hex(offset - base, 8) + ": " + before + " " + value);
		writes.set(offset, bytes);
	}
	record(start, "11223344");
	record(start + 0x10, "a0a1a2a3a4a5a6a7");
	record(start + 0x14, "55667788", "55667788", 0, "a4a5a6a7");
	record(0x51fffc, "c0c1c2c3c4c5c6c7");
	record(start + 0x100, "5445535453545231", '"TESTSTR1"');
	lines.push("+00500000");
	record(start + 0x200, "785634122c01", "0x12345678,0i00300", start);
	lines.push("+0", "#pragma disable undo");
	record(start + 0x300, "dead");
	lines.push("#pragma enable undo", "#pragma enable old_equal_ff", hex(erased, 8) + ": 0102030405060708",
		"#pragma disable old_equal_ff", "");
	writes.set(erased, Buffer.from("0102030405060708", "hex"));
	return { text: Buffer.from(lines.join("\r\n")), writes };
}
