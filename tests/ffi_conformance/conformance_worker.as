export * from "rive/worker_host";
import { __riveWorkerWatch } from "rive/worker_host";
import { Promise } from "rive/promise";
import { conformance } from "./conformance_binding";

async function runWorker(): Promise<string> {
    let hasOk = conformance.has();
    let sum = conformance.add(10, 32);
    let b = new Uint8Array(9);
    for (let i = 0; i < 9; i++) {
        b[i] = <u8>(49 + i);
    }
    let crc = conformance.crc32(b);
    let h = await conformance.asyncHash(b);
    let echoed = await conformance.asyncEcho("worker 😀");
    return (
        (hasOk ? "1" : "0") +
        ":" +
        sum.toString() +
        ":" +
        (crc == h ? "eq" : "ne") +
        ":" +
        echoed
    );
}

export function __rive_worker_0(inputPtr: usize, inputLen: u32): void {
    __riveWorkerWatch<string>(runWorker());
}
