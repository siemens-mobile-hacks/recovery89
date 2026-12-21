import assert from "node:assert/strict";
import { setTimeout as delay } from "node:timers/promises";
import { scenario } from "./fixture.ts";
import { FFS_BOOT_INI } from "./Recovery.ts";

const LIGHT_PWM1 = /I2C_TXD\): BYTE0\(0x62\) \| BYTE1\(0x12\) \| BYTE2\(0x([0-9A-F]{2})\)/g;

scenario("backlight", () => ({
	ffs: { [FFS_BOOT_INI]: Buffer.from("backlight_timeout = 2\n") },
	args: ["--trace-io", "I2C"],
}), async phone => {
	assert((await phone.screen()).selected("Restore flash", false));
	await delay(8000);
	await phone.press("Down");
	assert((await phone.screen()).selected("Restore flash", false), "The waking key moved the selection");
	await phone.press("Down");
	assert((await phone.screen()).selected("Backup flash", false));
	const levels = [...phone.log().matchAll(LIGHT_PWM1)].map(match => parseInt(match[1]!, 16));
	assert.deepEqual(levels.slice(-3), [8, 0, 8], "PWM1 levels " + levels.join(", "));
}, true);
