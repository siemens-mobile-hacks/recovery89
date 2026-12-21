import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { join } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { crc32 } from "node:zlib";
import { scenario, test } from "./fixture.ts";
import { BluetoothPeer } from "./bluetooth.ts";
import { RECOVERY, ROOT, type Recovery } from "./Recovery.ts";

const BASE = 0xA0000000;
const RECOVERY_BASE = 0xA8100000;

type Link = {
	send(data: Buffer | string): Promise<unknown> | void;
	receive(size: number): Promise<Buffer>;
};

type Session = {
	infoRequest: number;
	speedCode: number;
	afterLoader?: () => Promise<void>;
	afterSpeed?: () => Promise<void>;
	checkStatus?: (offset: number) => Promise<void>;
};

test("boots via BSL and reads, checks and programs NOR via Chaos", async ({ phone }) => {
	const flash = readFileSync(phone.flash);
	await phone.select("Start V-Klay via USB");
	await phone.usb("V-Klay", async device => {
		const link = {
			send: (data: Buffer | string) => device.transfer(4, Buffer.from(data), 60000),
			receive: (size: number) => device.transfer(0x83, size, 60000),
		};
		await device.control(0x21, 0x22, 1, 0, Buffer.alloc(0));
		await session(phone, flash, link, {
			infoRequest: 192,
			speedCode: 5,
			afterLoader: async () => {
				await device.control(0x21, 0x22, 0, 0, Buffer.alloc(0));
				await delay(50);
			},
			checkStatus: async offset => {
				const status = await device.control(0xC0, 1, 0, 0, 20);
				assert.deepEqual([0, 4, 8, 12].map(i => status.readUInt32LE(i)), [82, BASE + offset, 1024, 1024]);
			},
		});
	});
	await phone.stop();
	assert(readFileSync(phone.flash).equals(flash), "Chaos writes differ from NOR");
});

scenario("serial", () => ({ serial: true }), async phone => {
	const flash = readFileSync(phone.flash);
	await phone.select("Start V-Klay via serial");
	await phone.waitTitle("Start V-Klay via serial");
	await phone.waitText("Port  115200 bps");
	const port = await phone.serial();
	try {
		const link = {
			send: (data: Buffer | string) => port.send(data),
			receive: (size: number) => port.receive(size, 60000),
		};
		await session(phone, flash, link, {
			infoRequest: 128,
			speedCode: 9,
			afterLoader: async () => {
				await link.send("Q");
				await phone.waitText("Waiting for BSL (AT)");
			},
			afterSpeed: () => phone.waitText("Port  3250000 bps").then(() => {}),
		});
		await phone.waitText("Port  115200 bps");
	} finally {
		port.close();
	}
	await phone.press("Back");
	await phone.waitTitle("Emergency Recovery");
	await phone.stop();
	assert(readFileSync(phone.flash).equals(flash), "Chaos writes differ from NOR");
}, true);

scenario("bluetooth", () => ({ bluetooth: true }), async phone => {
	const flash = readFileSync(phone.flash);
	await phone.select("Start V-Klay via Bluetooth");
	await phone.wait("Bluetooth title", screen => screen.title("Start V-Klay via Blue", true));
	await phone.waitText("Waiting for connection");
	await phone.waitText(`Name  ${phone.model} Recovery`);
	const pin = (await phone.memory(RECOVERY_BASE + symbol("bt_hci_pin"), 4)).toString();
	await phone.waitText("PIN  " + pin);
	await phone.shot("bluetooth-waiting");
	const peer = await BluetoothPeer.connect(phone.bluetoothAir());
	try {
		const address = await peer.find(`${phone.model} Recovery`);
		await peer.pair(address, pin);
		await peer.connectSerial(await peer.findSerialChannel());
		const link = {
			send: (data: Buffer | string) => peer.send(data),
			receive: (size: number) => peer.receive(size),
		};
		await session(phone, flash, link, {
			infoRequest: 128,
			speedCode: 9,
			afterLoader: async () => {
				await link.send("Q");
				await phone.waitText("Waiting for BSL (AT)");
			},
		});
	} finally {
		peer.close();
	}
	await phone.press("Back");
	await phone.waitTitle("Emergency Recovery");
	await phone.stop();
	assert(readFileSync(phone.flash).equals(flash), "Chaos writes differ from NOR");
}, true);

function symbol(name: string) {
	const symbols = execFileSync("nm", [RECOVERY], { encoding: "utf8" }).split("\n");
	const line = symbols.find(entry => entry.endsWith(" " + name));
	assert(line, "No symbol " + name);
	return parseInt(line.split(" ")[0]!, 16);
}

