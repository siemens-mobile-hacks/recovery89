import assert from "node:assert/strict";
import { ObexHeaderId, ObexPacketWriter, parseFolderListing, parseObexHeaders } from "@sie-js/serial";

const FTP_TARGET = Buffer.from("F9EC7BC4953C11D2984E525400DC9E09", "hex");
const PACKET_MAX = 4096;
const CONNECT = 0x80;
const DISCONNECT = 0x81;
const PUT = 0x02;
const PUT_FINAL = 0x82;
const GET_FINAL = 0x83;
const SETPATH = 0x85;
const CONTINUE = 0x90;
const SUCCESS = 0xA0;

type Link = {
	send(data: Buffer): Promise<unknown> | void;
	receive(size: number): Promise<Buffer>;
};

// The requests obexd's ftp module makes over RFCOMM, built and parsed by @sie-js/serial.
export class ObexClient {
	readonly #link: Link;
	#connection = 0;

	constructor(link: Link) {
		this.#link = link;
	}

	#packet(opcode: number) {
		const packet = new ObexPacketWriter(opcode);
		if (opcode != CONNECT)
			packet.appendUint32Header(ObexHeaderId.CONNECTION_ID, this.#connection);
		return packet;
	}

	async #request(packet: ObexPacketWriter, headersOffset = 3) {
		await this.#link.send(packet.toBuffer());
		const start = await this.#link.receive(3);
		const response = Buffer.concat([start, await this.#link.receive(start.readUInt16BE(1) - 3)]);
		return { code: response[0]!, headers: parseObexHeaders(response, headersOffset) };
	}

	async connect() {
		const packet = this.#packet(CONNECT);
		packet.appendByte(0x10);
		packet.appendByte(0);
		packet.appendUint16(PACKET_MAX);
		packet.appendHeader(ObexHeaderId.TARGET, FTP_TARGET);
		const response = await this.#request(packet, 7);
		assert.equal(response.code, SUCCESS, "OBEX CONNECT refused");
		assert(response.headers.get(ObexHeaderId.WHO)?.equals(FTP_TARGET), "No FTP Who header");
		this.#connection = response.headers.get(ObexHeaderId.CONNECTION_ID)!.readUInt32BE(0);
	}

	async disconnect() {
		assert.equal((await this.#request(this.#packet(DISCONNECT))).code, SUCCESS);
	}

	#setPathPacket(flags: number) {
		const packet = new ObexPacketWriter(SETPATH);
		packet.appendByte(flags);
		packet.appendByte(0);
		packet.appendUint32Header(ObexHeaderId.CONNECTION_ID, this.#connection);
		return packet;
	}

	async setPath(name: string, flags = 0x02) {
		const packet = this.#setPathPacket(flags);
		packet.appendUnicodeStringHeader(ObexHeaderId.NAME, name);
		return (await this.#request(packet)).code;
	}

	async up() {
		return (await this.#request(this.#setPathPacket(0x03))).code;
	}

	async #get(packet: ObexPacketWriter) {
		const parts: Buffer[] = [];
		let response = await this.#request(packet);
		while (true) {
			for (const id of [ObexHeaderId.BODY, ObexHeaderId.END_OF_BODY])
				parts.push(response.headers.get(id) ?? Buffer.alloc(0));
			if (response.code != CONTINUE)
				return { code: response.code, body: Buffer.concat(parts) };
			response = await this.#request(this.#packet(GET_FINAL));
		}
	}

	async list() {
		const packet = this.#packet(GET_FINAL);
		packet.appendStringHeader(ObexHeaderId.TYPE, "x-obex/folder-listing");
		const response = await this.#get(packet);
		assert.equal(response.code, SUCCESS, "Folder listing failed");
		const xml = response.body.toString("utf8");
		assert.match(xml, /<folder-listing version="1.0">[\s\S]*<\/folder-listing>/);
		return parseFolderListing(xml);
	}

	async get(name: string) {
		const packet = this.#packet(GET_FINAL);
		packet.appendUnicodeStringHeader(ObexHeaderId.NAME, name);
		const response = await this.#get(packet);
		assert.equal(response.code, SUCCESS, "GET failed for " + name);
		return response.body;
	}

	async put(name: string, data: Buffer) {
		const room = PACKET_MAX - 64;
		for (let offset = 0; ;) {
			const chunk = data.subarray(offset, offset + room);
			offset += chunk.length;
			const isLast = offset >= data.length;
			const packet = this.#packet(isLast ? PUT_FINAL : PUT);
			if (offset == chunk.length) {
				packet.appendUnicodeStringHeader(ObexHeaderId.NAME, name);
				packet.appendUint32Header(ObexHeaderId.LENGTH, data.length);
			}
			packet.appendHeader(isLast ? ObexHeaderId.END_OF_BODY : ObexHeaderId.BODY, chunk);
			const response = await this.#request(packet);
			assert.equal(response.code, isLast ? SUCCESS : CONTINUE, "PUT failed for " + name);
			if (isLast)
				return;
		}
	}

	async remove(name: string) {
		const packet = this.#packet(PUT_FINAL);
		packet.appendUnicodeStringHeader(ObexHeaderId.NAME, name);
		return (await this.#request(packet)).code;
	}
}
