// Shared AnimaScript FFI conformance & benchmark module.
// Compiled once to wasm by rasc and executed identically against:
// - C++ implementation on WAMR (fast interpreter & AOT)
// - JS implementation on the Web Runner (Node)

export * from "rive/host";
export { releaseReaped as __riveFrameRelease } from "rive/handles";
export function __riveFrameMinor(): u32 {
    return <u32>__frameMinor();
}

import * as ffi from "rive/ffi";
import { abi } from "rive/bindings";
import { RtNative } from "rive/natives";
import { conformance } from "./conformance_binding";

// Raw wire imports for adversarial safety tests (forged/mismatched handles,
// OOB pointers, corrupt TypedArray view headers).
declare namespace __attack {
    @external("ffi:test.conformance", "Store.getNumber@8238b380")
    function storeGetNumberRaw(self: u32, key: usize, fallback: f64): f64;
    @external("ffi-lane:test.conformance", "crc32@ae2cad8a")
    function crc32Raw(viewPtr: usize): u32;
    @external("ffi:test.conformance", "Store.read@116bed87")
    function storeReadRaw(self: u32, key: usize, outPtr: usize, outCap: u32): u32;
}

// Exercise top-level FFI probing & free sync call during module start.
let topHasConformance: bool = conformance.has();
let topAddResult: i32 = topHasConformance ? conformance.add(10, 32) : -1;

export function getTopHas(): i32 {
    return topHasConformance ? 1 : 0;
}

export function getTopAdd(): i32 {
    return topAddResult;
}

export function checkHas(granted: i32): i32 {
    let ok = true;
    if (granted != 0) {
        ok = ok && conformance.has();
        ok = ok && conformance.has("add@ac4aab2e");
        ok = ok && !conformance.has("add@00000000");
        ok = ok && !ffi.has("nonexistent.ext");
    } else {
        ok = ok && !conformance.has();
        ok = ok && !conformance.has("add@ac4aab2e");
    }
    return ok ? 1 : 0;
}

export function callUngranted(): i32 {
    return conformance.add(1, 2);
}

