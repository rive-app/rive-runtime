// Runs the compiled conformance.wasm through rive_script_runner.mjs against
// the generated conformance_ffi.mjs JS binding, verifying sync, overflow,
// zero-alloc readInto, structs, enums, UTF-16 emoji, resources, GC reaping,
// deferred destroy, async resolve/reject/cancel, re-entrancy refusal, grants,
// zero librive calls on sync JS FFI, jobs and workers on a simulated pool
// thread, and measuring call latency.

import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { installRiveScripting } from '../../src/wasm/web/rive_script_runner.mjs';
import { testConformance } from './conformance_ffi.mjs';
import { simulateThread, until } from '../web_scripting/ffi_thread_sim.mjs';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const wasmBytes = fs.readFileSync(path.join(__dirname, 'conformance.wasm'));
const jobWasmBytes = fs.readFileSync(path.join(__dirname, 'conformance_job.wasm'));
const workerWasmBytes = fs.readFileSync(path.join(__dirname, 'conformance_worker.wasm'));

// Standard IEEE CRC-32 matching the C++ conformance implementation.
const kCrcTable = new Uint32Array(256);
for (let i = 0; i < 256; i++) {
    let c = i;
    for (let k = 0; k < 8; k++) {
        c = (c & 1) ? (0xedb88320 ^ (c >>> 1)) : (c >>> 1);
    }
    kCrcTable[i] = c >>> 0;
}
function crc32(bytes) {
    let c = 0xffffffff;
    for (let i = 0; i < bytes.length; i++) {
        c = kCrcTable[(c ^ bytes[i]) & 0xff] ^ (c >>> 8);
    }
    return (c ^ 0xffffffff) >>> 0;
}

// Build a minimal mock librive host for rive_script_runner.mjs; Module is
// the one the runner installs on, and bridge(primitives) any exports to add.
function createMockHost(Module = {}, bridge = null) {
    const heap = new ArrayBuffer(1024 * 1024);
    const heapU8 = new Uint8Array(heap);
    const heapF64 = new Float64Array(heap);
    let bump = 65536;
    let stackTop = 32768;
    const allocUtf8 = (str) => {
        const ptr = bump;
        for (let i = 0; i < str.length; i++) {
            heapU8[ptr + i] = str.charCodeAt(i) & 0xff;
        }
        heapU8[ptr + str.length] = 0;
        bump = (ptr + str.length + 8) & ~7;
        return ptr;
    };
    const utf8 = (ptr) => {
        let s = '';
        for (let i = ptr; heapU8[i] !== 0; i++) {
            s += String.fromCharCode(heapU8[i]);
        }
        return s;
    };
    const writeUtf8 = (str, ptr, cap) => {
        const n = Math.min(str.length, cap - 1);
        for (let i = 0; i < n; i++) {
            heapU8[ptr + i] = str.charCodeAt(i) & 0xff;
        }
        if (cap > 0) heapU8[ptr + n] = 0;
    };

    let nextWait = 1;
    const waits = new Map(); // token -> { vm, ready, status }
    const cancelledTokens = new Set();

    // Runner callbacks installed once runner exists.
    let runner = null;
    const exportsObj = {
        '_rive_web_vm_module_export': () => {},
        '_rive_web_vm_start_refusal': () => 0,
        '_rive_web_vm_start_fuel': () => 0,
        '_rive_web_vm_booting': () => {},
        '_rive_web_vm_frame_boundary': () => 0,
        '_rive_web_ffi_mint_wait': (vm) => {
            const token = nextWait++;
            waits.set(token, { vm, ready: false, status: 0 });
            return token;
        },
        '_rive_web_ffi_settle_wait': (vm, token, status) => {
            const w = waits.get(token);
            if (w && w.vm === vm) {
                w.ready = true;
                w.status = status;
            }
        },
    };

    let libriveHostCalls = 0;
    const hostCall = (index) => {
        // Provide minimal no-op host calls for rive_rt_v1.error / cancel_wait etc.
        return (...args) => {
            libriveHostCalls++;
            return 0;
        };
    };

    runner = installRiveScripting(Module);
    const primitives = {
        exports: exportsObj,
        hostCall,
        heapU8: () => heapU8,
        heapF64: () => heapF64,
        stackSave: () => stackTop,
        stackAlloc: (n) => {
            const p = stackTop;
            stackTop = (stackTop + n + 7) & ~7;
            return p;
        },
        stackRestore: (m) => {
            stackTop = m;
        },
        malloc: (n) => {
            const p = bump;
            bump = (bump + n + 7) & ~7;
            return p;
        },
        free: () => {},
        utf8,
        writeUtf8,
        memory: () => ({ buffer: heap }),
        processorEvent: () => {},
        laneLog: () => {},
        laneFail: () => {},
        laneStop: () => null,
        pageOrigin: 0,
    };
    if (bridge !== null) {
        Object.assign(exportsObj, bridge(primitives));
    }
    runner.attach(primitives);

    const callExport = (vm, name, args = []) => {
        const namePtr = allocUtf8(name);
        const argvPtr = bump;
        bump += Math.max(8, args.length * 8);
        for (let i = 0; i < args.length; i++) {
            heapF64[(argvPtr >> 3) + i] = args[i];
        }
        const resPtr = bump;
        bump += 8;
        const trapPtr = bump;
        bump += 256;
        const outcome = runner.call(vm, namePtr, args.length, argvPtr, resPtr, trapPtr, 256);
        return {
            outcome,
            result: heapF64[resPtr >> 3],
            trap: outcome !== 0 ? utf8(trapPtr) : '',
        };
    };

    const pollWaits = (vm, L) => {
        let delivered = 0;
        for (const [token, w] of [...waits.entries()]) {
            if (w.vm === vm && w.ready) {
                waits.delete(token);
                const r = callExport(vm, 'host_lane_wake', [L, token, w.status]);
                runner.ffiFinishWake(vm, token);
                assert.equal(r.outcome, 0, 'host_lane_wake trapped: ' + r.trap);
                delivered++;
            }
        }
        return delivered;
    };

    return {
        runner,
        callExport,
        pollWaits,
        waits,
        cancelledTokens,
        getHostCalls: () => libriveHostCalls,
        resetHostCalls: () => {
            libriveHostCalls = 0;
        },
    };
}

