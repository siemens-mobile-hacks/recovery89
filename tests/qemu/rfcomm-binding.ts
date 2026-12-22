import type { AsyncSerialPortOptions } from "@sie-js/serial";
import type { BluetoothPeer } from "./bluetooth.ts";

// A serial port binding over the peer's RFCOMM channel: a Bluetooth serial port as a computer sees it.
type Binding = AsyncSerialPortOptions["binding"];
type Port = Awaited<ReturnType<Binding["open"]>>;

export function rfcommBinding(peer: BluetoothPeer): Binding {
	return {
		list: async () => [],
		open: async (openOptions: { path: string; baudRate: number }): Promise<Port> => {
			let isOpen = true;
			return {
				openOptions,
				get isOpen() {
					return isOpen;
				},
				close: async () => {
					isOpen = false;
				},
				read: async (buffer: Buffer, offset: number, length: number) => {
					const data = await peer.receiveSome(length, () => !isOpen);
					if (!isOpen)
						throw Object.assign(new Error("Canceled"), { canceled: true });
					data.copy(buffer, offset);
					return { buffer, bytesRead: data.length };
				},
				write: async (buffer: Buffer) => {
					await peer.send(buffer);
				},
				update: async () => {},
				set: async () => {},
				get: async () => ({ cts: true, dsr: true, dcd: true }),
				getBaudRate: async () => ({ baudRate: openOptions.baudRate }),
				flush: async () => {},
				drain: async () => {},
			};
		},
	};
}