// Returns 0 on success, else a non-zero failing step code.
export function runSyncConformance(): i32 {
    // 1. Free sync scalar
    if (conformance.add(-7, 49) != 42) return 1;

    // 2. Free sync Uint8Array (standard CRC32 of "123456789" == 0xcbf43926)
    let digits = new Uint8Array(9);
    for (let i = 0; i < 9; i++) {
        digits[i] = <u8>(49 + i);
    }
    if (conformance.crc32(digits) != 0xcbf43926) return 2;

    // 3. Free sync ArrayBuffer
    let ab = new ArrayBuffer(4);
    let abView = Uint8Array.wrap(ab);
    abView[0] = 10;
    abView[1] = 20;
    abView[2] = 30;
    abView[3] = 40;
    if (conformance.sumBuffer(ab) != 100) return 3;

    // 4. Nullable resource return (empty name -> null)
    if (conformance.Store.open("") != null) return 4;

    // 5. Open Store resource & number methods
    let store = conformance.Store.open("main");
    if (store == null) return 5;
    if (store.getNumber("missing", 3.5) != 3.5) return 6;
    if (!store.setNumber("pi", 3.14159)) return 7;
    if (store.getNumber("pi", 0.0) != 3.14159) return 8;

    // 6. Strings including UTF-16 surrogate pairs (emoji) & null
    if (store.getText("missing") != null) return 9;
    if (!store.setText("greet", "Hi 😀")) return 10;
    let greet = store.getText("greet");
    if (greet == null || greet != "Hi 😀") return 11;

    // 7. Large string overflow (> 512 bytes scratch -> take(0))
    let bigText = conformance.repeatText("ab😀", 200);
    // "ab😀" is 4 UTF-16 code units -> 200 * 4 = 800 code units (1600 bytes)
    if (bigText.length != 800) return 12;
    if (!bigText.startsWith("ab😀ab😀") || !bigText.endsWith("ab😀")) return 13;

    // 8. Small Uint8Array write/read (fits in scratch)
    let small = new Uint8Array(5);
    small[0] = 1;
    small[1] = 2;
    small[2] = 3;
    small[3] = 4;
    small[4] = 5;
    if (!store.write("small", small)) return 14;
    let readSmall = store.read("small");
    if (readSmall == null || readSmall.length != 5) return 15;
    if (readSmall[0] != 1 || readSmall[4] != 5) return 16;

    // 9. Large Uint8Array write/read (overflows scratch -> take(0))
    let big = new Uint8Array(2048);
    for (let i = 0; i < 2048; i++) {
        big[i] = <u8>(i & 0xff);
    }
    if (!store.write("big", big)) return 17;
    let readBig = store.read("big");
    if (readBig == null || readBig.length != 2048) return 18;
    if (readBig[0] != 0 || readBig[255] != 255 || readBig[2047] != 255) return 19;

    // 10. Zero-alloc readInto (fits + missing null sentinel)
    let into = new Uint8Array(16);
    let n = store.readInto("small", into);
    if (n != 5 || into[0] != 1 || into[4] != 5) return 20;
    if (store.readInto("missing", into) != ffi.kNullSize) return 21;

    // 11. Float32Array (including non-zero byteOffset view!)
    let f32Full = new Float32Array(5);
    f32Full[0] = 100.0;
    f32Full[1] = 1.5;
    f32Full[2] = 2.5;
    f32Full[3] = 3.0;
    f32Full[4] = 200.0;
    let f32Sub = f32Full.subarray(1, 4);
    if (store.sumF32(f32Sub) != 7.0) return 22;

    // 12. StaticArray<i32>
    let sa = new StaticArray<i32>(4);
    sa[0] = 10;
    sa[1] = -3;
    sa[2] = 20;
    sa[3] = 15;
    if (store.sumStatic(sa) != 42) return 23;

    // 13. Flat struct + enum round-trip
    let pt = new conformance.Point(1.5, 2.5, 7, true, conformance.Mode.Fast);
    let outPt = store.transformPoint(pt);
    if (outPt.x != 3.0) return 24;
    if (outPt.y != 5.0) return 25;
    if (outPt.tag != 8) return 26;
    if (outPt.flag != false) return 27;
    if (outPt.mode != conformance.Mode.Accurate) return 28;

    // 14. Second resource type (Token)
    let tok = conformance.Token.create(99);
    if (tok.value() != 99) return 29;
    tok.release();
    if (!tok.released) return 30;

    // 15. Release store
    store.release();
    if (!store.released) return 31;

    return 0;
}

export function testReleasedHandleTraps(): f64 {
    let store = conformance.Store.open("rel")!;
    store.release();
    // Must throw/trap naming Store.getNumber before crossing the wire.
    return store.getNumber("k", 0.0);
}

export function testGcReapAlloc(): i32 {
    let store = conformance.Store.open("gc_reap");
    return store != null ? 1 : 0;
}

export function reenterTarget(): i32 {
    return 12345;
}

export function testReenterRefused(): i32 {
    let store = conformance.Store.open("reenter")!;
    let res = store.tryReenter();
    store.release();
    return res;
}

// --- Async conformance ---
let asyncMask: u32 = 0;
let asyncError: i32 = 0;
let asyncStore: conformance.Store? = null;

