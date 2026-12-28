import assert from "node:assert/strict";
import { setTimeout as delay } from "node:timers/promises";
import { readFileSync } from "node:fs";
import { FFS_RECOVERY, RECOVERY, type Recovery } from "./Recovery.ts";
import type { Screen } from "./Screen.ts";
import { model, scenario } from "./fixture.ts";

const boards: Record<string, [string, string, number, string]> = {
	EL71: ["28", "JBT6K71", 2, "10088896"],
	E71: ["2D", "JBT6K71", 4, ""],
	S68: ["24", "EPSON L2F50333T", 2, "12345678"],
};

const FIRMWARE_SETTLE_MS = 5000;

scenario("normal-boot", () => ({ online: true, card: false }), async phone => {
	await firmware(phone);
	assert(!(await phone.memory(0xa000101c, 4)).equals(Buffer.from("030000eb", "hex")));
}, model != "E71");

scenario("info", () => ({}), async phone => {
	await menu(phone);
	await info(phone);
}, true);
scenario("no-card", () => ({ card: false }), firmware);
scenario("no-recovery", () => ({ card: { recovery: "missing" } }), firmware);
scenario("broken-recovery", () => ({ card: { recovery: "broken" } }), firmware);
scenario("ffs-recovery", () => ({ card: { recovery: "missing" }, ffs: { [FFS_RECOVERY]: readFileSync(RECOVERY) } }),
	async phone => {
		await phone.waitTitle("Emergency Recovery");
	});
// Without firmware the bootcore requests the power-off itself, as it does without the patch.
scenario("no-firmware-no-card", () => ({ online: true, noFirmware: true, card: false, args: ["--trace-log", "PMIC"] }),
	async phone => {
		const pc = await phone.waitPowerOff(30000);
		assert(pc !== undefined && pc >= 0x80000 && pc < 0x98000, "Last PC " + pc?.toString(16));
		assert.match(phone.log(), /\[PMIC\]: power-off reason=08\n/);
	});
scenario("reboot", () => ({}), async phone => {
	await phone.select("Reboot system now");
	await firmware(phone);
});

async function firmware(phone: Recovery) {
	const isFirmware = (screen: Screen) => !screen.title("Emergency Recovery") && screen.colors() > 16;
	await phone.wait("firmware", isFirmware, 60);
	await delay(FIRMWARE_SETTLE_MS);
	await phone.shot("firmware");
	assert(isFirmware(await phone.screen()), "The firmware did not keep running");
}

function esn(log: string) {
	const recovered = /(?:Recovered|Using cached) ESN ([0-9A-F]{8})/.exec(log);
	assert(recovered, "The emulator did not report the ESN");
	return recovered[1]!;
}

async function menu(phone: Recovery) {
	const first = await phone.screen();
	assert(first.status(model) && first.status(new Date().toISOString().slice(0, 10)), "Status bar");
	await phone.softkeys("Select", "OK", "Back");
	if (model == "S68")
		assert.deepEqual([first.width, first.height], [132, 176]);
	const items = new Set(["Reboot system now", "Restore flash", "Backup flash", "Apply patch (VKP)", "Run ELF",
		"Phone info", "Power off", "Mount Fullflash via USB", "Mount SD & FFS via USB", "Start V-Klay via USB",
		"Start V-Klay via serial", "Start V-Klay via Bluetooth", "Share files via Bluetooth"]);
	const limit = items.size + 10;
	let presses = 0;
	for (let screen = first; items.size && presses < limit; presses++) {
		for (const item of items) {
			if (screen.contains(item) || screen.selected(item, false))
				items.delete(item);
		}
		await phone.press("Down", 200);
		screen = await phone.screen();
	}
	assert.deepEqual([...items], [], "Menu items missing");
	for (; presses > 0; presses--)
		await phone.press("Up", 200);
}

async function info(phone: Recovery) {
	await phone.select("Phone info");
	let screen = await phone.waitTitle("Phone info", 60);
	await phone.shot("info");
	const [hwid, panel, family, skey] = boards[model]!;
	const missing = new Map(Object.entries({
		Board: model + " (HWID " + hwid + ")", LCD: panel, PMIC: "family " + family, RAM: "16 MB",
		Flash: "CS0, 0020:8819,",
		Model: model, IMEI: phone.imei, SKEY: skey,
		HASH: "", BKEY: "", Boot: "bootcore 3.0,", ESN: esn(phone.log()),
	}));
	for (let i = 0; i < 8 && missing.size; i++) {
		for (const [label, value] of missing) {
			if (screen.contains(label) && (!value || screen.contains(value)))
				missing.delete(label);
		}
		if (missing.size) {
			for (let line = 0; line < 3; line++)
				await phone.press("Down", 200);
			screen = await phone.screen();
		}
	}
	await phone.shot("info-end");
	assert.deepEqual([...missing], []);
	await phone.press("Mark");
	await phone.waitTitle("Emergency Recovery");
}
