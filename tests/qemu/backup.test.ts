import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { readFileSync } from "node:fs";
import { readFfsFiles } from "./ffs.ts";
import { FFS_RECOVERY, RECOVERY } from "./Recovery.ts";
import { scenario, test } from "./fixture.ts";

test("saves an MD5-verified EELITE backup to SD", async ({ phone }) => {
	await phone.open("Backup flash");
	await phone.waitScreen("Backup flash", "FULLFLASH");
	await phone.toggle("EELITE");
	await phone.shot("checklist");
	await phone.press("Start");
	await phone.waitText("EELITE saved (MD5 OK)");
	await phone.shot("saved");
	await phone.stop();

	const args = ["-i", phone.card + "@@1M", "::/backup/" + phone.model + "_EELITE_*.bin"];
	const file = execFileSync("mtype", args);
	assert(file.equals(readFileSync(phone.flash).subarray(0x40000, 0x80000)), "EELITE backup differs from NOR");
});

scenario("backup-ffs", () => ({ card: false, ffs: { [FFS_RECOVERY]: readFileSync(RECOVERY) } }), async phone => {
	await phone.select("Backup flash");
	await phone.waitScreen("Backup flash", "FULLFLASH", 60);
	await phone.toggle("FFS_0");
	await phone.press("Start");
	const refused = await phone.waitTitle("Phone memory");
	assert(refused.contains("backed up"));
	await phone.press("Mark");

	await phone.waitTitle("Emergency Recovery");
	await phone.select("Backup flash");
	await phone.waitScreen("Backup flash", "FULLFLASH", 60);
	await phone.toggle("EELITE");
	await phone.press("Start");
	await phone.waitText("EELITE saved (MD5 OK)", 120);
	await phone.stop();

	const backups = readFfsFiles(phone.flash, phone.work, "/backup");
	assert.equal(backups.size, 1, [...backups.keys()].join(", "));
	const backup = [...backups.values()][0]!;
	assert(backup.equals(readFileSync(phone.flash).subarray(0x40000, 0x80000)), "EELITE backup differs from NOR");
});