async function session(phone: Recovery, flash: Buffer, link: Link, options: Session) {
	const expect = async (hex: string) => {
		assert.equal((await link.receive(hex.length / 2)).toString("hex"), hex);
	};

	await link.send("A");
	await delay(30);
	await link.send("T");
	await expect("c0");
	await link.send("0\x03\x00ATQ\x00");
	await expect("1c");
	const loader = frame(Buffer.from(Array.from({ length: 2760 }, (_, i) => i)));
	await link.send(loader.subarray(0, 2));
	await link.send(loader.subarray(2, -1));
	await link.send(loader.subarray(-1));
	await expect("c1a5");
	await phone.waitText("Waiting for Chaos");
	await phone.shot("BSL");
	await link.send("A");
	await expect("52");

	await options.afterLoader?.();
	const profile = readFileSync(join(ROOT, "tools/Recovery-64MiB.vkd"), "utf8");
	const steps = profile.split(/^\[Boot\d+\]/m).slice(1);
	assert.equal(steps.length, 4);
	for (const [i, step] of steps.entries()) {
		const data = /^Data=(\S+)/m.exec(step)![1]!;
		const bytes = data.startsWith("0s") ? Buffer.from(data.slice(2)) : Buffer.from(data, "hex");
		await link.send(i == 2 ? frame(bytes) : bytes);
		const answer = /^Answer=(\S+)/m.exec(step);
		if (answer)
			await expect(answer[1]!.toLowerCase());
	}
	await link.send(Buffer.from([0x48, options.speedCode]));
	await expect("68");
	await delay(50);
	await link.send("A");
	await expect("48");
	await options.afterSpeed?.();
	await link.send("I");
	const info = await link.receive(options.infoRequest);
	assert.equal(info.length, 128);
	assert.equal(info.toString("utf8", 0, 16).replace(/\0+$/, ""), phone.model);
	assert.equal(info.readUInt32LE(64), BASE);
	let total = 0;
	for (let i = 0; i < info.readUInt8(87); i++)
		total += (info.readUInt16LE(88 + 4 * i) + 1) * info.readUInt16LE(90 + 4 * i) * 256;
	assert.equal(total, flash.length);

	async function read(offset: number, size: number) {
		await link.send(range("R", offset, size));
		const expected = flash.subarray(offset, offset + size);
		const reply = await link.receive(size + 4);
		assert(reply.subarray(0, size).equals(expected), `Chaos read at ${offset}`);
		assert.deepEqual(reply.subarray(size), Buffer.from([79, 75, xor(expected), 0]));
	}

	const offset = 0x1040000 - 512;
	await read(offset, 1024);
	await phone.waitText("Reading");
	await phone.spinner("progress");
	await options.checkStatus?.(offset);
	await link.send(range("T", offset, 1024));
	await expect(flash.subarray(offset, offset + 1024).every(byte => byte == 255) ? "ff" : "00");
	await link.send(range("C", 0, flash.length));
	await phone.waitText("Calculating CRC");
	await phone.spinner("crc-active");
	assert.equal((await link.receive(4)).readUInt32LE(), (~crc32(flash)) >>> 0);
	await phone.waitText(`${flash.length} / ${flash.length}`);
	await phone.waitText("Address  A0000000");
	await phone.waitText("Speed");
	await phone.shot("crc-done");

	const address = 0x1040000;
	const payload = Buffer.alloc(0x40000);
	for (let i = 0; i < payload.length; i++)
		payload[i] = i ^ (i >> 8) ^ (i >> 16);
	payload.write("Test");
	const checksum = xor(payload.subarray(0, 4));
	await link.send(Buffer.concat([range("F", address, 4), payload.subarray(0, 4), Buffer.from([checksum ^ 1])]));
	await expect("bbbb");
	await link.send(Buffer.concat([range("F", address - 2, 4), payload.subarray(0, 4), Buffer.from([checksum])]));
	await expect("ffff");
	await read(offset, 1024);
	await link.send(Buffer.concat([range("F", address, payload.length), payload, Buffer.from([xor(payload)])]));
	await expect("0101");
	let sum = 0;
	for (let i = 0; i < payload.length; i += 2)
		sum += payload.readUInt16LE(i);
	const result = Buffer.from("0202030300004f4b", "hex");
	result.writeUInt16LE(sum & 0xFFFF, 4);
	assert.deepEqual(await link.receive(8), result);
	payload.copy(flash, address);
	await read(address - 512, payload.length + 1024);
	await link.send("Q");
}

function range(command: "C" | "T" | "R" | "F", offset: number, size: number) {
	const header = Buffer.alloc(9);
	header.write(command);
	header.writeUInt32BE(BASE + offset, 1);
	header.writeUInt32BE(size, 5);
	return header;
}

function frame(loader: Buffer) {
	const data = Buffer.alloc(loader.length + 3);
	data.writeUInt16LE(loader.length);
	loader.copy(data, 2);
	data.writeUInt8(xor(loader), loader.length + 2);
	return data;
}

function xor(data: Buffer) {
	return data.reduce((checksum, byte) => checksum ^ byte, 0);
}
