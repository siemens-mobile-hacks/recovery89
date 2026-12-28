import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { readFfsFiles } from "./ffs.ts";
import { FFS_RECOVERY, RECOVERY } from "./Recovery.ts";
import { scenario } from "./fixture.ts";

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
