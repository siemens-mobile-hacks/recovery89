import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { randomBytes } from "node:crypto";
import { AsyncSerialPort, OBEX } from "@sie-js/serial";
import { BluetoothPeer, FILE_TRANSFER_UUID, readPin, SERIAL_PORT_UUID } from "./bluetooth.ts";
import { scenario } from "./fixture.ts";
import { ObexClient } from "./obex.ts";
import { rfcommBinding } from "./rfcomm-binding.ts";
import type { Key, Recovery } from "./Recovery.ts";

const KEPT = "kept over OBEX\n";

async function connect(phone: Recovery, service: number) {
	await phone.select("Share files via Bluetooth");
	await phone.waitText("Waiting for connection");
	await phone.waitText("PIN  " + await readPin(phone));
	const peer = await BluetoothPeer.connect(phone.bluetoothAir());
	const pin = "583912";
	const pairing = peer.pair(await peer.find(`${phone.model} Recovery`), pin);
	await phone.waitText("Pairing request.");
	for (const digit of pin)
		await phone.press(digit as Key, 200);
	await phone.press("OK");
	await pairing;
	await peer.connectSerial(await peer.findChannel(service));
	return peer;
}

async function leave(phone: Recovery, peer: BluetoothPeer) {
	peer.close();
	await phone.press("Back");
	await phone.waitTitle("Emergency Recovery");
	await phone.stop();
}

function readCard(phone: Recovery, name: string) {
	const env = { ...process.env, MTOOLS_SKIP_CHECK: "1" };
	return execFileSync("mtype", ["-i", phone.card + "@@1M", "::" + name], { env }).toString();
}

scenario("obex", () => ({ bluetooth: true }), async phone => {
	const hasCard = phone.model != "S68";
	const peer = await connect(phone, FILE_TRANSFER_UUID);
	try {
		const obex = new ObexClient({ send: data => peer.send(data), receive: size => peer.receive(size) });
		await obex.connect();
		const roots = (await obex.list()).map(entry => entry.name).sort();
		assert.deepEqual(roots, hasCard ? ["FFS", "SD"] : ["FFS"]);
		await phone.waitText("Connected");
		await phone.shot("connected");
		for (const root of roots) {
			assert.equal(await obex.setPath(root), 0xA0);
			const data = randomBytes(20000);
			await obex.put("obex-test.bin", data);
			let listing = await obex.list();
			const file = listing.find(entry => entry.name == "obex-test.bin");
			assert(file && !file.isDir && file.size == data.length, "Listed file on " + root);
			assert(root != "SD" || file.mtime, "No modification time on SD");
			assert((await obex.get("obex-test.bin")).equals(data), "Read back differs on " + root);
			assert.equal(await obex.setPath("obex-dir", 0), 0xA0, "Folder creation on " + root);
			assert.deepEqual(await obex.list(), []);
			assert.equal(await obex.up(), 0xA0);
			listing = await obex.list();
			assert(listing.some(entry => entry.name == "obex-dir" && entry.isDir), "No new folder on " + root);
			assert.equal(await obex.remove("obex-dir"), 0xA0);
			assert.equal(await obex.remove("obex-test.bin"), 0xA0);
			assert(!(await obex.list()).some(entry => entry.name.startsWith("obex-")), "Removal on " + root);
			assert.equal(await obex.setPath("missing"), 0xC4);
			assert.equal(await obex.remove("missing.bin"), 0xC4);
			if (root == "SD")
				await obex.put("kept.txt", Buffer.from(KEPT));
			assert.equal(await obex.up(), 0xA0);
		}
		assert.equal(await obex.up(), 0xC4);
		await obex.disconnect();
	} finally {
		await leave(phone, peer);
	}
	if (hasCard)
		assert.equal(readCard(phone, "kept.txt"), KEPT);
}, true);

scenario("sie-serial", () => ({ bluetooth: true }), async phone => {
	const hasCard = phone.model != "S68";
	const peer = await connect(phone, SERIAL_PORT_UUID);
	const port = new AsyncSerialPort({ binding: rfcommBinding(peer), path: "rfcomm", baudRate: 115200 });
	try {
		await port.open();
		const obex = new OBEX(port);
		await obex.connect();
		assert.equal(obex.getDeviceName(), `SIEMENS ${phone.model}`);
		assert.equal(obex.getPlatform(), "NewSGOLD");
		const roots = (await obex.readDir("/")).map(entry => entry.name).sort();
		assert.deepEqual(roots, hasCard ? ["FFS", "SD"] : ["FFS"]);
		for (const root of roots) {
			const data = randomBytes(30000);
			await obex.putFile(`/${root}/sie.bin`, data);
			assert((await obex.getFile(`/${root}/sie.bin`)).equals(data), "Read back differs on " + root);
			await obex.mkdir(`/${root}/sie-dir`);
			await obex.move(`/${root}/sie.bin`, `/${root}/sie-dir/moved.bin`);
			const moved = await obex.readDir(`/${root}/sie-dir`);
			assert.deepEqual(moved.map(entry => [entry.name, entry.size]), [["moved.bin", data.length]]);
			assert(!(await obex.readDir(`/${root}`)).some(entry => entry.name == "sie.bin"), "Move left the source");
			const capacity = await obex.getCapacity();
			const available = await obex.getAvailable();
			assert(capacity > 0 && available > 0 && available <= capacity, `Space ${available} of ${capacity}`);
			await obex.deleteFile(`/${root}/sie-dir/moved.bin`);
			await obex.deleteFile(`/${root}/sie-dir`);
			assert(!(await obex.readDir(`/${root}`)).some(entry => entry.name.startsWith("sie")), "Removal on " + root);
		}
		if (hasCard)
			await obex.putFile("/SD/kept.txt", Buffer.from(KEPT));
		await obex.disconnect();
		await obex.connect();
		assert.deepEqual((await obex.readDir("/")).map(entry => entry.name).sort(), roots, "Reconnect after +++");
		await obex.disconnect();
	} finally {
		await port.close();
		await leave(phone, peer);
	}
	if (hasCard)
		assert.equal(readCard(phone, "kept.txt"), KEPT);
}, true);
