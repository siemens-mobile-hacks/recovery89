import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import { existsSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { dirname, join } from "node:path";

const SIEFFS = join(import.meta.dirname, "../../bsp/third_party/sieffs");
const SIEFFSIMG = join(SIEFFS, "build/sieffsimg");
const HEADER = Buffer.from("FFS_0\0\0\0");
const SCAN_STEP = 0x10000;
const HEADER_SIZE = 32;
const CHUNK_SIZE = 2048;
const ID_LIMIT = "0xC400";
const env = { ...process.env, SIEFFSIMG_ID_LIMIT: ID_LIMIT };

export type FfsFiles = Record<string, Buffer>;

export function writeFfsFiles(image: string, work: string, files: FfsFiles) {
	const volume = findVolume(image);
	let index = 0;
	for (const [path, content] of Object.entries(files)) {
		const parts = dirname(path).split("/").filter(Boolean);
		for (let i = 1; i <= parts.length; i++)
			spawnSync(SIEFFSIMG, [...volume, "mkdir", "/" + parts.slice(0, i).join("/")], { env, stdio: "ignore" });
		const source = join(work, "ffs-" + index++);
		writeFileSync(source, content);
		execFileSync(SIEFFSIMG, [...volume, "put", path, source], { env, stdio: "ignore" });
	}
}

export function readFfsFiles(image: string, work: string, dir: string) {
	const volume = findVolume(image);
	const listing = execFileSync(SIEFFSIMG, [...volume, "ls", dir], { env, encoding: "utf8" });
	const files = new Map<string, Buffer>();
	for (const line of listing.split("\n")) {
		const [path, , type] = line.split("\t");
		if (type != "f")
			continue;
		const target = join(work, "ffs-get");
		rmSync(target, { force: true });
		execFileSync(SIEFFSIMG, [...volume, "get", path!, target], { env, stdio: "ignore" });
		files.set(path!, readFileSync(target));
	}
	return files;
}

function findVolume(image: string) {
	const flash = readFileSync(image);
	const ends: number[] = [];
	for (let end = SCAN_STEP; end <= flash.length; end += SCAN_STEP) {
		if (flash.subarray(end - HEADER_SIZE, end - HEADER_SIZE + HEADER.length).equals(HEADER))
			ends.push(end);
	}
	assert(ends.length > 1, "FFS_0 not found");
	const blockSize = ends[1]! - ends[0]!;
	assert(ends.every((end, i) => end == ends[0]! + i * blockSize), "FFS_0 blocks are not contiguous");
	if (!existsSync(SIEFFSIMG))
		execFileSync("make", ["-C", SIEFFS, "build/sieffsimg"], { stdio: "ignore" });
	return [image, String(ends[0]! - blockSize), String(blockSize), String(ends.length), "ELKA", "FFS_0",
		String(CHUNK_SIZE)];
}
