import { once } from "node:events";
import { createConnection, type Socket } from "node:net";
import { setTimeout as delay } from "node:timers/promises";

export class SerialPort {
	readonly #socket: Socket;
	#received = Buffer.alloc(0);
	#waiter: (() => void) | undefined;

	private constructor(socket: Socket) {
		this.#socket = socket;
		socket.on("data", (data: Buffer) => {
			this.#received = Buffer.concat([this.#received, data]);
			this.#waiter?.();
		});
	}

	static async connect(path: string, timeoutMs: number) {
		const started = Date.now();
		while (true) {
			const socket = createConnection(path);
			try {
				await once(socket, "connect");
				return new SerialPort(socket);
			} catch (error) {
				socket.destroy();
				if (Date.now() - started > timeoutMs)
					throw error;
				await delay(150);
			}
		}
	}

	send(data: Buffer | string) {
		this.#socket.write(Buffer.from(data));
	}

	async receive(size: number, timeoutMs: number) {
		const deadline = Date.now() + timeoutMs;
		while (this.#received.length < size) {
			const left = deadline - Date.now();
			if (left <= 0)
				throw new Error(`Serial timeout: ${this.#received.length} of ${size} bytes`);
			await new Promise<void>(resolve => {
				const timer = setTimeout(resolve, left);
				this.#waiter = () => {
					clearTimeout(timer);
					resolve();
				};
			});
			this.#waiter = undefined;
		}
		const data = this.#received.subarray(0, size);
		this.#received = this.#received.subarray(size);
		return Buffer.from(data);
	}

	close() {
		this.#socket.destroy();
	}
}