export function startAsyncConformance(): i32 {
    asyncMask = 0;
    asyncError = 0;
    let store = conformance.Store.open("async")!;
    asyncStore = store;
    store.setText("greet", "Async 😀");
    let big = new Uint8Array(1024);
    for (let i = 0; i < 1024; i++) {
        big[i] = <u8>((i * 7) & 0xff);
    }
    store.write("big", big);
    let bigStr = conformance.repeatText("Z😀", 300); // 900 code units = 1800 bytes
    store.setText("bigStr", bigStr);

    // Bit 0: Store.sync() -> true
    store.sync().andThen(
        (ok: bool): void => {
            if (ok) asyncMask |= 1;
            else asyncError = 101;
        },
        (_e: string): void => {
            asyncError = 102;
        },
    );

    // Bit 1: Store.loadText("greet") -> "Async 😀"
    store.loadText("greet").andThen(
        (s: string?): void => {
            if (s != null && s == "Async 😀") asyncMask |= 2;
            else asyncError = 103;
        },
        (_e: string): void => {
            asyncError = 104;
        },
    );

    // Bit 2: Store.loadText("missing") -> null
    store.loadText("missing").andThen(
        (s: string?): void => {
            if (s == null) asyncMask |= 4;
            else asyncError = 105;
        },
        (_e: string): void => {
            asyncError = 106;
        },
    );

    // Bit 3: Store.loadText("bigStr") -> 900 code units
    store.loadText("bigStr").andThen(
        (s: string?): void => {
            if (s != null && s.length == 900 && s.startsWith("Z😀")) asyncMask |= 8;
            else asyncError = 107;
        },
        (_e: string): void => {
            asyncError = 108;
        },
    );

    // Bit 4: Store.loadBytes("big") -> 1024 bytes
    store.loadBytes("big").andThen(
        (b: Uint8Array?): void => {
            if (b != null && b.length == 1024 && b[10] == 70 && b[1023] == <u8>((1023 * 7) & 0xff)) {
                asyncMask |= 16;
            } else {
                asyncError = 109;
            }
        },
        (_e: string): void => {
            asyncError = 110;
        },
    );

    // Bit 5: Store.failAsync("boom") -> rejects with "boom"
    store.failAsync("boom").andThen(
        (_v: i32): void => {
            asyncError = 111;
        },
        (err: string): void => {
            if (err == "boom") asyncMask |= 32;
            else asyncError = 112;
        },
    );

    // Bit 6: Free asyncHash(Uint8Array)
    let digits = new Uint8Array(9);
    for (let i = 0; i < 9; i++) {
        digits[i] = <u8>(49 + i);
    }
    conformance.asyncHash(digits).andThen(
        (h: u32): void => {
            if (h == 0xcbf43926) asyncMask |= 64;
            else asyncError = 113;
        },
        (_e: string): void => {
            asyncError = 114;
        },
    );

    // Bit 7: Free asyncEcho(string)
    conformance.asyncEcho("echo 😀").andThen(
        (s: string): void => {
            if (s == "echo: echo 😀") asyncMask |= 128;
            else asyncError = 115;
        },
        (_e: string): void => {
            asyncError = 116;
        },
    );

    // Bit 8: Deferred destroy: Store.open("deferred").sync() then release() immediately!
    let tmp = conformance.Store.open("deferred")!;
    tmp.sync().andThen(
        (ok: bool): void => {
            if (ok) asyncMask |= 256;
            else asyncError = 117;
        },
        (_e: string): void => {
            asyncError = 118;
        },
    );
    tmp.release();

    // Cancelled promise (must never set asyncError)
    let cancelled = store.loadText("cancel_me");
    cancelled.andThen(
        (_s: string?): void => {
            asyncError = 119;
        },
        (_e: string): void => {
            asyncError = 120;
        },
    );
    cancelled.cancel();

    return 1;
}

export function getAsyncMask(): u32 {
    return asyncMask;
}

export function getAsyncError(): i32 {
    return asyncError;
}

export function releaseAsyncStore(): void {
    let s = asyncStore;
    if (s != null) {
        asyncStore = null;
        s.release();
    }
}

// --- Benchmarks (Section 5: FFI vs Core Op) ---
let benchStore: conformance.Store? = null;
let benchBuf: Uint8Array? = null;

export function benchSetup(): i32 {
    let s = conformance.Store.open("bench")!;
    s.setNumber("k", 42.5);
    benchStore = s;
    let b = new Uint8Array(64);
    for (let i = 0; i < 64; i++) {
        b[i] = <u8>i;
    }
    benchBuf = b;
    return 1;
}

export function benchEmpty(iters: i32): i32 {
    let acc: i32 = 0;
    for (let i = 0; i < iters; i++) {
        acc += 1;
    }
    return acc;
}

