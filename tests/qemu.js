#!/usr/bin/env node
import { readdirSync } from "node:fs";
import { resolve } from "node:path";
import { Argument, Option, program } from "commander";
import { startVitest } from "vitest/node";

const suffix = ".test.ts";
const cases = readdirSync(resolve(import.meta.dirname, "qemu"))
	.filter(file => file.endsWith(suffix))
	.map(file => file.slice(0, -suffix.length));

program
	.addArgument(new Argument("<model>", "emulated phone").choices(["EL71", "E71", "S68"]))
	.addArgument(new Argument("[cases...]", "scenarios to run (default: all)").choices(cases))
	.addOption(new Option("--emu-dir <dir>", "pmb887x-emu repository").env("PMB887X_EMU_DIR").makeOptionMandatory())
	.addOption(new Option("--fullflash <file>", "NOR dump of the model").env("RECOVERY_FULLFLASH").makeOptionMandatory())
	.option("-t, --test <pattern>", "select test names within a scenario")
	.parse();

const [model, ...names] = program.args;
await startVitest("test", names.map(name => "qemu/" + name + suffix), {
	root: import.meta.dirname,
	name: model,
	run: true,
	testNamePattern: program.opts().test,
	provide: { emuDir: resolve(program.opts().emuDir) },
	env: { RECOVERY_MODEL: model, RECOVERY_FULLFLASH: resolve(program.opts().fullflash) },
});
