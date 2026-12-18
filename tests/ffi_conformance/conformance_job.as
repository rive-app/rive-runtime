export * from "rive/job_host";
import { __riveJobFinish } from "rive/job_host";
import { conformance } from "./conformance_binding";

export function __rive_job_0(inputPtr: usize, inputLen: u32): usize {
    let ok: i32 = 1;
    if (!conformance.has()) ok = 0;
    if (conformance.add(20, 22) != 42) ok = 0;
    let b = new Uint8Array(9);
    for (let i = 0; i < 9; i++) {
        b[i] = <u8>(49 + i);
    }
    if (conformance.crc32(b) != 0xcbf43926) ok = 0;
    // Exercise overflow take(0) from a job pool thread!
    let big = conformance.repeatText("ab", 400);
    if (big.length != 800 || !big.startsWith("abab")) ok = 0;
    return __riveJobFinish<i32>(ok);
}