export function benchCoreFeatures(iters: i32): u32 {
    let acc: u32 = 0;
    for (let i = 0; i < iters; i++) {
        acc += RtNative.features();
    }
    return acc;
}

export function benchCoreNow(iters: i32): f64 {
    let acc: f64 = 0.0;
    for (let i = 0; i < iters; i++) {
        acc += RtNative.now();
    }
    return acc;
}

export function benchFfiAdd(iters: i32): i32 {
    let acc: i32 = 0;
    for (let i = 0; i < iters; i++) {
        acc = conformance.add(acc, 1);
    }
    return acc;
}

export function benchFfiResourceMethod(iters: i32): f64 {
    let s = benchStore!;
    let acc: f64 = 0.0;
    for (let i = 0; i < iters; i++) {
        acc += s.getNumber("k", 0.0);
    }
    return acc;
}

export function benchFfiCrc32(iters: i32): u32 {
    let b = benchBuf!;
    let acc: u32 = 0;
    for (let i = 0; i < iters; i++) {
        acc ^= conformance.crc32(b);
    }
    return acc;
}

export function benchTeardown(): void {
    let s = benchStore;
    if (s != null) {
        benchStore = null;
        s.release();
    }
    benchBuf = null;
}

// --- Adversarial safety probes (must trap on both WAMR and Web) ---
export function attackForgedHandle(): f64 {
    let k = "k";
    return __attack.storeGetNumberRaw(0x00123456, changetype<usize>(k), 0.0);
}

export function attackWrongResourceType(): f64 {
    let tok = conformance.Token.create(7);
    let h = conformance.Token.__ffiHandle(tok, "attack");
    let k = "k";
    let res = __attack.storeGetNumberRaw(h, changetype<usize>(k), 0.0);
    tok.release();
    return res;
}

export function attackOobPointer(): u32 {
    return __attack.crc32Raw(0x7ffffff0);
}

export function attackCorruptViewHeader(): u32 {
    let raw = __rawAlloc(32);
    // Write rtSize = 99 (invalid; TypedArray view header must be 12) at raw + 4.
    store<u32>(raw + 4, 99);
    store<u32>(raw + 8, 0);
    store<u32>(raw + 12, raw + 8);
    store<u32>(raw + 16, 4);
    let res = __attack.crc32Raw(raw + 8);
    __rawFree(raw);
    return res;
}

// --- take(0) overflow slot isolation (must hold on both WAMR and Web) ---

function writeLeakSource(store: conformance.Store): void {
    let big = new Uint8Array(2048);
    for (let i = 0; i < 2048; i++) {
        big[i] = <u8>(i & 0xff);
    }
    store.write("leak", big);
}

// `readInto` with a buffer too small for the result: reports the size it
// needed and leaves nothing behind for take(0).
export function leakViaReadInto(): u32 {
    let store = conformance.Store.open("leak_into");
    if (store == null) return 0;
    writeLeakSource(store);
    let small = new Uint8Array(4);
    let n = store.readInto("leak", small);
    store.release();
    return n;
}

// A raw read whose result overflows and is never taken: the result stays in
// this module's slot, which no other module may read.
export function leakViaRawRead(): u32 {
    let store = conformance.Store.open("leak_raw");
    if (store == null) return 0;
    writeLeakSource(store);
    let key = "leak";
    let h = conformance.Store.__ffiHandle(store, "leak");
    let n = __attack.storeReadRaw(h, changetype<usize>(key), ffi.scratchPtr(), 4);
    return n;
}

// The host answers null for this count, which a `string` result does not
// allow: the call traps rather than reading as "".
export function repeatNull(): i32 {
    let text = conformance.repeatText("x", 0xFFFFFFFF);
    return text.length;
}

export function takeLeftover(): u32 {
    let buf = __rawAlloc(4096);
    let n = abi.rive_ffi_take(0, buf, 4096);
    __rawFree(buf);
    return n;
}

export function callAdd(): i32 {
    return conformance.add(1, 2);
}