// The page and one of its pool threads, whose runner loads the extension
// from its moduleUrl.
let threadHost = null;
const workerOfLane = new Map();
const sim = simulateThread({
    importModule: async (url) => {
        assert.equal(url, 'mem://test/conformance_ffi.mjs');
        return { 'default': (where) => testConformance(implFor(where)) };
    },
    onWorkerSettle: (lane, token, status) => {
        setTimeout(() => {
            const error = threadHost.runner.workerWake(workerOfLane.get(lane), token, status);
            assert.equal(error, null);
        }, 0);
    },
});
const host = createMockHost({}, sim.bridge);
threadHost = createMockHost(sim.threadModule, sim.bridge);
const { runner, callExport, pollWaits } = host;

// Track lifecycle counters to verify GC reaping and deferred destroy!
const destroyedStores = [];
let destroyedTokens = 0;
let activeVmForReenter = 0;
const pendingAsyncResolvers = [];

// Async calls by thread: a worker's run on the page, as natively on the
// VM's thread.
const asyncCalls = { page: 0, thread: 0 };
const pageImpl = {
    Store: {
        open(name) {
            if (name === '') return null;
            return {
                name,
                numbers: new Map(),
                texts: new Map(),
                bytes: new Map(),
            };
        },
        getNumber(store, key, fallback) {
            return store.numbers.has(key) ? store.numbers.get(key) : fallback;
        },
        setNumber(store, key, value) {
            store.numbers.set(key, value);
            return true;
        },
        getText(store, key) {
            return store.texts.has(key) ? store.texts.get(key) : null;
        },
        setText(store, key, value) {
            store.texts.set(key, value);
            return true;
        },
        read(store, key) {
            return store.bytes.has(key) ? store.bytes.get(key) : null;
        },
        write(store, key, data) {
            store.bytes.set(key, data.slice());
            return true;
        },
        sumF32(_store, values) {
            let sum = 0;
            for (let i = 0; i < values.length; i++) sum += values[i];
            return sum;
        },
        sumStatic(_store, values) {
            let sum = 0;
            for (let i = 0; i < values.length; i++) sum = (sum + values[i]) | 0;
            return sum;
        },
        transformPoint(_store, pt) {
            return {
                x: pt.x * 2.0,
                y: pt.y * 2.0,
                tag: (pt.tag + 1) & 0xffff,
                flag: !pt.flag,
                mode: pt.mode === 1 ? 2 : 1,
            };
        },
        sync(store) {
            if (store.name === 'deferred') {
                return new Promise((resolve) => {
                    pendingAsyncResolvers.push(() => resolve(true));
                });
            }
            return Promise.resolve(true);
        },
        loadText(store, key) {
            if (key === 'cancel_me') {
                return new Promise((resolve) => {
                    pendingAsyncResolvers.push(() => resolve('should_not_arrive'));
                });
            }
            return Promise.resolve(store.texts.has(key) ? store.texts.get(key) : null);
        },
        loadBytes(store, key) {
            return Promise.resolve(store.bytes.has(key) ? store.bytes.get(key) : null);
        },
        failAsync(_store, msg) {
            return Promise.reject(new Error(msg));
        },
        tryReenter(_store) {
            // Attempt to re-enter the VM while inside an FFI call; MUST be refused!
            const r = callExport(activeVmForReenter, 'reenterTarget', []);
            return r.outcome === 0 ? r.result : 0;
        },
        destroy(store) {
            destroyedStores.push(store.name);
        },
    },
    Token: {
        create(id) {
            return { id };
        },
        value(tok) {
            return tok.id;
        },
        destroy() {
            destroyedTokens++;
        },
    },
    add(a, b) {
        return (a + b) | 0;
    },
    crc32(bytes) {
        return crc32(bytes);
    },
    sumBuffer(buf) {
        let s = 0;
        for (let i = 0; i < buf.length; i++) s = (s + buf[i]) >>> 0;
        return s;
    },
    repeatText(unit, count) {
        return unit.repeat(count);
    },
    asyncHash(bytes) {
        asyncCalls.page++;
        return Promise.resolve(crc32(bytes));
    },
    asyncEcho(text) {
        asyncCalls.page++;
        return Promise.resolve('echo: ' + text);
    },
};
function implFor(where) {
    if (where === 'page') {
        return pageImpl;
    }
    return {
        ...pageImpl,
        asyncHash() {
            asyncCalls.thread++;
            return Promise.reject(new Error('ran on the pool thread'));
        },
        asyncEcho() {
            asyncCalls.thread++;
            return Promise.reject(new Error('ran on the pool thread'));
        },
    };
}
const ext = testConformance(implFor('page'));
// How pool threads make it: the module's default export, given 'thread'.
ext['moduleUrl'] = 'mem://test/conformance_ffi.mjs';
ext['moduleArgs'] = ['thread'];

