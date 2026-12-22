import assert from "node:assert/strict";
import { setTimeout as delay } from "node:timers/promises";
import { readFileSync } from "node:fs";
import { FFS_RECOVERY, RECOVERY, type Recovery } from "./Recovery.ts";
import { model, scenario } from "./fixture.ts";

const boards: Record<string, [string, string, number, string]> = {
	EL71: ["28", "JBT6K71", 2, "10088896"],
	E71: ["2D", "JBT6K71", 4, ""],
	S68: ["24", "EPSON L2F50333T", 2, "12345678"],
};

scenario("normal-boot", () => ({ online: true, card: false }), async phone => {
	await firmware(phone);
	assert(!(await phone.memory(0xa000101c, 4)).equals(Buffer.from("030000eb", "hex")));
}, model != "E71");

scenario("info", () => ({}), phone => info(phone, false), true);
scenario("info-otp", () => ({ args: ["--siemens-imei", "490154203237518"] }), phone => info(phone, true));
scenario("no-card", () => ({ card: false }), firmware);
scenario("no-recovery", () => ({ card: { recovery: "missing" } }), firmware);
scenario("broken-recovery", () => ({ card: { recovery: "broken" } }), firmware);
scenario("ffs-recovery", () => ({ card: { recovery: "missing" }, ffs: { [FFS_RECOVERY]: readFileSync(RECOVERY) } }),
	async phone => {
		await phone.waitTitle("Emergency Recovery");
	});
// Without firmware the bootcore idles in RAM and stops serving the PMIC watchdog, which powers the phone off.
scenario("no-firmware-no-card", () => ({ online: true, noFirmware: true, card: false, args: ["--trace-log", "PMIC"] }),
	async phone => {
		const pc = await phone.waitPowerOff(30000);
		assert(pc !== undefined && pc >= 0x80000 && pc < 0x98000, "Last PC " + pc?.toString(16));
		assert.match(phone.log(), /\[PMIC\]: power-off reason=02\n/);
	});
scenario("reboot", () => ({}), async phone => {
	await phone.select("Reboot system now");
	await firmware(phone);
});

async function firmware(phone: Recovery) {
	await delay(30000);
	const screen = await phone.screen();
	await phone.shot("firmware");
	assert(!screen.title("Emergency Recovery"));
	assert(screen.colors() > 16, "Firmware idle screen missing");
}

function esn(log: string) {
	const cached = /(?:Recovered|Using cached) ESN ([0-9A-F]{8})/.exec(log);
	if (cached)
		return cached[1]!;
	const otp = /PMB887X_FLASH0_OTP0=([0-9A-F]{8})/.exec(log);
	if (!otp)
		return "?";
	const bytes = Buffer.from(otp[1]!, "hex");
	bytes.writeUInt32BE((bytes.readUInt32BE() ^ 0x32e5f703) >>> 0);
	return bytes.reverse().toString("hex").toUpperCase();
}

async function info(phone: Recovery, override: boolean) {
	const menu = await phone.screen();
	assert(menu.status(model) && menu.status(new Date().toISOString().slice(0, 10)), "Status bar");
	await phone.softkeys("Select", "OK", "Back");
	if (model == "S68")
		assert.deepEqual([menu.width, menu.height], [132, 176]);
	const items = new Set(["Reboot system now", "Restore flash", "Backup flash", "Apply patch (VKP)", "Run ELF",
		"Phone info", "Power off", "Mount Fullflash via USB", "Mount SD & FFS via USB", "Start V-Klay via USB",
		"Start V-Klay via serial", "Start V-Klay via Bluetooth", "Share files via Bluetooth"]);
	const limit = items.size + 10;
	let presses = 0;
	for (let screen = menu; items.size && presses < limit; presses++) {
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

	await phone.select("Phone info");
	let screen = await phone.waitTitle("Phone info", 60);
	await phone.shot("info");
	const [hwid, panel, family, skey] = boards[model]!;
	const missing = new Map(Object.entries({
		Board: model + " (HWID " + hwid + ")", LCD: panel, PMIC: "family " + family, RAM: "16 MB",
		Flash: "CS0, 0020:8819,",
		Model: model, IMEI: override ? "490154203237518" : phone.imei, SKEY: override ? "" : skey,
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
