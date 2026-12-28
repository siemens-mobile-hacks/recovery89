import assert from "node:assert/strict";
import { execFileSync, spawn, type ChildProcess } from "node:child_process";
import { once } from "node:events";
import { closeSync, mkdirSync, mkdtempSync, openSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { createConnection, createServer, type Socket } from "node:net";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { vkpParse } from "@sie-js/vkp";
import { inject } from "vitest";
import type { UsbIpClient } from "pmb887x-bsp-host/src/UsbIpClient.ts";
import { Screen } from "./Screen.ts";
import { BACKLIGHT_ALWAYS_ON, createCard, type Card } from "./card.ts";
import { BluetoothAir } from "./bluetooth.ts";
import { SerialPort } from "./serial.ts";
import { writeFfsFiles, type FfsFiles } from "./ffs.ts";

declare module "vitest" {
	interface ProvidedContext {
		emuDir?: string;
	}
}

export const ROOT = resolve(import.meta.dirname, "../..");
export const STUB = join(ROOT, "build/emergency-stub.bin");
export const RECOVERY = join(ROOT, "build/recovery.elf");
export const FFS_RECOVERY = "/System/boot/recovery.elf";
export const FFS_BOOT_INI = "/System/boot/boot.ini";
const repo = inject("emuDir") ?? resolve(ROOT, "../pmb887x-emu");
const keys = { Start: "f1", OK: "f1", Back: "f2", Mark: "kp_enter", Up: "up", Down: "down", Discard: "f1", Cancel: "f2",
	"0": "0", "1": "1", "2": "2", "3": "3", "4": "4", "5": "5", "6": "6", "7": "7", "8": "8", "9": "9" };
const hexKeys = ["0", "1", "2ABC", "3DEF", "4", "5", "6", "7", "8", "9"];
export type Key = keyof typeof keys;
type Mode = "Fullflash" | "SD & FFS" | "V-Klay";
type Drive = "Memory card" | "Phone memory";
export type Boot = {
	card?: Card | false;
	ffs?: FfsFiles;
	online?: boolean;
	noFirmware?: boolean;
	args?: string[];
	usb?: boolean;
	serial?: boolean;
	bluetooth?: boolean;
};

export function prepareFlash(image: string, output: string, boot: Boot = {}) {
	const flash = readFileSync(image);
	assert.equal(flash.toString("latin1", 0x3c, 0x40), "CJKT", "Missing bootcore header");
	assert.equal(flash.toString("hex", 0x1200, 0x1204), "00034c53", "Expected a BC85 bootcore");

	const imei = flash.toString("latin1", 0x3e410, 0x3e410 + 15);
	assert.match(imei, /^\d{15}$/, "Expected a 15-digit IMEI in the BC85 bootcore");

	const patch = vkpParse(readFileSync(join(ROOT, "build/emergency_menu_x85bc.vkp"), "utf8"));
	assert(patch.valid && patch.writes.length, patch.errors.join("\n") || "Empty recovery patch");
	for (const write of patch.writes) {
		const current = flash.subarray(write.addr, write.addr + write.size);
		assert(!write.old || current.equals(write.old) || current.equals(write.new),
			"Recovery patch conflict at 0x" + write.addr.toString(16));
		current.set(write.new);
	}
	if (boot.noFirmware)
		flash.fill(0xff, 0x8003c, 0x80040);
	writeFileSync(output, flash);
	return imei;
}

async function usbAddress() {
	const server = createServer().listen(0, "127.0.0.1");
	await once(server, "listening");
	const address = server.address();
	assert(address && typeof address == "object");
	server.close();
	await once(server, "close");
	return "127.0.0.1:" + address.port;
}

export class Recovery {
	readonly work = mkdtempSync(join(tmpdir(), "recovery-"));
	readonly flash: string;
	readonly card = join(this.work, "card.img");
	readonly model: string;
	imei = "";
	readonly #shots: string;
	readonly #log = join(this.work, "qemu.log");
	readonly #serial = join(this.work, "usart0.sock");
	#air: BluetoothAir | undefined;
	#process: ChildProcess | undefined;
	#monitor?: Socket;
	#output?: AsyncIterator<Buffer>;
	#address = "";
	#index = 0;

	private constructor(model: string, scenario: string) {
		this.model = model;
		this.flash = join(this.work, model + ".bin");
		this.#shots = join(ROOT, "build/usb-shots", model, scenario);
	}

	static async run(
		model: string,
		scenario: string,
		image: string,
		test: (phone: Recovery) => Promise<void>,
		boot: Boot
	) {
		const phone = new Recovery(model, scenario);
		try {
			await phone.#start(image, boot);
			await test(phone);
		} catch (error) {
			await phone.saveFailure();
			throw error;
		} finally {
			try {
				await phone.stop();
			} finally {
				rmSync(phone.work, { recursive: true, force: true });
			}
		}
	}

	async #start(image: string, boot: Boot) {
		const hasCardSlot = this.model != "S68";
		const card = hasCardSlot ? boot.card : false;
		const ffs = hasCardSlot ? boot.ffs ?? {} : {
			[FFS_RECOVERY]: readFileSync(RECOVERY), [FFS_BOOT_INI]: Buffer.from(BACKLIGHT_ALWAYS_ON), ...boot.ffs,
		};
		this.imei = prepareFlash(image, this.flash, boot);
		if (Object.keys(ffs).length)
			writeFfsFiles(this.flash, this.work, ffs);
		const socket = join(this.work, "monitor.sock");
		const args = ["--device", "siemens-" + this.model.toLowerCase(), "--fullflash", this.flash, "--headless",
			"--startup", boot.online ? "ONLINE" : "EMERGENCY", "--qemu-monitor", "unix:" + socket + ",server,nowait"];
		if (card !== false) {
			createCard(this.card, card ?? {});
			args.push("--sdcard", this.card);
		}
		if (boot.usb) {
			this.#address = await usbAddress();
			args.push("--accessory", "usb-cable", "--usb-ip", this.#address, "--no-usb-auto-attach", "--gsm-off");
		}
		if (boot.serial)
			args.push("--serial", "unix:" + this.#serial + ",server=on,wait=off");
		if (boot.bluetooth) {
			this.#air = await BluetoothAir.start(join(this.work, "bluetooth"));
			args.push("--bt-socket", this.#air.socket);
		}
		args.push("--rw", ...(boot.args ?? []));
		const log = openSync(this.#log, "w");
		const started = Date.now();
		try {
			this.#process = spawn(join(repo, "build/pmb887x-emu"), args, { stdio: ["ignore", log, log], cwd: repo });
			await once(this.#process, "spawn");
		} finally {
			closeSync(log);
		}
		while (Date.now() - started < 30000) {
			if (this.#process.exitCode != null || this.#process.signalCode)
				throw new Error("QEMU exited during startup\n" + this.log());
			const monitor = createConnection(socket);
			try {
				await once(monitor, "connect");
				this.#monitor = monitor;
				break;
			} catch (error) {
				monitor.destroy();
				if (!["ENOENT", "ECONNREFUSED"].includes((error as NodeJS.ErrnoException).code ?? ""))
					throw error;
				await delay(150);
			}
		}
		assert(this.#monitor, "QEMU monitor unavailable");
		this.#monitor.setTimeout(30000, () => this.#monitor?.destroy(new Error("QEMU monitor timeout")));
		this.#output = this.#monitor[Symbol.asyncIterator]();
		await this.#prompt();
		const hasRecovery = (card !== false && !card?.recovery) || FFS_RECOVERY in ffs;
		if (hasRecovery && !boot.online) {
			const menu = await this.wait("menu",
				screen => screen.title("Emergency Recovery") || screen.title("Boot menu", true), 40);
			if (menu.title("Emergency Recovery")) {
				await delay(Math.max(0, started + 7000 - Date.now()));
				await this.shot("menu");
			}
		}
	}

	log() {
		return readFileSync(this.#log, "utf8");
	}

	async #prompt() {
		let text = "";
		this.#monitor!.setTimeout(30000);
		while (!text.endsWith("(qemu) ")) {
			const chunk = await this.#output!.next();
			assert(!chunk.done, "QEMU monitor closed");
			text += chunk.value.toString();
		}
		this.#monitor!.setTimeout(0);
		return text;
	}

	async command(line: string) {
		this.#monitor!.write(line + "\n");
		return this.#prompt();
	}

	async memory(address: number, size: number) {
		const response = await this.command(`xp /${size}xb 0x${address.toString(16)}`);
		const bytes = response.slice(response.indexOf("\n") + 1).match(/0x[0-9a-f]{2}/gi) ?? [];
		assert.equal(bytes.length, size, response);
		return Buffer.from(bytes.map(Number));
	}

	// Samples the PC until the guest powers the phone off; returns the last PC seen while it ran.
	async waitPowerOff(timeoutMs: number) {
		const child = this.#process!;
		const exit = child.exitCode == null && !child.signalCode ? once(child, "exit") : undefined;
		const deadline = Date.now() + timeoutMs;
		let pc: number | undefined;
		while (child.exitCode == null && !child.signalCode) {
			assert(Date.now() < deadline, "The phone did not power off");
			try {
				const registers = await this.command("info registers");
				pc = Number.parseInt(/R15=([0-9a-f]{8})/i.exec(registers)![1]!, 16);
			} catch {
				break;
			}
			await delay(100);
		}
		await exit;
		this.#process = undefined;
		this.#monitor?.destroy();
		assert.equal(child.exitCode, 0, "QEMU failed\n" + this.log());
		return pc;
	}

	async saveFailure() {
		if (this.#monitor?.writable)
			await this.shot("failed").catch(() => {});
	}

	async stop() {
		this.#air?.stop();
		const child = this.#process;
		if (!child?.pid)
			return;
		this.#process = undefined;
		if (child.exitCode != null || child.signalCode) {
			this.#monitor?.destroy();
			throw new Error("QEMU exited unexpectedly\n" + this.log());
		}
		const exit = once(child, "exit");
		if (this.#monitor?.writable) {
			this.#monitor.end("quit\n");
		} else {
			child.kill();
		}
		const timeout = setTimeout(() => child.kill("SIGKILL"), 10000);
		try {
			const [code, signal] = await exit;
			if (code !== 0)
				throw new Error("QEMU failed " + (signal ?? code) + "\n" + this.log());
		} finally {
			clearTimeout(timeout);
			this.#monitor?.destroy();
		}
	}

	async screen() {
		const file = join(this.work, "screen.ppm");
		const output = await this.command("screendump " + file);
		assert(!output.includes("Error"), output);
		return new Screen(readFileSync(file));
	}

	async shot(name: string) {
		await this.screen();
		mkdirSync(this.#shots, { recursive: true });
		const index = String(this.#index++).padStart(2, "0");
		const path = join(this.#shots, this.model + "-" + index + "-" + name + ".png");
		execFileSync("magick", [join(this.work, "screen.ppm"), path]);
	}

	async wait(description: string, predicate: (screen: Screen) => boolean, seconds = 30) {
		const deadline = Date.now() + seconds * 1000;
		let matched = false;
		while (Date.now() < deadline) {
			const screen = await this.screen();
			const found = predicate(screen);
			if (matched && found)
				return screen;
			matched = found;
			await delay(300);
		}
		throw new Error("Timeout waiting for " + description);
	}

	waitTitle(title: string, seconds = 30) {
		return this.wait(title, screen => screen.title(title), seconds);
	}

	waitText(text: string, seconds = 30) {
		return this.wait(text, screen => screen.contains(text), seconds);
	}

	waitScreen(title: string, text: string, seconds = 30) {
		return this.wait(title + " / " + text, screen => screen.title(title) && screen.contains(text), seconds);
	}

	async press(key: Key, pause = 500) {
		await this.command("sendkey " + keys[key] + " 200");
		await delay(200 + pause);
	}

	async typeHex(text: string) {
		let previous = -1;
		for (const character of text) {
			const digit = hexKeys.findIndex(characters => characters.includes(character));
			assert(digit >= 0, character);
			if (digit == previous)
				await delay(1200);
			const taps = hexKeys[digit]!.indexOf(character) + 1;
			for (let tap = 0; tap < taps; tap++)
				await this.press(String(digit) as Key, 100);
			previous = digit;
		}
	}

	async #highlight(item: string, prefix = false) {
		for (let i = 0; i < 40; i++) {
			for (let retry = 0; retry < 3; retry++) {
				if ((await this.screen()).selected(item, prefix))
					return;
				await delay(150);
			}
			await this.press("Down", 200);
		}
		throw new Error("Menu item missing: " + item);
	}

	async select(item: string, prefix = false) {
		await this.#highlight(item, prefix);
		await this.press("Start");
	}

	async open(item: string, drive: Drive = "Memory card") {
		await this.select(item);
		await this.waitScreen(item, drive);
		await this.select(drive);
	}

	async toggle(item: string) {
		await this.#highlight(item);
		await this.press("Mark");
	}

	async softkeys(...labels: string[]) {
		const screen = await this.screen();
		for (const label of labels)
			assert(screen.softkey(label), label);
	}

	async spinner(name: string, during: () => Promise<unknown> = () => delay(230)) {
		const first = await this.screen();
		await during();
		assert(first.spinnerChanges(await this.screen()) > 100, "Spinner stopped on " + name);
		await this.shot(name);
	}

	serial() {
		return SerialPort.connect(this.#serial, 15000);
	}

	bluetoothAir() {
		assert(this.#air, "The scenario has no Bluetooth air");
		return this.#air.socket;
	}

	async usb(mode: Mode, test: (device: UsbIpClient) => Promise<void>, exitKey?: "Back" | "Discard") {
		const { UsbIpClient } = await import("pmb887x-bsp-host/src/UsbIpClient.ts");
		const revision = mode == "V-Klay" ? 0x0100 : 0x0200;
		const device = await UsbIpClient.attach(this.#address, 15000,
			(vid, pid, rev) => vid == 0x1209 && pid == 1 && rev == revision);
		try {
			const descriptor = await device.control(0x80, 6, 0x0100, 0, 18);
			const values = [];
			for (const index of descriptor.subarray(14, 17)) {
				assert(index);
				const text = await device.control(0x80, 6, 0x0300 + index, 0x0409, 255);
				assert.equal(text[0], text.length);
				assert.equal(text[1], 3);
				values.push(text.toString("utf16le", 2));
			}
			const [manufacturer, product, serial] = values;
			assert.equal(manufacturer, "BenQ-Siemens");
			assert.equal(product, `${this.model} ${mode}`);
			assert(serial == this.imei, "Unexpected USB serial");
			await this.waitTitle(mode == "V-Klay" ? "Start V-Klay via USB" : "Mount " + mode + " via USB");
			await this.softkeys("Back");
			if (mode != "V-Klay")
				await this.waitText("Eject before leaving.");
			await this.spinner(mode.split(" ")[0]!);
			await test(device);
		} finally {
			device.close();
		}
		if (exitKey || mode != "V-Klay")
			await this.press(exitKey ?? "Back");
		await this.waitTitle("Emergency Recovery");
	}
}