assert.equal(runner.registerExtension(ext), true);
assert.equal(runner.registerExtension(ext), false, 'duplicate extension must be refused');

const grantSet = runner.createGrantSet(['test.conformance']);
assert.ok(grantSet > 0);

// --- 1. Granted VM conformance ---
const vmGranted = 101;
activeVmForReenter = vmGranted;
runner.register(vmGranted, wasmBytes, grantSet);
await runner.prepare();
assert.equal(runner.start(vmGranted), null);

const L = callExport(vmGranted, 'host_newstate', []).result;
assert.ok(L !== 0);

// Top-level start ran with grants attached!
assert.equal(callExport(vmGranted, 'getTopHas').result, 1);
assert.equal(callExport(vmGranted, 'getTopAdd').result, 42);
assert.equal(callExport(vmGranted, 'checkHas', [1]).result, 1);

// Sync conformance must pass AND incur ZERO librive host calls!
runner.countHostCalls(true);
host.resetHostCalls();
const syncRes = callExport(vmGranted, 'runSyncConformance');
assert.equal(syncRes.outcome, 0, 'runSyncConformance trapped: ' + syncRes.trap);
assert.equal(syncRes.result, 0, 'runSyncConformance failed at step ' + syncRes.result);
assert.equal(runner.hostCallCounts().hostCalls, 0, 'sync JS FFI must not enter librive');
assert.equal(host.getHostCalls(), 0, 'sync JS FFI must make 0 librive calls');
assert.ok(destroyedStores.includes('main'));
assert.equal(destroyedTokens, 1);

