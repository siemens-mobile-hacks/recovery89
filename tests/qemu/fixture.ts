import { basename } from "node:path";
import { test as base } from "vitest";
import { Recovery, type Boot } from "./Recovery.ts";

export const model = process.env.RECOVERY_MODEL ?? "EL71";
if (model != "EL71" && model != "E71" && model != "S68")
	throw new Error(`Unsupported recovery model: ${model}`);
const fullflash = process.env.RECOVERY_FULLFLASH;
if (!fullflash)
	throw new Error("RECOVERY_FULLFLASH is not set");
export const image = fullflash;

export const test = base.extend<{ phone: Recovery }>({
	phone: async ({ task }, use) => {
		const scenario = basename(task.file.filepath, ".test.ts");
		await Recovery.run(model, scenario, image, async phone => {
			await use(phone);
			if (task.result?.state == "fail")
				await phone.saveFailure();
		}, { usb: true });
	},
});

export function scenario(
	name: string,
	boot: () => Boot,
	check: (phone: Recovery) => Promise<void>,
	enabled = model == "EL71"
) {
	base.skipIf(!enabled)(name, async () => {
		await Recovery.run(model, name, image, check, boot());
	});
}
