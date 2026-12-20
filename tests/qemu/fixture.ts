import { basename, join } from "node:path";
import { test as base } from "vitest";
import { ROOT, Recovery, type Boot } from "./Recovery.ts";

export const DUMPS = {
	EL71: join(ROOT, "../clean-fullflashes/EL71v45.bin"),
	E71: join(ROOT, "../clean-fullflashes/E71v45.bin"),
	S68: join(ROOT, "../clean-fullflashes/S68v52.bin"),
};

export const model = process.env.RECOVERY_MODEL ?? "EL71";
if (model != "EL71" && model != "E71" && model != "S68")
	throw new Error(`Unsupported recovery model: ${model}`);
export const image = process.env.RECOVERY_FULLFLASH || DUMPS[model];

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