// Released handle caught in binding naming Store.getNumber
const relRes = callExport(vmGranted, 'testReleasedHandleTraps');
assert.equal(relRes.outcome, 2, 'released handle must trap');

// Frame GC reaping forgotten resource
assert.equal(callExport(vmGranted, 'testGcReapAlloc').result, 1);
assert.ok(!destroyedStores.includes('gc_reap'));
assert.equal(callExport(vmGranted, '__riveFrameMinor').outcome, 0);
assert.equal(callExport(vmGranted, '__riveFrameRelease').outcome, 0);
assert.ok(destroyedStores.includes('gc_reap'), 'frame GC must reap unreferenced FFI resource');

// In-call re-entrancy refusal
const reenterRes = callExport(vmGranted, 'testReenterRefused');
assert.equal(reenterRes.outcome, 0, reenterRes.trap);
assert.equal(reenterRes.result, 0, 're-entering VM during FFI call must be refused');

// Adversarial safety probes (forged handle, wrong resource type, OOB pointer, corrupt header)
assert.equal(callExport(vmGranted, 'attackForgedHandle').outcome, 2, 'forged handle must trap');
assert.equal(callExport(vmGranted, 'attackWrongResourceType').outcome, 2, 'wrong resource type must trap');
assert.equal(callExport(vmGranted, 'attackOobPointer').outcome, 2, 'OOB pointer must trap');
assert.equal(callExport(vmGranted, 'attackCorruptViewHeader').outcome, 2, 'corrupt view header must trap');

// Async conformance + deferred destroy + cancellation
assert.equal(callExport(vmGranted, 'startAsyncConformance').result, 1);
// Wait for immediate promises (bits 0..7) to microtask-settle
await new Promise((r) => setTimeout(r, 10));
pollWaits(vmGranted, L);
// 'deferred' store MUST NOT be destroyed yet while its sync() is unsettled!
assert.ok(!destroyedStores.includes('deferred'), 'deferred destroy must wait for unsettled sync()');
assert.equal(callExport(vmGranted, 'getAsyncError').result, 0);
assert.equal(callExport(vmGranted, 'getAsyncMask').result, 0xff);

// Now settle deferred sync() (and the cancelled wait)
for (const fn of pendingAsyncResolvers.splice(0)) fn();
await new Promise((r) => setTimeout(r, 10));
pollWaits(vmGranted, L);
assert.equal(callExport(vmGranted, 'getAsyncError').result, 0);
assert.equal(callExport(vmGranted, 'getAsyncMask').result, 0x1ff, 'all 9 async checks must pass');
assert.ok(destroyedStores.includes('deferred'), 'deferred store must be destroyed once sync() settled');

callExport(vmGranted, 'releaseAsyncStore');
assert.ok(destroyedStores.includes('async'));

// --- 2. Ungranted VM isolation ---
const vmUngranted = 202;
runner.register(vmUngranted, wasmBytes, 0);
await runner.prepare();
assert.equal(runner.start(vmUngranted), null);
assert.equal(callExport(vmUngranted, 'getTopHas').result, 0);
assert.equal(callExport(vmUngranted, 'getTopAdd').result, -1);
assert.equal(callExport(vmUngranted, 'checkHas', [0]).result, 1);
const ungrantedCall = callExport(vmUngranted, 'callUngranted');
assert.equal(ungrantedCall.outcome, 2, 'ungranted FFI call must trap');
assert.equal(ungrantedCall.trap, 'test.conformance.add: extension is not granted to this file');

// --- 2b. The take(0) overflow slot belongs to the module that filled it ---
assert.equal(callExport(vmGranted, 'leakViaReadInto').result, 2048);
assert.equal(callExport(vmGranted, 'takeLeftover').result, 0, 'readInto must not stash');
assert.equal(callExport(vmGranted, 'leakViaRawRead').result, 2048);
assert.equal(callExport(vmUngranted, 'takeLeftover').result, 0, 'another file must not read the slot');
assert.equal(callExport(vmGranted, 'takeLeftover').result, 2048, 'the owner still reads its slot');
callExport(vmGranted, 'leakViaRawRead');
assert.equal(callExport(vmGranted, 'callAdd').result, 3);
assert.equal(callExport(vmGranted, 'takeLeftover').result, 0, 'the next FFI call clears the slot');
runner.release(vmUngranted);

