import assert from "node:assert/strict";
import { execFileSync, spawn, type ChildProcess } from "node:child_process";
import { existsSync, mkdirSync } from "node:fs";
import { createConnection, type Socket } from "node:net";
import { join } from "node:path";
import { setTimeout as delay } from "node:timers/promises";
import { RECOVERY, type Recovery } from "./Recovery.ts";

const RECOVERY_BASE = 0xA8100000;
const SDP_PSM = 1;
const RFCOMM_PSM = 3;
export const SERIAL_PORT_UUID = 0x1101;
export const FILE_TRANSFER_UUID = 0x1106;
const FRAME_SIZE = 600;
const CREDITS = 7;

const CRC = Array.from({ length: 256 }, (_, i) => {
	let value = i;
	for (let bit = 0; bit < 8; bit++)
		value = value & 1 ? (value >> 1) ^ 0xE0 : value >> 1;
	return value;
});

function fcs(data: Buffer) {
	let value = 0xFF;
	for (const byte of data)
		value = CRC[value ^ byte]!;
	return 0xFF - value;
}

type Event = { code: number; data: Buffer };

// A private BR/EDR air between the phone's BRF6150 and a test controller: BlueZ btvirt with -s.
export class BluetoothAir {
	readonly socket: string;
	readonly #process: ChildProcess;

	private constructor(directory: string, process: ChildProcess) {
		this.socket = join(directory, "bt-server-bredr");
		this.#process = process;
	}

	static async start(directory: string) {
		mkdirSync(directory, { mode: 0o700 });
		const air = new BluetoothAir(directory, spawn("btvirt", ["-s" + directory], { stdio: "ignore" }));
		for (let i = 0; i < 100 && !existsSync(air.socket); i++)
			await delay(50);
		assert(existsSync(air.socket), "btvirt did not open its socket");
		return air;
	}

	stop() {
		this.#process.kill();
	}
}

// The host side of a computer that pairs with the phone and opens its serial port, as V-Klay's COM port does.
export class BluetoothPeer {
	readonly #socket: Socket;
	#input: Buffer = Buffer.alloc(0);
	#events: Event[] = [];
	#pdus: Buffer[] = [];
	#acl: Buffer = Buffer.alloc(0);
	#aclNeeded = 0;
	#wake: (() => void) | undefined;
	#handle = 0;
	#aclSize = 0;
	#aclCredits = 0;
	#identifier = 0;
	#channels = new Map<number, number>();
	#received: Buffer = Buffer.alloc(0);
	#dlci = 0;
	#txCredits = 0;
	#frameSize = 0;
	#rxFrames = 0;
	#sending: Promise<void> = Promise.resolve();

	private constructor(socket: Socket) {
		this.#socket = socket;
		socket.on("data", (data: Buffer) => {
			this.#input = Buffer.concat([this.#input, data]);
			this.#parse();
			this.#wake?.();
		});
	}

	static async connect(path: string) {
		const socket = createConnection(path);
		await new Promise<void>((resolve, reject) => socket.once("connect", resolve).once("error", reject));
		const peer = new BluetoothPeer(socket);
		await peer.#command(0x0C03);
		const size = await peer.#command(0x1005);
		peer.#aclSize = size.readUInt16LE(1);
		peer.#aclCredits = size.readUInt16LE(4);
		return peer;
	}

	close() {
		this.#socket.destroy();
	}

	#parse() {
		while (this.#input.length >= 3) {
			const type = this.#input[0]!;
			if (type == 4) {
				const size = 3 + this.#input[2]!;
				if (this.#input.length < size)
					return;
				this.#onEvent(this.#input[1]!, this.#input.subarray(3, size));
				this.#input = this.#input.subarray(size);
			} else if (type == 2) {
				if (this.#input.length < 5)
					return;
				const size = 5 + this.#input.readUInt16LE(3);
				if (this.#input.length < size)
					return;
				this.#onAcl(this.#input.readUInt16LE(1), this.#input.subarray(5, size));
				this.#input = this.#input.subarray(size);
			} else {
				throw new Error("Unexpected H4 packet " + type);
			}
		}
	}

	#onEvent(code: number, data: Buffer) {
		if (code == 0x13) {
			for (let i = 0; i < data[0]!; i++)
				this.#aclCredits += data.readUInt16LE(3 + 4 * i);
			return;
		}
		this.#events.push({ code, data: Buffer.from(data) });
	}

	#onAcl(flags: number, data: Buffer) {
		if ((flags & 0x3000) != 0x1000) {
			this.#acl = Buffer.alloc(0);
			this.#aclNeeded = data.readUInt16LE(0) + 4;
		}
		this.#acl = Buffer.concat([this.#acl, data]);
		if (this.#acl.length < this.#aclNeeded)
			return;
		const pdu = this.#acl;
		this.#acl = Buffer.alloc(0);
		if (pdu.readUInt16LE(2) == 0x40 + RFCOMM_PSM && this.#dlci)
			this.#onRfcomm(pdu);
		else
			this.#pdus.push(pdu);
	}

	async #until<T>(what: string | (() => string), find: () => T | undefined, timeoutMs = 20000): Promise<T> {
		const deadline = Date.now() + timeoutMs;
		while (true) {
			const found = find();
			if (found !== undefined)
				return found;
			const left = deadline - Date.now();
			if (left <= 0)
				throw new Error("Bluetooth timeout: " + (typeof what == "string" ? what : what()));
			await new Promise<void>(resolve => {
				const timer = setTimeout(resolve, Math.min(left, 100));
				this.#wake = () => {
					clearTimeout(timer);
					resolve();
				};
			});
			this.#wake = undefined;
		}
	}