// --- 3. Web (V8 / Node) Benchmark: FFI vs Core Op ---
callExport(vmGranted, 'benchSetup');
const ITERS = 200000;
function benchNs(exportName) {
    // Warmup
    callExport(vmGranted, exportName, [5000]);
    let best = Infinity;
    for (let r = 0; r < 10; r++) {
        const t0 = process.hrtime.bigint();
        callExport(vmGranted, exportName, [ITERS]);
        const dt = Number(process.hrtime.bigint() - t0);
        if (dt < best) best = dt;
    }
    return best / ITERS;
}
const emptyNs = benchNs('benchEmpty');
const coreFeatNs = benchNs('benchCoreFeatures') - emptyNs;
const coreNowNs = benchNs('benchCoreNow') - emptyNs;
const ffiAddNs = benchNs('benchFfiAdd') - emptyNs;
const ffiResNs = benchNs('benchFfiResourceMethod') - emptyNs;
const ffiCrcNs = benchNs('benchFfiCrc32') - emptyNs;
callExport(vmGranted, 'benchTeardown');

// --- 4. Jobs and workers on a pool thread ---
// Idle threads load the extension as the page attaches them.
runner.attachThreads(() => [sim.worker], () => null, () => [sim.worker], () => {});
await runner.prepare();
const thread = threadHost.runner;
const job = thread.runJob(
    1, 900, () => jobWasmBytes, 0, new Uint8Array(0), () => 0, 256, grantSet);
assert.equal(job.ok, true, job.error);
// Send-encoded i32(1) ends in the i32 value 1.
assert.ok(job.output.byteLength >= 4);
assert.equal(
    new DataView(job.output.buffer, job.output.byteOffset + job.output.byteLength - 4, 4)
        .getInt32(0, true),
    1,
    'the job passed its checks on the pool thread'
);
const deniedJob = thread.runJob(
    2, 900, () => jobWasmBytes, 0, new Uint8Array(0), () => 0, 256, 0);
assert.equal(deniedJob.ok, false);
assert.match(deniedJob.error, /not granted/);

let workerResult = null;
let nextToken = 5000;
const workerStarted = thread.workerStart(
    3, 901, () => workerWasmBytes, 0, new Uint8Array(0),
    {
        ffiMintWait: () => nextToken++,
        ffiSettleWait: () => assert.fail('a pool thread worker settles through librive'),
        wait: () => 0,
        stopping: () => 0,
        finished: (ok, bytes) => {
            assert.equal(ok, 1);
            workerResult = bytes.slice();
        },
    },
    grantSet);
assert.equal(workerStarted.ok, true, workerStarted.error);
workerOfLane.set(3, workerStarted.id);
const pageAsyncBefore = asyncCalls.page;
await until(() => workerResult !== null, 'the conformance worker to finish');
let workerAscii = '';
for (let i = 0; i + 1 < workerResult.length; i += 2) {
    if (workerResult[i + 1] === 0 && workerResult[i] >= 32 && workerResult[i] < 127) {
        workerAscii += String.fromCharCode(workerResult[i]);
    }
}
assert.ok(workerAscii.includes('1:42:eq:echo: worker '), workerAscii);
assert.equal(asyncCalls.page - pageAsyncBefore, 2, "the worker's async calls ran on the page");
assert.equal(asyncCalls.thread, 0);
thread.workerEnd(workerStarted.id);

runner.release(vmGranted);
runner.releaseGrantSet(grantSet);

console.log('conformance JS/Web PASS');
console.log(
    `Web/Node benchmark (ns/call above empty loop): ` +
        `core.features=${coreFeatNs.toFixed(1)} ` +
        `core.now=${coreNowNs.toFixed(1)} ` +
        `ffi.add=${ffiAddNs.toFixed(1)} ` +
        `ffi.getNumber=${ffiResNs.toFixed(1)} ` +
        `ffi.crc32(64B)=${ffiCrcNs.toFixed(1)}`
);