	#event(code: number, match: (data: Buffer) => boolean = () => true) {
		return this.#until("event " + code.toString(16), () => {
			const index = this.#events.findIndex(event => event.code == code && match(event.data));
			return index < 0 ? undefined : this.#events.splice(index, 1)[0]!.data;
		});
	}

	async #command(opcode: number, parameters: Buffer = Buffer.alloc(0)) {
		const header = Buffer.from([1, opcode & 0xFF, opcode >> 8, parameters.length]);
		this.#socket.write(Buffer.concat([header, parameters]));
		const complete = (data: Buffer) => data.readUInt16LE(1) == opcode;
		const status = (data: Buffer) => data.readUInt16LE(2) == opcode;
		const event = await this.#until("command " + opcode.toString(16), () => {
			const index = this.#events.findIndex(event =>
				(event.code == 0x0E && complete(event.data)) || (event.code == 0x0F && status(event.data)));
			return index < 0 ? undefined : this.#events.splice(index, 1)[0]!;
		});
		const result = event.code == 0x0E ? event.data[3]! : event.data[0]!;
		assert.equal(result, 0, `HCI command ${opcode.toString(16)} failed`);
		return event.code == 0x0E ? event.data.subarray(3) : Buffer.alloc(0);
	}

	async find(name: string) {
		await this.#command(0x0401, Buffer.from([0x33, 0x8B, 0x9E, 4, 0]));
		const found: Buffer[] = [];
		await this.#until("inquiry", () => {
			for (let event; (event = this.#events.find(event => event.code == 2));) {
				this.#events.splice(this.#events.indexOf(event), 1);
				found.push(event.data.subarray(1, 7));
			}
			return this.#events.some(event => event.code == 1) ? true : undefined;
		});
		for (const address of found) {
			await this.#command(0x0419, Buffer.concat([address, Buffer.alloc(4)]));
			const result = await this.#event(7, data => data.subarray(1, 7).equals(address));
			if (result[0] == 0 && result.subarray(7).toString("utf8").split("\0")[0] == name)
				return Buffer.from(address);
		}
		throw new Error("No Bluetooth device named " + name);
	}

	async pair(address: Buffer, pin: string) {
		const create = Buffer.alloc(13);
		address.copy(create);
		create.writeUInt16LE(0xCC18, 6);
		create[8] = 1;
		create[12] = 1;
		await this.#command(0x0405, create);
		const complete = await this.#event(3);
		assert.equal(complete[0], 0, "Connection failed");
		this.#handle = complete.readUInt16LE(1) & 0x0FFF;
		const reply = Buffer.alloc(23);
		address.copy(reply);
		reply[6] = pin.length;
		reply.write(pin, 7);
		const events = () => "pairing, events " + this.#events.map(event => event.code.toString(16)).join(",");
		await this.#until(events, () => {
			const request = this.#events.find(event => event.code == 0x16 || event.code == 0x17);
			if (request) {
				this.#events.splice(this.#events.indexOf(request), 1);
				const header = Buffer.from([1, request.code == 0x16 ? 0x0D : 0x0C, 0x04]);
				const parameters = request.code == 0x16 ? reply : address;
				this.#socket.write(Buffer.concat([header, Buffer.from([parameters.length]), parameters]));
			}
			return this.#events.some(event => event.code == 8) ? true : undefined;
		});
		const encryption = await this.#event(8);
		assert.equal(encryption[0], 0, "Encryption failed");
		assert.equal(encryption[3], 1, "The link is not encrypted");
	}

	#sendPdu(cid: number, payload: Buffer) {
		const pdu = Buffer.alloc(4 + payload.length);
		pdu.writeUInt16LE(payload.length, 0);
		pdu.writeUInt16LE(cid, 2);
		payload.copy(pdu, 4);
		const sent = this.#sending.then(() => this.#sendFragments(pdu));
		this.#sending = sent.catch(() => {});
		return sent;
	}

	async #sendFragments(pdu: Buffer) {
		for (let offset = 0; offset < pdu.length; offset += this.#aclSize) {
			const what = () => `ACL credits for a ${pdu.length}-byte PDU`;
			await this.#until(what, () => this.#aclCredits > 0 ? true : undefined);
			this.#aclCredits--;
			const part = pdu.subarray(offset, offset + this.#aclSize);
			const header = Buffer.alloc(5);
			header[0] = 2;
			header.writeUInt16LE(this.#handle | (offset ? 0x1000 : 0x2000), 1);
			header.writeUInt16LE(part.length, 3);
			this.#socket.write(Buffer.concat([header, part]));
		}
	}

	#signal(code: number, data: Buffer) {
		const identifier = ++this.#identifier;
		const header = Buffer.from([code, identifier, data.length & 0xFF, data.length >> 8]);
		return this.#sendPdu(1, Buffer.concat([header, data])).then(() => identifier);
	}

	#nextSignal(code: number, identifier?: number) {
		return this.#until("L2CAP signal " + code, () => {
			for (const [index, pdu] of this.#pdus.entries()) {
				if (pdu.readUInt16LE(2) != 1 || pdu[4] != code || (identifier !== undefined && pdu[5] != identifier))
					continue;
				this.#pdus.splice(index, 1);
				return { identifier: pdu[5]!, data: pdu.subarray(8, 8 + pdu.readUInt16LE(6)) };
			}
			return undefined;
		});
	}

	async open(psm: number) {
		const local = 0x40 + psm;
		const request = Buffer.alloc(4);
		request.writeUInt16LE(psm, 0);
		request.writeUInt16LE(local, 2);
		const identifier = await this.#signal(2, request);
		let response;
		do
			response = (await this.#nextSignal(3, identifier)).data;
		while (response.readUInt16LE(4) == 1);
		assert.equal(response.readUInt16LE(4), 0, "L2CAP connection refused for PSM " + psm);
		const remote = response.readUInt16LE(0);
		this.#channels.set(psm, remote);
		const configure = Buffer.alloc(4);
		configure.writeUInt16LE(remote, 0);
		const own = await this.#signal(4, configure);
		const theirs = await this.#nextSignal(4);
		const accept = Buffer.alloc(6);
		accept.writeUInt16LE(remote, 0);
		const header = Buffer.from([5, theirs.identifier, accept.length, 0]);
		await this.#sendPdu(1, Buffer.concat([header, accept]));
		const configured = await this.#nextSignal(5, own);
		assert.equal(configured.data.readUInt16LE(4), 0, "L2CAP configuration refused");
	}

	async findChannel(uuid: number) {
		await this.open(SDP_PSM);
		const pattern = Buffer.from([0x35, 0x03, 0x19, uuid >> 8, uuid & 0xFF]);
		const range = Buffer.from([0x35, 0x05, 0x0A, 0x00, 0x00, 0xFF, 0xFF]);
		const body = Buffer.concat([pattern, Buffer.from([0x00, 0x20]), range]);
		let list: Buffer = Buffer.alloc(0);
		let continuation: Buffer = Buffer.from([0]);
		do {
			const parameters = Buffer.concat([body, continuation]);
			const request = Buffer.concat([Buffer.from([6, 0, 1, 0, parameters.length]), parameters]);
			await this.#sendPdu(this.#channels.get(SDP_PSM)!, request);
			const response = await this.#until("SDP response", () => {
				const index = this.#pdus.findIndex(pdu => pdu.readUInt16LE(2) == 0x40 + SDP_PSM);
				return index < 0 ? undefined : this.#pdus.splice(index, 1)[0]!.subarray(4);
			});
			assert.equal(response[0], 7, "SDP error " + response.toString("hex"));
			const count = response.readUInt16BE(5);
			list = Buffer.concat([list, response.subarray(7, 7 + count)]);
			continuation = response.subarray(7 + count);
		} while (continuation[0] != 0);
		const protocol = list.indexOf(Buffer.from([0x19, 0x00, 0x03, 0x08]));
		assert(protocol >= 0, "No RFCOMM channel in " + list.toString("hex"));
		return list[protocol + 4]!;
	}

	#frame(dlci: number, control: number, isCommand: boolean, data = Buffer.alloc(0), credits?: number) {
		const address = (dlci << 2) | (isCommand ? 2 : 0) | 1;
		const header = [address, control | (credits !== undefined ? 0x10 : 0)];
		if (data.length > 127)
			header.push((data.length << 1) & 0xFF, data.length >> 7);
		else
			header.push((data.length << 1) | 1);
		const covered = (control & 0xEF) == 0xEF ? 2 : header.length;
		const check = fcs(Buffer.from(header.slice(0, covered)));
		const credit = credits !== undefined ? [credits] : [];
		return this.#sendPdu(this.#channels.get(RFCOMM_PSM)!,
			Buffer.concat([Buffer.from(header), Buffer.from(credit), data, Buffer.from([check])]));
	}

	#nextRfcomm(dlci: number, control: number) {
		return this.#until("RFCOMM frame", () => {
			const index = this.#pdus.findIndex(pdu =>
				pdu.readUInt16LE(2) == 0x40 + RFCOMM_PSM && pdu[4]! >> 2 == dlci && (pdu[5]! & 0xEF) == control);
			return index < 0 ? undefined : this.#pdus.splice(index, 1)[0]!.subarray(4);
		});
	}

	#onRfcomm(pdu: Buffer) {
		const frame = pdu.subarray(4);
		const dlci = frame[0]! >> 2;
		const control = frame[1]! & 0xEF;
		const long = (frame[2]! & 1) == 0;
		const size = long ? (frame[2]! >> 1) | (frame[3]! << 7) : frame[2]! >> 1;
		const header = long ? 4 : 3;
		if (dlci != this.#dlci || control != 0xEF) {
			this.#pdus.push(pdu);
			return;
		}
		const hasCredits = (frame[1]! & 0x10) != 0;
		if (hasCredits)
			this.#txCredits += frame[header]!;
		const start = header + (hasCredits ? 1 : 0);
		this.#received = Buffer.concat([this.#received, frame.subarray(start, start + size)]);
		if (size)
			this.#rxFrames++;
	}

	async connectSerial(channel: number) {
		await this.open(RFCOMM_PSM);
		await this.#frame(0, 0x3F, true);
		await this.#nextRfcomm(0, 0x63);
		const dlci = channel << 1;
		const pn = Buffer.from([0x83, 0x11, dlci, 0xF0, 0, 0, FRAME_SIZE & 0xFF, FRAME_SIZE >> 8, 0, CREDITS]);
		await this.#frame(0, 0xEF, true, pn);
		const response = (await this.#nextRfcomm(0, 0xEF)).subarray(3);
		assert.equal(response[0], 0x81, "No PN response");
		assert.equal(response[3], 0xE0, "Credit-based flow control refused");
		this.#frameSize = response.readUInt16LE(6);
		this.#txCredits = response[9]!;
		await this.#frame(dlci, 0x3F, true);
		await this.#nextRfcomm(dlci, 0x63);
		this.#dlci = dlci;
		const msc = (await this.#nextRfcomm(0, 0xEF)).subarray(3);
		assert.equal(msc[0], 0xE3, "No MSC from the phone");
		await this.#frame(0, 0xEF, true, Buffer.from([0xE1, msc[1]!, msc[2]!, msc[3]!]));
		await this.#frame(0, 0xEF, true, Buffer.from([0xE3, 0x05, (dlci << 2) | 3, 0x8D]));
	}

	async send(data: Buffer | string) {
		let bytes = Buffer.from(data);
		while (bytes.length) {
			await this.#until("RFCOMM credits", () => this.#txCredits > 0 ? true : undefined, 60000);
			const part = bytes.subarray(0, this.#frameSize);
			this.#txCredits--;
			await this.#frame(this.#dlci, 0xEF, true, part);
			bytes = bytes.subarray(part.length);
		}
	}

	async receiveSome(maximum: number, isClosed: () => boolean) {
		await this.#until("RFCOMM data", () => this.#received.length || isClosed() ? true : undefined, 3600000);
		const data = this.#received.subarray(0, maximum);
		this.#received = this.#received.subarray(data.length);
		this.#grantCredits();
		return Buffer.from(data);
	}

	#grantCredits() {
		if (this.#rxFrames < CREDITS / 2)
			return;
		const credits = this.#rxFrames;
		this.#rxFrames = 0;
		void this.#frame(this.#dlci, 0xEF, true, Buffer.alloc(0), credits);
	}

	async receive(size: number, timeoutMs = 60000) {
		await this.#until(`RFCOMM ${size} bytes`, () => {
			this.#grantCredits();
			return this.#received.length >= size ? true : undefined;
		}, timeoutMs);
		const data = this.#received.subarray(0, size);
		this.#received = this.#received.subarray(size);
		return Buffer.from(data);
	}
}

export async function readPin(phone: Recovery) {
	const symbols = execFileSync("nm", [RECOVERY], { encoding: "utf8" }).split("\n");
	const line = symbols.find(entry => entry.endsWith(" bt_hci_pin"));
	assert(line, "No bt_hci_pin symbol");
	return (await phone.memory(RECOVERY_BASE + parseInt(line.split(" ")[0]!, 16), 4)).toString();
}
