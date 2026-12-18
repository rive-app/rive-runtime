// Checks the page side of the browser lane without librive.
//   node web_host_test.mjs
import assert from 'assert';
import {
    bindRiveHostCalls,
    createRiveModuleImports,
} from '../../src/wasm/web/rive_module_imports.mjs';
import { riveScriptingTools } from '../../src/wasm/web/rive_module_tools_imports.mjs';
import {
    createProcessorMixer,
    enterLane,
    instantiateLane,
    startProcessorLane,
} from '../../src/wasm/web/rive_lane.mjs';
import {
    kLaneEntryPrefixes,
    kProcessorInitMs,
    kProcessorInitOverran,
    kProcessorNode,
    kProcessorOverran,
    processorBlockBudgetMs,
} from '../../src/wasm/web/rive_lane_imports.mjs';
import {
    importMemory,
    installRiveScripting,
    kRemoteAnswered,
    kRemoteRefusal,
    kRemoteTextBytes,
    kRemoteWords,
} from '../../src/wasm/web/rive_script_runner.mjs';
import {
    kHoldBlocks,
    kHoldEnded,
    kHoldEnding,
    kHoldStarting,
    kHoldToken,
    kHoldWords,
    kLaneFirstToken,
    kLaneIdle,
    kPageRingAhead,
    kPageRingRead,
    kPageRingSamples,
    kPageRingWritten,
    kTableLanes,
} from '../../src/wasm/web/rive_shared_layout.mjs';
import { readFileSync } from 'fs';
import { installNrdpMock } from './nrdp_mock.mjs';

function leb(value) {
    const out = [];
    do {
        const byte = value & 0x7f;
        value >>>= 7;
        out.push(value ? byte | 0x80 : byte);
    } while (value);
    return out;
}

const bytesOf = (text) => Array.from(text, (c) => c.charCodeAt(0));
const section = (id, body) => [id, ...leb(body.length), ...body];
const vector = (items) => [...leb(items.length), ...items.flat()];
const named = (text) => [...leb(text.length), ...bytesOf(text)];
const moduleOf = (...sections) =>
    new Uint8Array([0x00, 0x61, 0x73, 0x6d, 1, 0, 0, 0, ...sections.flat()]);
const custom = (name, payload) => section(0, [...named(name), ...payload]);

// A wasm i32 arrives in JS signed, so a u32 length of 2^32 - 1 is -1.
{
    let staged = 0;
    const host = {
        calls: { rive_shared_region_write: () => 1 },
        heapU8: () => new Uint8Array(1024),
        stackSave: () => 0,
        stackAlloc: () => (staged++, 16),
        stackRestore: () => {},
        malloc: () => (staged++, 16),
        free: () => {},
    };
    const memory = { buffer: new ArrayBuffer(65536) };
    const shared = createRiveModuleImports(host, () => memory)['rive_shared_v1'];
    assert.throws(() => shared['region_write'](1, 0, 8, -1), RangeError);
    assert.throws(() => shared['region_write'](1, 0, -8, 4), RangeError);
    assert.equal(staged, 0, 'nothing staged for a refused range');
    assert.equal(shared['region_write'](1, 0, 8, 4), 1);
    assert.equal(staged, 1);
    // A string whose length runs past memory traps as on WAMR.
    new DataView(memory.buffer).setUint32(60, 65536, true);
    const env = createRiveModuleImports(host, () => memory)['env'];
    assert.throws(() => env['console.log'](64), /out of bounds memory access/);
}

// A lane needs only the shared namespace, so only its host calls are bound.
{
    let all = 0;
    bindRiveHostCalls(() => (all++, () => 0), { vm: 1, raised: null });
    let bound = 0;
    const calls = bindRiveHostCalls(() => (bound++, () => 0), { vm: 1, raised: null },
        'rive_shared_v1');
    assert.ok(bound > 0 && bound < all, `bound ${bound} of ${all}`);
    assert.equal(typeof calls.rive_shared_region_write, 'function');
    assert.equal(calls.rive_console, false);
    const imports = createRiveModuleImports({ calls }, () => null, 'rive_shared_v1');
    assert.equal(typeof imports['rive_shared_v1']['atomic_load'], 'function');
    assert.equal(imports['rive_rt_v1'], false);
}

// The editor's ops live in a file of their own, so a runtime's glue has none
// of them, and a build with tools runs them through the same staging.
{
    const heap = new Uint8Array(1024);
    const memory = { buffer: new ArrayBuffer(65536) };
    const ctx = { vm: 7, raised: null };
    // librive answers an id as its two halves, where it is pointed.
    const hostCall = () => (vm, client, object, key, out) => {
        new Uint32Array(heap.buffer, out, 2).set([vm, object]);
        return 1;
    };
    const host = (calls, tools) => ({
        calls,
        tools,
        heapU8: () => heap,
        stackSave: () => 0,
        stackAlloc: () => 16,
        stackRestore: () => {},
    });
    const plain = createRiveModuleImports(
        host(bindRiveHostCalls(hostCall, ctx)), () => memory);
    assert.equal(plain['rive_core_v1'], undefined);
    assert.equal(plain['rive_editor_v1'], undefined);

    const calls = bindRiveHostCalls(hostCall, ctx, null, riveScriptingTools);
    const imports = createRiveModuleImports(
        host(calls, riveScriptingTools), () => memory);
    assert.equal(typeof imports['rive_editor_v1']['input_bytes'], 'function');
    assert.equal(imports['rive_core_v1']['get_id'](0, 9, 5, 128, 2), 1);
    assert.deepEqual([...new Uint32Array(memory.buffer, 128, 2)], [7, 9]);

    // A lane binds none of them, and a host built without them traps when
    // one is called.
    const lane = bindRiveHostCalls(hostCall, ctx, 'rive_shared_v1', riveScriptingTools);
    assert.equal(lane.rive_core_type_of, false);
    const lacking = bindRiveHostCalls(() => undefined, ctx, null, riveScriptingTools);
    assert.throws(() => lacking.rive_core_type_of(0, 9),
        /unlinked import function rive_core_v1.type_of/);
}

// An engine without relaxed SIMD validates only the main module, so the page
// reads the lane sections, past a custom section whose name would overflow
// a spread into String.fromCharCode. The lane's code is a relaxed madd.
{
    const lane = moduleOf(
        section(1, vector([[0x60, 0, 0]])),
        section(3, vector([[0]])),
        section(10, vector([[5, 0, 0xfd, 0x85, 0x02, 0x0b]]))
    );
    const Module = {
        riveScriptingValidate: (bytes) =>
            !(bytes.length < 100 && bytes.includes(0x80)) &&
            !(bytes.length === lane.length && bytes[0] === lane[0]),
    };
    const runner = installRiveScripting(Module);
    const long = 'x'.repeat(1 << 20);
    runner.register(1, moduleOf(custom(long, []), custom('rive.audio', lane)));
    assert.match(runner.start(1), /lacks WebAssembly relaxed SIMD/);
}

// A parallel module's shared memory becomes an import the runner fills: shared
// and set aside no larger than 2 GiB where threads can share it, halved while
// the engine refuses, unshared without isolation, and no other module changes.
{
    const parallel = (flags, maximum) =>
        moduleOf(
            section(1, vector([[0x60, 0, 1, 0x7f]])),
            section(2, vector([[...named('rive_parallel_v1'), ...named('size'), 0, 0]])),
            section(5, vector([[flags, 1, ...(flags & 1 ? leb(maximum) : [])]])),
            section(7, vector([[...named('memory'), 2, 0]]))
        );
    const Real = WebAssembly.Memory;
    const made = [];
    let refuseAbove = Infinity;
    WebAssembly.Memory = function (descriptor) {
        made.push(descriptor);
        if (descriptor.shared && descriptor.maximum > refuseAbove) {
            throw new RangeError('could not set aside the memory');
        }
        return new Real(descriptor);
    };
    const run = (bytes) => {
        const out = importMemory(bytes);
        const instance = new WebAssembly.Instance(new WebAssembly.Module(out.bytes), {
            rive_parallel_v1: { size: () => 1, memory: out.memory },
        });
        assert.equal(instance.exports.memory, out.memory);
        return out;
    };
    try {
        const shared = run(parallel(3, 65536));
        assert.ok(shared.memory.buffer instanceof SharedArrayBuffer);
        assert.deepEqual(made.at(-1), { initial: 1, maximum: 32768, shared: true });
        // wasmMaxPages caps it lower, and the engine's refusals halve it.
        run(parallel(3, 300));
        assert.equal(made.at(-1).maximum, 300);
        refuseAbove = 4096;
        made.length = 0;
        run(parallel(3, 65536));
        assert.deepEqual(made.map((d) => d.maximum), [32768, 16384, 8192, 4096]);
        refuseAbove = Infinity;
        globalThis.crossOriginIsolated = false;
        const unshared = run(parallel(3, 65536));
        assert.ok(!(unshared.memory.buffer instanceof SharedArrayBuffer));
        assert.deepEqual(made.at(-1), { initial: 1, maximum: 65536 });
        // A module whose memory is not shared is left as it was.
        const plain = parallel(1, 300);
        assert.equal(importMemory(plain).bytes, plain);
        assert.equal(importMemory(plain).memory, null);
    } finally {
        WebAssembly.Memory = Real;
        delete globalThis.crossOriginIsolated;
    }
}

// A job lane module with a start function, its result words [at, length] at
// 16, and the bytes librive hands over for it once its start is lifted.
function jobModule(at, length, lifted) {
    const exports = [
        [...named('memory'), 2, 0],
        [...named('__rive_lane_alloc'), 0, 0],
        [...named('__rive_job_0'), 0, 1],
    ];
    const words = [...new Uint8Array(Uint32Array.of(at, length).buffer)];
    return moduleOf(
        section(1, vector([[0x60, 1, 0x7f, 1, 0x7f], [0x60, 2, 0x7f, 0x7f, 1, 0x7f], [0x60, 0, 0]])),
        section(3, vector([[0], [1], [2]])),
        section(5, vector([[0x00, 1]])),
        section(7, vector(lifted ? [...exports, [...named('__riveLiftedStart'), 0, 2]] : exports)),
        lifted ? [] : section(8, [2]),
        section(10, vector([[5, 0, 0x41, 0x80, 0x08, 0x0b], [4, 0, 0x41, 16, 0x0b], [2, 0, 0x0b]])),
        section(11, vector([[0, 0x41, 16, 0x0b, ...leb(words.length), ...words]]))
    );
}

function pageHost() {
    return {
        hostCall: () => () => 0,
        heapU8: () => new Uint8Array(64),
        stackSave: () => 0,
        stackAlloc: () => 0,
        stackRestore: () => {},
        exports: {
            _rive_web_vm_booting: () => {},
            _rive_web_vm_start_fuel: () => 0,
            _rive_web_vm_start_refusal: () => 0,
        },
        laneLog: () => {},
    };
}

async function compilesDuring(run) {
    const { compile, Module } = WebAssembly;
    let compiles = 0;
    WebAssembly.compile = (bytes) => (compiles++, compile(bytes));
    WebAssembly.Module = new Proxy(Module, {
        construct: (target, args) => (compiles++, new target(...args)),
    });
    try {
        await run();
    } finally {
        WebAssembly.compile = compile;
        WebAssembly.Module = Module;
    }
    return compiles;
}

// How many modules this thread compiles while a job of the lane module runs.
const compilesRunningJob = (runner) =>
    compilesDuring(() => {
        const ran = runner['runJob'](1, 9, () => jobModule(0, 0, true), 0, new Uint8Array(0), () => 0);
        assert.equal(ran.ok, true, ran.error);
    });

// A job lane prepare() compiled is reused when librive starts it, so no
// thread compiles it again on its own.
{
    const runner = installRiveScripting({});
    runner.attach(pageHost());
    runner.register(1, moduleOf(custom('rive.jobs', [...jobModule(0, 0, false)])));
    assert.deepEqual(await runner.prepare(), [undefined]);
    assert.equal(await compilesRunningJob(runner), 0, 'the prepared lane module is reused');
}

// A start without prepare() compiles the lane module too, once, and hands it
// to the idle threads as prepare() does.
{
    const runner = installRiveScripting({});
    runner.attach(pageHost());
    const posted = [];
    runner.attachThreads(() => [{ postMessage: (message) => posted.push(message['riveLane']) }]);
    runner.register(1, moduleOf(custom('rive.jobs', [...jobModule(0, 0, false)])));
    assert.equal(runner.start(1), null);
    assert.equal(posted.length, 1);
    assert.ok(posted[0]['module'] instanceof WebAssembly.Module);
    assert.deepEqual(posted[0]['bytes'], jobModule(0, 0, true));
    assert.equal(await compilesRunningJob(runner), 0, 'the lane module start compiled is reused');
    // A second file carrying the same lane module neither compiles nor posts.
    runner.register(2, moduleOf(custom('rive.jobs', [...jobModule(0, 0, false)])));
    assert.equal(runner.start(2), null);
    assert.equal(posted.length, 1);
}

// A module the host refuses compiles none of its lane sections and hands none
// to the threads, whether prepare() or a start meets it first.
for (const prepared of [true, false]) {
    const runner = installRiveScripting({});
    runner.attach({
        ...pageHost(),
        utf8: () => 'refused',
        exports: { ...pageHost().exports, _rive_web_vm_start_refusal: () => 1 },
    });
    const posted = [];
    runner.attachThreads(() => [{ postMessage: (message) => posted.push(message) }]);
    runner.register(1, moduleOf(custom('rive.jobs', [...jobModule(0, 0, false)])));
    const compiles = await compilesDuring(async () => {
        if (prepared) {
            await runner.prepare();
        }
        assert.equal(runner.start(1), 'refused');
    });
    assert.equal(compiles, 1, `prepared ${prepared}: only the main module compiles`);
    assert.deepEqual(posted, []);
}

// A main module whose start asks the host for its job threads, then traps if
// told to, and whose probe export answers 7.
function startingModule(traps) {
    return moduleOf(
        section(1, vector([[0x60, 0, 0], [0x60, 0, 1, 0x7f]])),
        section(2, vector([[...named('rive_jobs_v1'), ...named('threads'), 0, 1]])),
        section(3, vector([[0], [1]])),
        section(5, vector([[0x00, 1]])),
        section(7, vector([[...named('memory'), 2, 0], [...named('probe'), 0, 2]])),
        section(8, [1]),
        section(10, vector([
            [traps ? 6 : 5, 0, 0x10, 0, 0x1a, ...(traps ? [0x00] : []), 0x0b],
            [4, 0, 0x41, 7, 0x0b],
        ]))
    );
}

// A host call made while a module starts reaches its exports, as a wait in a
// top level moves fuel on through one. A start that trapped leaves none.
{
    const kOk = 0;
    const kMissing = 1;
    const runner = installRiveScripting({});
    const result = new Float64Array(1);
    const probe = (vm) => runner.call(vm, 0, 0, 0, 0, 0, 0);
    const outcomes = [];
    runner.attach({
        ...pageHost(),
        hostCall: () => (vm) => outcomes.push(probe(vm)),
        utf8: () => 'probe',
        heapF64: () => result,
        writeUtf8: () => {},
        exports: { ...pageHost().exports, _rive_web_vm_module_export: () => {} },
    });
    runner.register(1, startingModule(false));
    assert.equal(runner.start(1), null);
    runner.register(2, startingModule(true));
    assert.match(runner.start(2), /unreachable/);
    assert.deepEqual([...outcomes, result[0], probe(2)], [kOk, kOk, 7, kMissing]);
}

// An empty result may point anywhere, as librive never reads it.
{
    const runner = installRiveScripting({});
    runner.attach(pageHost());
    const ran = runner['runJob'](1, 10, () => jobModule(1 << 20, 0, true), 0, new Uint8Array(0),
        () => 0);
    assert.equal(ran.ok, true, ran.error);
    assert.equal(ran.output.length, 0);
}

// A job lane module whose job counts its runs in memory and answers the
// count, and whose reset, when it has one, zeroes it.
function countingJobModule(resets) {
    const exports = [
        [...named('memory'), 2, 0],
        [...named('__rive_lane_alloc'), 0, 0],
        [...named('__rive_job_0'), 0, 1],
        ...(resets ? [[...named('__riveLaneReset'), 0, 2]] : []),
    ];
    const words = [...new Uint8Array(Uint32Array.of(32, 4).buffer)];
    return moduleOf(
        section(1, vector([[0x60, 1, 0x7f, 1, 0x7f], [0x60, 2, 0x7f, 0x7f, 1, 0x7f], [0x60, 0, 0]])),
        section(3, vector([[0], [1], [2]])),
        section(5, vector([[0x00, 1]])),
        section(7, vector(exports)),
        section(10, vector([
            [5, 0, 0x41, 0x80, 0x08, 0x0b],
            [17, 0, 0x41, 32, 0x41, 32, 0x28, 2, 0, 0x41, 1, 0x6a, 0x36, 2, 0, 0x41, 16, 0x0b],
            [9, 0, 0x41, 32, 0x41, 0, 0x36, 2, 0, 0x0b],
        ])),
        section(11, vector([[0, 0x41, 16, 0x0b, ...leb(words.length), ...words]]))
    );
}

// A job leaves its instance for the next on its thread, which resets it
// first. A stopped job leaves none, nor does a module without a reset or a
// host whose reuse cap is 0 pages.
{
    const runner = installRiveScripting({});
    runner.attach(pageHost());
    const Instance = WebAssembly.Instance;
    let instances = 0;
    WebAssembly.Instance = new Proxy(Instance, {
        construct: (target, args) => (instances++, new target(...args)),
    });
    try {
        const count = (id, resets, cancelled = () => 0, reuseMaxPages = 256) => {
            const ran = runner['runJob'](1, id, () => countingJobModule(resets), 0,
                new Uint8Array(0), cancelled, reuseMaxPages);
            assert.equal(ran.ok, true, ran.error);
            return new Uint32Array(ran.output.slice().buffer)[0];
        };
        assert.deepEqual([count(20, true), count(20, true), count(20, true)], [1, 1, 1]);
        assert.equal(instances, 1, 'jobs reuse the instance');
        count(20, true, () => 1);
        assert.equal(count(20, true), 1);
        assert.equal(instances, 2, 'a stopped job leaves no instance');
        instances = 0;
        assert.deepEqual([count(21, false), count(21, false)], [1, 1]);
        assert.equal(instances, 2, 'a module without a reset starts anew');
        instances = 0;
        // The first takes the instance the last run of 20 left.
        const none = () => count(20, true, () => 0, 0);
        assert.deepEqual([none(), none(), none()], [1, 1, 1]);
        assert.equal(instances, 2, 'a cap of 0 pages keeps no instance');
    } finally {
        WebAssembly.Instance = Instance;
    }
}

// A metered job lane module with a reset: job 0 returns at once, and job 1
// runs its fuel check until the check throws.
function meteredJobModule() {
    return moduleOf(
        section(1, vector([[0x60, 0, 0], [0x60, 1, 0x7f, 1, 0x7f], [0x60, 2, 0x7f, 0x7f, 1, 0x7f]])),
        section(2, vector([[...named('rive_lane_v1'), ...named('fuel_check'), 0, 0]])),
        section(3, vector([[1], [2], [2], [0]])),
        section(5, vector([[0x00, 1]])),
        section(7, vector([
            [...named('memory'), 2, 0],
            [...named('__rive_lane_alloc'), 0, 1],
            [...named('__rive_job_0'), 0, 2],
            [...named('__rive_job_1'), 0, 3],
            [...named('__riveLaneReset'), 0, 4],
        ])),
        section(10, vector([
            [5, 0, 0x41, 0x80, 0x08, 0x0b],
            [4, 0, 0x41, 16, 0x0b],
            [10, 0, 0x03, 0x40, 0x10, 0, 0x0c, 0, 0x0b, 0x00, 0x0b],
            [2, 0, 0x0b],
        ]))
    );
}

// A job's fuel check throws what librive answers for the job running in the
// instance, which fails that job and leaves no instance for the next.
{
    const asked = [];
    const runner = installRiveScripting({});
    runner.attach({
        ...pageHost(),
        laneStop: (lane) => (asked.push(lane), asked.length < 3 ? null : 'stopped by its host'),
    });
    const Instance = WebAssembly.Instance;
    let instances = 0;
    WebAssembly.Instance = new Proxy(Instance, {
        construct: (target, args) => (instances++, new target(...args)),
    });
    try {
        const run = (lane, entry) =>
            runner['runJob'](lane, 30, () => meteredJobModule(), entry, new Uint8Array(0), () => 0,
                256);
        assert.equal(run(1, 0).ok, true);
        assert.deepEqual(run(2, 1), { ok: false, error: 'stopped by its host' });
        assert.deepEqual(asked, [2, 2, 2]);
        assert.equal(run(3, 0).ok, true);
        assert.equal(instances, 2, 'a job its fuel check ended leaves no instance');
    } finally {
        WebAssembly.Instance = Instance;
    }
}

// A job lane module with 2 GiB and a page of memory. Its input's words are a
// string's address and byte length: job 0 logs the string, job 1 throws it.
const speakingModule = new WebAssembly.Module(moduleOf(
    section(1, vector([
        [0x60, 1, 0x7f, 0],
        [0x60, 2, 0x7f, 0x7f, 0],
        [0x60, 1, 0x7f, 1, 0x7f],
        [0x60, 2, 0x7f, 0x7f, 1, 0x7f],
    ])),
    section(2, vector([
        [...named('env'), ...named('console.log'), 0, 0],
        [...named('rive_lane_v1'), ...named('error'), 0, 1],
    ])),
    section(3, vector([[2], [3], [3]])),
    section(5, vector([[0x00, ...leb(32769)]])),
    section(7, vector([
        [...named('memory'), 2, 0],
        [...named('__rive_lane_alloc'), 0, 2],
        [...named('__rive_job_0'), 0, 3],
        [...named('__rive_job_1'), 0, 4],
    ])),
    section(10, vector([
        [5, 0, 0x41, 0x80, 0x08, 0x0b],
        [11, 0, 0x20, 0, 0x28, 2, 0, 0x10, 0, 0x41, 16, 0x0b],
        [15, 0, 0x20, 0, 0x28, 2, 0, 0x20, 0, 0x28, 2, 4, 0x10, 1, 0x00, 0x0b],
    ]))
));
const kOddText = 67;
const kHighText = 2 ** 31 + 64;
const kMarkText = 128;

// A job or worker lane that reads the clock instantiates, and its clock moves
// forward.
{
    const clockModule = new WebAssembly.Module(moduleOf(
        section(1, vector([[0x60, 0, 1, 0x7c]])),
        section(2, vector([[...named('rive_rt_v1'), ...named('now'), 0, 0]])),
        section(3, vector([[0]])),
        section(5, vector([[0x00, 1]])),
        section(7, vector([[...named('memory'), 2, 0], [...named('now'), 0, 1]])),
        section(10, vector([[4, 0, 0x10, 0, 0x0b]]))
    ));
    const instance = instantiateLane({ module: clockModule, shared: () => ({}), log: () => {} });
    assert.equal(instance.error, undefined);
    const first = instance.exports['now']();
    assert.ok(instance.exports['now']() >= first);
}

// What a lane logs and fails with for the string at ptr: "odd" sits at an
// odd address, "high" past 2 GiB, and "mark" opens with a byte order mark.
function speak(entry, ptr, byteLength = 0) {
    const lines = [];
    const instance = instantiateLane({
        module: speakingModule,
        shared: () => ({}),
        log: (line) => lines.push(line),
    });
    const view = new DataView(instance.memory.buffer);
    const texts = [[kOddText, 'odd'], [kHighText, 'high'], [kMarkText, '\uFEFFmark']];
    for (const [at, text] of texts) {
        view.setUint32(at - 4, text.length * 2, true);
        bytesOf(text).forEach((unit, i) => view.setUint16(at + i * 2, unit, true));
    }
    const input = new Uint8Array(Uint32Array.of(ptr, byteLength).buffer);
    const entered = enterLane(instance, { prefix: kLaneEntryPrefixes['job'], entry, input });
    return { lines, error: entered.error };
}

// A lane logs and throws a null string and each of those, and traps on one
// outside its memory. A worklet may lack TextDecoder.
for (const decoder of [globalThis.TextDecoder, undefined]) {
    const TextDecoder = globalThis.TextDecoder;
    globalThis.TextDecoder = decoder;
    try {
        assert.deepEqual(speak(0, 0), { lines: [''], error: undefined });
        assert.deepEqual(speak(0, kOddText), { lines: ['odd'], error: undefined });
        assert.deepEqual(speak(0, kHighText), { lines: ['high'], error: undefined });
        assert.deepEqual(speak(0, kMarkText), { lines: ['\uFEFFmark'], error: undefined });
        assert.deepEqual(speak(0, kHighText + 65536), {
            lines: [],
            error: 'out of bounds memory access',
        });
        assert.equal(speak(1, 0).error, '');
        assert.equal(speak(1, kOddText, 6).error, 'odd');
        assert.equal(speak(1, kHighText, 8).error, 'high');
        assert.equal(speak(1, kMarkText, 10).error, '\uFEFFmark');
        assert.equal(speak(1, kHighText, 65536).error, 'out of bounds memory access');
        assert.equal(speak(1, kOddText, -2).error, 'out of bounds memory access');
    } finally {
        globalThis.TextDecoder = TextDecoder;
    }
}

// A processor whose entry and process do nothing, its block at 64.
const processorModule = moduleOf(
    section(1, vector([
        [0x60, 1, 0x7f, 1, 0x7f],
        [0x60, 1, 0x7f, 0],
        [0x60, 5, 0x7f, 0x7f, 0x7c, 0x7f, 0x7f, 0],
        [0x60, 2, 0x7f, 0x7c, 1, 0x7f],
    ])),
    section(3, vector([[0], [1], [2], [3]])),
    section(5, vector([[0x00, 1]])),
    section(7, vector([
        [...named('memory'), 2, 0],
        [...named('__rive_lane_alloc'), 0, 0],
        [...named('__rive_lane_free'), 0, 1],
        [...named('__rive_processor_0'), 0, 2],
        [...named('__rive_processor_process'), 0, 3],
    ])),
    section(10, vector([
        [4, 0, 0x41, 16, 0x0b],
        [2, 0, 0x0b],
        [2, 0, 0x0b],
        [5, 0, 0x41, 0xc0, 0x00, 0x0b],
    ]))
);

{
    const heap = new SharedArrayBuffer(65536);
    const holds = new Int32Array(new SharedArrayBuffer(kHoldWords * 4));
    const posted = [];
    const mixer = createProcessorMixer(() => heap, 1024, (message) => posted.push(message), holds);
    const start = (id, moduleId, bytes) =>
        mixer.receive({
            kind: 'start',
            id,
            moduleId,
            bytes,
            entry: 0,
            input: new Uint8Array(0),
            format: { sampleRate: 48000, maxFrames: 128, channels: 2 },
            hardBlocks: 4,
        });
    // A fresh worklet asks for the bytes of a module only its last one had.
    start(1, 7, null);
    assert.deepEqual(posted.shift(), { id: 1, kind: 'resend' });

    start(2, 8, processorModule);
    for (let turn = 0; turn < 50 && posted.length === 0; turn++) {
        await new Promise((settle) => setTimeout(settle, 5));
    }
    assert.deepEqual(posted.shift(), { id: 2, kind: 'running' });
    let blocks = 0;
    mixer.render(128, 0, () => blocks++);
    assert.equal(blocks, 1);
    // The page gave up on the output, so nothing it ran renders again.
    assert.equal(holds[kHoldEnded], 0);
    mixer.receive({ kind: 'end' });
    // Which tells its page the thread is not stuck.
    assert.equal(holds[kHoldEnded], 1);
    mixer.render(128, 128, () => blocks++);
    assert.equal(blocks, 1);
    assert.deepEqual(posted, []);
}

// An audio engine's ring plays through the mixer a whole block or none, at
// the engine's rate when the output's is another, until the page's word ends it.
{
    const heap = new SharedArrayBuffer(65536);
    const holds = new Int32Array(new SharedArrayBuffer(kHoldWords * 4));
    const mixer = createProcessorMixer(() => heap, 1024, () => {}, holds);
    const at = 4096;
    const frames = 64;
    const words = new Int32Array(heap, at, kPageRingSamples);
    const samples = new Float32Array(heap, at + kPageRingSamples * 4, frames * 2);
    // The counts pass 2^31 on the way, half a day into a 48 kHz engine: frame
    // n of the test is n + 1.
    const base = 0x7ffffff0;
    for (let i = 0; i < frames; i++) {
        const slot = (base + i) % frames;
        samples[slot * 2] = i + 1;
        samples[slot * 2 + 1] = -(i + 1);
    }
    const read = () => (words[kPageRingRead] - base) >>> 0;
    const write = (count) => {
        words[kPageRingWritten] = (base + count) | 0;
    };
    const render = (block = 4) => {
        const out = [];
        mixer.render(block, 0, (mixed) => out.push(...mixed));
        return out;
    };
    words[kPageRingRead] = base | 0;
    words[kPageRingAhead] = 16;
    mixer.receive({ kind: 'ring', at, frames, step: 1 });
    write(3);
    assert.deepEqual(render(), []);
    assert.equal(read(), 0);
    // An engine yet to start is only late: it keeps no more ahead for that.
    assert.equal(words[kPageRingAhead], 16);
    write(8);
    // The engine's thread waits on the count read, and wakes as a block goes.
    const woken = Atomics.waitAsync(words, kPageRingRead, words[kPageRingRead], 1000).value;
    assert.deepEqual(render(), [1, -1, 2, -2, 3, -3, 4, -4]);
    assert.equal(read(), 4);
    assert.equal(await woken, 'ok');
    // An output at twice the engine's rate plays each frame and the one
    // between, so its last takes a frame past those it reads.
    mixer.receive({ kind: 'ring', at, frames, step: 0.5 });
    write(6);
    assert.deepEqual(render(), []);
    assert.equal(words[kPageRingAhead], 16);
    write(8);
    assert.deepEqual(render(), [5, -5, 5.5, -5.5, 6, -6, 6.5, -6.5]);
    assert.equal(read(), 6);
    // One at half of it plays every other frame, and waits for them all.
    mixer.receive({ kind: 'ring', at, frames, step: 2 });
    assert.deepEqual(render(), []);
    assert.equal(read(), 6);
    write(16);
    assert.deepEqual(render(), [7, -7, 9, -9, 11, -11, 13, -13]);
    assert.equal(read(), 14);
    // One at a third of it takes more frames than it reads, and waits for those.
    mixer.receive({ kind: 'ring', at, frames, step: 3 });
    write(14 + 11);
    assert.deepEqual(render(), []);
    write(14 + 12);
    assert.deepEqual(render(), [15, -15, 18, -18, 21, -21, 24, -24]);
    assert.equal(read(), 26);
    // A block that ends part way into a frame starts the next one there.
    mixer.receive({ kind: 'ring', at, frames, step: 0.375 });
    write(40);
    assert.deepEqual(render(), [27, -27, 27.375, -27.375, 27.75, -27.75, 28.125, -28.125]);
    assert.equal(read(), 27);
    assert.deepEqual(render(), [28.5, -28.5, 28.875, -28.875, 29.25, -29.25, 29.625, -29.625]);
    assert.equal(read(), 29);
    // A ring told of again starts on a frame, whatever part the last block left.
    assert.equal(render().length, 8);
    assert.equal(read(), 30);
    mixer.receive({ kind: 'ring', at, frames, step: 1 });
    assert.deepEqual(render(), [31, -31, 32, -32, 33, -33, 34, -34]);
    assert.equal(read(), 34);
    // A ring that runs dry once it played has its engine keep a block more
    // ahead each time, up to half the ring, and wakes it.
    assert.equal(words[kPageRingAhead], 16);
    const dry = Atomics.waitAsync(words, kPageRingRead, words[kPageRingRead], 1000).value;
    assert.deepEqual(render(8), []);
    assert.equal(words[kPageRingAhead], 24);
    assert.equal(await dry, 'ok');
    assert.deepEqual(render(8), []);
    assert.deepEqual(render(8), []);
    assert.equal(words[kPageRingAhead], 32);
    // A block that takes more than the engine keeps ahead has it keep that,
    // played or not: not once the runner's 0 says this output lost the ring.
    mixer.receive({ kind: 'ring', at, frames, step: 1 });
    words[kPageRingAhead] = 8;
    assert.deepEqual(render(24), []);
    assert.equal(words[kPageRingAhead], 24);
    words[kPageRingAhead] = 0;
    assert.deepEqual(render(32), []);
    assert.equal(words[kPageRingAhead], 0);
    assert.equal(read(), 34);
    Atomics.store(holds, kHoldEnding, 1);
    assert.deepEqual(render(), []);
    assert.equal(holds[kHoldEnded], 1);
    assert.equal(read(), 34);
}

// A block past the hard limit drops its processor, and a limit of 0 is none.
for (const hardBlocks of [4, 0]) {
    const heap = new SharedArrayBuffer(65536);
    const holds = new Int32Array(new SharedArrayBuffer(kHoldWords * 4));
    const posted = [];
    const mixer = createProcessorMixer(() => heap, 1024, (message) => posted.push(message), holds);
    mixer.receive({
        kind: 'start',
        id: 1,
        moduleId: 9,
        bytes: processorModule,
        entry: 0,
        input: new Uint8Array(0),
        format: { sampleRate: 48000, maxFrames: 128, channels: 2 },
        hardBlocks,
    });
    for (let turn = 0; turn < 50 && posted.length === 0; turn++) {
        await new Promise((settle) => setTimeout(settle, 5));
    }
    assert.deepEqual(posted.shift(), { id: 1, kind: 'running' });
    assert.equal(processorBlockBudgetMs(hardBlocks, 128, 48000, false), hardBlocks === 0 ? 0 : 11);
    let blocks = 0;
    mixer.render(128, 0, () => blocks++);
    // The block hands its samples over mid call, so a slow sink is a slow block.
    const slow = () => {
        blocks++;
        for (const until = Date.now() + 40; Date.now() < until; ) {}
    };
    mixer.render(128, 128, slow);
    mixer.render(128, 256, () => blocks++);
    if (hardBlocks === 0) {
        assert.equal(blocks, 3);
        assert.deepEqual(posted, []);
    } else {
        assert.equal(blocks, 2);
        assert.deepEqual(posted, [{ id: 1, kind: 'failed', text: kProcessorOverran }]);
    }
}

// A metered processor whose block, or with spinsInInit its entry, runs its
// fuel check until the check throws.
function spinningProcessorModule(spinsInInit) {
    const spin = [0x03, 0x40, 0x10, 0, 0x0c, 0, 0x0b];
    return moduleOf(
        section(1, vector([
            [0x60, 0, 0],
            [0x60, 1, 0x7f, 1, 0x7f],
            [0x60, 1, 0x7f, 0],
            [0x60, 5, 0x7f, 0x7f, 0x7c, 0x7f, 0x7f, 0],
            [0x60, 2, 0x7f, 0x7c, 1, 0x7f],
        ])),
        section(2, vector([[...named('rive_lane_v1'), ...named('fuel_check'), 0, 0]])),
        section(3, vector([[1], [2], [3], [4]])),
        section(5, vector([[0x00, 1]])),
        section(7, vector([
            [...named('memory'), 2, 0],
            [...named('__rive_lane_alloc'), 0, 1],
            [...named('__rive_lane_free'), 0, 2],
            [...named('__rive_processor_0'), 0, 3],
            [...named('__rive_processor_process'), 0, 4],
        ])),
        section(10, vector([
            [4, 0, 0x41, 16, 0x0b],
            [2, 0, 0x0b],
            spinsInInit ? [9, 0, ...spin, 0x0b] : [2, 0, 0x0b],
            spinsInInit ? [5, 0, 0x41, 0xc0, 0x00, 0x0b] : [10, 0, ...spin, 0x00, 0x0b],
        ]))
    );
}

// Its fuel checks end a block at the budget render is given, and an init past
// kProcessorInitMs, as a worklet cannot interrupt either.
{
    const format = { sampleRate: 48000, maxFrames: 128, channels: 2 };
    const start = (spinsInInit) =>
        startProcessorLane(new WebAssembly.Module(spinningProcessorModule(spinsInInit)), 0,
            new Uint8Array(0), format, () => ({}), () => {});
    const began = performance.now();
    assert.equal(start(false).lane.render(128, 0, () => {}, 5), kProcessorOverran);
    assert.ok(performance.now() - began < 500, 'the block ended at its budget');
    assert.deepEqual(start(true), { error: kProcessorInitOverran });
    assert.ok(performance.now() - began >= kProcessorInitMs, 'init ran its whole budget');
}

// The mixer gives each block its budget before it runs, so a metered
// processor stuck in its first block fails at the warm up budget.
{
    const heap = new SharedArrayBuffer(65536);
    const holds = new Int32Array(new SharedArrayBuffer(kHoldWords * 4));
    const posted = [];
    const mixer = createProcessorMixer(() => heap, 1024, (message) => posted.push(message), holds);
    mixer.receive({
        kind: 'start',
        id: 1,
        moduleId: 10,
        bytes: spinningProcessorModule(false),
        entry: 0,
        input: new Uint8Array(0),
        format: { sampleRate: 48000, maxFrames: 128, channels: 2 },
        hardBlocks: 4,
    });
    for (let turn = 0; turn < 50 && posted.length === 0; turn++) {
        await new Promise((settle) => setTimeout(settle, 5));
    }
    assert.deepEqual(posted.shift(), { id: 1, kind: 'running' });
    mixer.render(128, 0, () => {});
    assert.deepEqual(posted, [{ id: 1, kind: 'failed', text: kProcessorOverran }]);
}

// Starts behind one compile run back to back, so the block counter moves
// between them, giving each the page's whole start limit.
{
    const heap = new SharedArrayBuffer(65536);
    const holds = new Int32Array(new SharedArrayBuffer(kHoldWords * 4));
    const failed = [];
    const post = (message) => failed.push([message.text, Atomics.load(holds, kHoldBlocks)]);
    const mixer = createProcessorMixer(() => heap, 1024, post, holds);
    const bytes = spinningProcessorModule(true);
    for (const id of [1, 2]) {
        mixer.receive({
            kind: 'start',
            id,
            moduleId: 10,
            bytes: id === 1 ? bytes : null,
            entry: 0,
            input: new Uint8Array(0),
            format: { sampleRate: 48000, maxFrames: 128, channels: 2 },
            hardBlocks: 0,
        });
    }
    for (let turn = 0; turn < 50 && failed.length < 2; turn++) {
        await new Promise((settle) => setTimeout(settle, 5));
    }
    assert.deepEqual(failed.map(([text]) => text), [kProcessorInitOverran, kProcessorInitOverran]);
    assert.ok(failed[1][1] > failed[0][1], 'the block counter moved between the starts');
}

// A host's context that closed would leave every start waiting on it.
{
    const runner = installRiveScripting({});
    runner.attach({ memory: () => ({ buffer: new SharedArrayBuffer(8) }) });
    globalThis.crossOriginIsolated = true;
    globalThis.AudioContext = class {};
    runner['audioWorkletUrl'] = 'rive_audio_worklet.mjs';
    runner['audioContext'] = { state: 'closed' };
    assert.equal(
        runner['audioRefusal'](),
        'real time audio cannot start on a closed AudioContext'
    );
    runner['audioContext'] = { state: 'running' };
    assert.equal(runner['audioRefusal'](), null);
}

const sleep = (ms) => new Promise((settle) => setTimeout(settle, ms));
async function until(done, ms) {
    for (const end = Date.now() + ms; !done() && Date.now() < end; ) {
        await sleep(5);
    }
    assert.ok(done(), 'timed out');
}

// A runner with real time audio on a page with threads, and the processor
// events it reports to librive.
function audioRunner(context, { module = {}, workletUrl = 'rive_audio_worklet.mjs' } = {}) {
    const memory = { buffer: new SharedArrayBuffer(1 << 16) };
    const events = [];
    const runner = installRiveScripting(module);
    runner.attach({
        memory: () => memory,
        exports: { _rive_shared_table: () => 1024 },
        processorEvent: (owner, kind, text) => events.push([owner, kind, text]),
        heapU8: () => new Uint8Array(memory.buffer),
    });
    if (workletUrl !== null) {
        runner['audioWorkletUrl'] = workletUrl;
    }
    runner['audioContext'] = context;
    const format = { sampleRate: 48000, maxFrames: 128, channels: 2 };
    const start = (owner, moduleId) =>
        runner['audioStart'](owner, moduleId, () => processorModule, 0, new Uint8Array(0),
            format, 4, 1).id;
    return { runner, events, start };
}

// A browser context and worklet node that never render a block.
class PageContext {
    constructor() {
        this.state = 'running';
        this.sampleRate = 48000;
        this.destination = {};
        this.listeners = [];
        this.audioWorklet = { addModule: async () => {} };
    }
    addEventListener(name, listener) {
        this.listeners.push(listener);
    }
    removeEventListener(name, listener) {
        this.listeners = this.listeners.filter((other) => other !== listener);
    }
    close() {
        this.state = 'closed';
        this.listeners.forEach((listener) => listener());
    }
}
const nodes = [];
globalThis.AudioContext = PageContext;
globalThis.AudioWorkletNode = class {
    constructor(context, name, options) {
        this.options = options;
        this.posted = [];
        this.disconnected = false;
        this.port = { onmessage: null, postMessage: (message) => this.posted.push(message) };
        nodes.push(this);
    }
    connect() {}
    disconnect() {
        this.disconnected = true;
    }
};
const kFailed = 3;

// A build that carries the worklet starts it from a blob when the host
// serves none; one that carries none still asks the host for it.
{
    nodes.length = 0;
    const context = new PageContext();
    const added = [];
    context.audioWorklet = { addModule: async (url) => added.push(url) };
    const { runner, start } = audioRunner(context, {
        module: { riveAudioWorkletSource: 'registerProcessor()' },
        workletUrl: null,
    });
    assert.equal(runner['audioRefusal'](), null);
    start(11, 5);
    await until(() => nodes.length === 1, 1000);
    assert.match(added[0], /^blob:/);
    context.close();
    assert.equal(
        audioRunner(new PageContext(), { workletUrl: null }).runner['audioRefusal'](),
        'real time audio needs riveScripting.audioWorkletUrl'
    );
}

// The worklet a threaded build carries runs on its own and adds the node the
// runner makes.
{
    const carried = {};
    new Function(
        'Module',
        readFileSync(new URL('../../src/wasm/web/rive_audio_worklet_pre.js', import.meta.url), 'utf8')
    )(carried);
    const registered = [];
    new Function('AudioWorkletProcessor', 'registerProcessor', carried['riveAudioWorkletSource'])(
        class {},
        (name) => registered.push(name)
    );
    assert.deepEqual(registered, [kProcessorNode]);
}

// A worklet that lost a module's bytes gets them again, unless the processor
// asking already stopped. Closing the host's context fails what it ran.
{
    nodes.length = 0;
    const context = new PageContext();
    const { runner, events, start } = audioRunner(context);
    start(11, 5);
    await until(() => nodes[0]?.posted.length === 1, 1000);
    const node = nodes[0];
    assert.notEqual(node.posted[0].bytes, null);
    const second = start(12, 5);
    assert.equal(node.posted[1].bytes, null);
    node.port.onmessage({ data: { id: second, kind: 'resend' } });
    assert.equal(node.posted[2].id, second);
    assert.notEqual(node.posted[2].bytes, null);
    runner['audioStop'](second);
    node.port.onmessage({ data: { id: second, kind: 'resend' } });
    assert.deepEqual(node.posted.slice(3).map((message) => message.kind), ['stop']);

    context.close();
    assert.deepEqual(events, [[11, kFailed, 'script audio context closed']]);
    assert.equal(runner['audioState']()['context'], 'none');
    assert.equal(
        runner['audioRefusal'](),
        'real time audio cannot start on a closed AudioContext'
    );
}

// A worklet that stops counting blocks fails its processors and leaves the
// mix, and its context is refused from then on.
{
    nodes.length = 0;
    const context = new PageContext();
    const { runner, events, start } = audioRunner(context);
    start(11, 5);
    await until(() => events.length > 0, 3000);
    assert.deepEqual(events, [[11, kFailed, 'processor stalled the audio thread']]);
    assert.equal(nodes[0].disconnected, true);
    assert.equal(nodes[0].posted.at(-1).kind, 'end');
    assert.equal(
        runner['audioRefusal'](),
        "real time audio stalled the host's AudioContext; hand riveScripting a new one"
    );
}

// A start the worklet runs outlasts init's own budget before the page calls
// it a stall, so a metered init that never returns fails on that budget.
{
    nodes.length = 0;
    const context = new PageContext();
    const { events, start } = audioRunner(context);
    start(11, 5);
    await until(() => nodes[0]?.posted.length === 1, 1000);
    Atomics.store(new Int32Array(nodes[0].options.processorOptions.counter), kHoldStarting, 1);
    await sleep(kProcessorInitMs + 100);
    assert.deepEqual(events, []);
    await until(() => events.length > 0, 2000);
    assert.deepEqual(events, [[11, kFailed, 'processor stalled the audio thread']]);
}

// A context only the runner holds resumes on the page's first gesture, and
// warns once if the browser has not started it by then. A host's own context
// is the host's to resume. Only the runner's own plays as playback, through
// iOS's silent switch.
{
    const session = { type: 'auto' };
    const navigator = globalThis.navigator;
    Object.defineProperty(globalThis, 'navigator', {
        value: { audioSession: session },
        configurable: true,
    });
    const page = new EventTarget();
    globalThis.addEventListener = page.addEventListener.bind(page);
    globalThis.removeEventListener = page.removeEventListener.bind(page);
    const warnings = [];
    const warn = console.warn;
    console.warn = (text) => warnings.push(text);
    const made = [];
    class WaitingContext extends PageContext {
        constructor() {
            super();
            this.state = 'suspended';
            this.resumes = 0;
            made.push(this);
        }
        // As the browser starts one it lets start.
        start() {
            this.state = 'running';
            this.listeners.forEach((listener) => listener());
        }
        resume() {
            this.resumes++;
            this.start();
        }
    }
    globalThis.AudioContext = WaitingContext;
    const hosts = new WaitingContext();
    audioRunner(hosts).start(11, 5);
    assert.equal(session.type, 'auto');
    audioRunner(undefined).start(12, 5);
    assert.equal(session.type, 'playback');
    audioRunner(undefined).start(13, 5);
    const [, waiting, started] = made;
    started.start();
    await sleep(1200);
    assert.deepEqual(warnings, ['script audio waits for a click, tap or key press on the page']);
    page.dispatchEvent(new Event('pointerdown'));
    page.dispatchEvent(new Event('keydown'));
    assert.deepEqual(made.map((context) => context.resumes), [0, 1, 0]);
    assert.equal(waiting.state, 'running');
    made.forEach((context) => context.close());
    console.warn = warn;
    globalThis.AudioContext = PageContext;
    Object.defineProperty(globalThis, 'navigator', { value: navigator, configurable: true });
}

// A page plays a file in a Worker of its own on a node over the Worker's heap,
// and tells a thread that took a node's end from one the file left stuck.
{
    const settled = () => sleep(kProcessorInitMs + 600);
    const ask = (runner, child) => {
        const posted = [];
        const request = {
            memory: {},
            table: 1024,
            counter: new SharedArrayBuffer(kHoldWords * 4),
            state: new SharedArrayBuffer(kRemoteWords * 4 + kRemoteTextBytes),
            port: { onmessage: null, postMessage: (message) => posted.push(message), close() {} },
        };
        const end = runner['audioForChild'](request, child);
        const state = new Int32Array(request.state);
        assert.equal(state[kRemoteAnswered], 1);
        const refusal = new TextDecoder().decode(
            new Uint8Array(request.state, kRemoteWords * 4, state[kRemoteRefusal])
        );
        return { end, posted, refusal, holds: new Int32Array(request.counter) };
    };
    const ran = (output) => Atomics.store(output.holds, kHoldBlocks, 3);

    // On the host's context a stuck thread loses it for every output, the
    // page's own idle one too.
    nodes.length = 0;
    const hosts = new PageContext();
    const { runner, start } = audioRunner(hosts);
    const idle = start(11, 5);
    await until(() => nodes.length === 1, 1000);
    runner['audioStop'](idle);
    const [first, second, third] = [ask(runner, 7), ask(runner, 8), ask(runner, 9)];
    await until(() => nodes.length === 4, 1000);
    assert.equal(first.refusal, '');
    assert.deepEqual(first.posted, [{ kind: 'ready' }]);
    // Each heap by a name no other instance on the page gives one.
    const heaps = nodes.map((node) => node.options.processorOptions.heap);
    assert.deepEqual(heaps.slice(1), [7, 8, 9].map((child) => `${heaps[0]}:${child}`));
    ran(first);
    Atomics.store(first.holds, kHoldEnded, 1);
    first.end();
    assert.equal(first.holds[kHoldEnding], 1);
    assert.equal(nodes[1].disconnected, true);
    assert.equal(nodes[1].posted.at(-1).kind, 'end');
    await settled();
    assert.equal(runner['audioRefusal'](), null);
    assert.equal(nodes[0].disconnected, false);
    ran(second);
    second.end();
    await settled();
    const stalled = "real time audio stalled the host's AudioContext; hand riveScripting a new one";
    assert.equal(runner['audioRefusal'](), stalled);
    assert.deepEqual(third.posted.at(-1), { kind: 'unavailable', text: 'processor stalled the audio thread' });
    assert.equal(nodes[0].disconnected, true);
    assert.equal(runner['audioState']()['context'], 'none');
    assert.equal(ask(runner, 8).refusal, stalled);

    // On one made for it only that file is refused, and one that ended well
    // closes. A start that never returns is stuck before its first block.
    const made = [];
    globalThis.AudioContext = class extends PageContext {
        constructor() {
            super();
            made.push(this);
        }
    };
    const own = audioRunner(undefined).runner;
    const [good, stuck, starting] = [ask(own, 1), ask(own, 2), ask(own, 3)];
    await until(() => nodes.length === 7, 1000);
    assert.equal(made.length, 3);
    assert.ok(!nodes[4].options.processorOptions.heap.startsWith(heaps[0]));
    good.end();
    ran(stuck);
    stuck.end();
    Atomics.store(starting.holds, kHoldStarting, 1);
    starting.end();
    await settled();
    assert.deepEqual(made.map((context) => context.state), ['closed', 'running', 'running']);
    assert.notEqual(ask(own, 3).refusal, '');
    const again = ask(own, 1);
    assert.equal(again.refusal, '');
    again.end();
    assert.equal(ask(own, 2).refusal, 'real time audio is off for a file that stalled its audio thread');
    made.forEach((context) => context.close());
    globalThis.AudioContext = PageContext;
}

// A file without scripts gives its Worker's runner no host: its audio engine
// alone asks the page, with its heap, and its ring plays at the engine's rate.
{
    nodes.length = 0;
    const hosts = new PageContext();
    const page = audioRunner(hosts).runner;
    const asks = [];
    const answer = (message) => page['audioForChild'](message['riveAudio'], 5);
    const worker = installRiveScripting({
        riveScenePage: {
            post: (message) => {
                asks.push(message);
                answer(message);
            },
        },
    });
    const memory = { buffer: new SharedArrayBuffer(1 << 16) };
    assert.equal(worker['audioEngineRate'](memory), 48000);
    // What an engine before it left in the ring is dropped, and it renders
    // 1024 frames ahead.
    const words = new Int32Array(memory.buffer, 4096, kPageRingSamples);
    words[kPageRingWritten] = 40;
    worker['audioEngineRing'](4096, 64, 24000);
    await until(() => nodes[0]?.posted.length === 1, 1000);
    assert.equal(nodes[0].options.processorOptions.memory, memory);
    assert.deepEqual(nodes[0].posted[0], { kind: 'ring', at: 4096, frames: 64, rate: 24000, step: 0.5 });
    assert.deepEqual([...words], [40, 40, 1024]);
    worker['audioEngineRing'](0, 0, 0);
    await until(() => nodes[0].posted.length === 2, 1000);
    assert.deepEqual(nodes[0].posted[1], { kind: 'ring', at: 0 });
    // An engine faster than the output renders that much further ahead.
    for (const [rate, ahead] of [[72000, 1536], [144000, 3072]]) {
        worker['audioEngineRing'](4096, 64, rate);
        assert.equal(words[kPageRingAhead], ahead);
    }
    // Once its output closes the engine plays on to nowhere and asks again:
    // at once, which a page still on that context refuses, then a second on.
    hosts.close();
    await until(() => worker['audioState']()['context'] === 'none', 1000);
    assert.equal(words[kPageRingAhead], 0);
    await until(() => asks.length === 2, 1000);
    const fresh = new PageContext();
    page['audioContext'] = fresh;
    const handed = Date.now();
    await until(() => worker['audioState']()['context'] === 'running', 3000);
    assert.ok(Date.now() - handed < 2000);
    assert.equal(asks.length, 3);
    assert.equal(words[kPageRingAhead], 3072);
    await until(() => nodes.at(-1).posted.length === 1, 1000);
    assert.equal(nodes.at(-1).posted[0].kind, 'ring');
    // An output that got ready ends a row of refusals: the next one is asked
    // again a second on, not two.
    fresh.close();
    await until(() => asks.length === 4, 1000);
    const third = new PageContext();
    page['audioContext'] = third;
    const closed = Date.now();
    await until(() => worker['audioState']()['context'] === 'running', 3000);
    assert.ok(Date.now() - closed < 1900);
    worker['audioEngineRing'](0, 0, 0);

    // A page too busy to answer in time leaves an engine no output. Its
    // answer, late, serves the next sound without another ask.
    const held = [];
    const late = installRiveScripting({
        riveScenePage: { post: (message) => held.push(message) },
    });
    const asked = Date.now();
    assert.equal(late['audioEngineRate'](memory), -1);
    assert.ok(Date.now() - asked >= 1900);
    answer(held[0]);
    assert.equal(late['audioEngineRate'](memory), 48000);
    assert.equal(held.length, 1);
    // Their watches end once they see the context closed.
    third.close();
    await until(() => worker['audioState']()['context'] === 'none', 1000);
    await until(() => late['audioState']()['context'] === 'none', 1000);
}

// An output the page grants and then cannot make is asked for again as after
// a refusal: a second later, then twice as long.
{
    nodes.length = 0;
    const hosts = new PageContext();
    hosts.audioWorklet = {
        addModule: async () => {
            throw new Error('blocked');
        },
    };
    const page = audioRunner(hosts).runner;
    let asks = 0;
    const worker = installRiveScripting({
        riveScenePage: {
            post: (message) => {
                asks++;
                page['audioForChild'](message['riveAudio'], 5);
            },
        },
    });
    const memory = { buffer: new SharedArrayBuffer(1 << 16) };
    assert.equal(worker['audioEngineRate'](memory), 48000);
    worker['audioEngineRing'](4096, 64, 48000);
    await sleep(500);
    assert.equal(asks, 1);
    await sleep(2100);
    assert.equal(asks, 2);
    worker['audioEngineRing'](0, 0, 0);
}

// A context made for a file closes a moment after its output ends, and the
// Worker frees its lane then. A stall its watch called waits for that ruling.
{
    nodes.length = 0;
    const made = [];
    globalThis.AudioContext = class extends PageContext {
        constructor() {
            super();
            made.push(this);
        }
    };
    const page = audioRunner(undefined).runner;
    const asks = [];
    const worker = installRiveScripting({
        riveScenePage: {
            post: (message) => {
                asks.push(message['riveAudio']);
                page['audioForChild'](message['riveAudio'], 5);
            },
        },
    });
    const memory = { buffer: new SharedArrayBuffer(1 << 16) };
    assert.equal(worker['audioEngineRate'](memory), 48000);
    // As the thread that mixed the file left its lane word and token.
    const lane = new Int32Array(memory.buffer, kTableLanes, 1);
    lane[0] = kLaneIdle;
    new Int32Array(asks[0]['counter'])[kHoldToken] = kLaneFirstToken;
    const words = new Int32Array(memory.buffer, 4096, kPageRingSamples);
    worker['audioEngineRing'](4096, 64, 48000);
    // No block in a second is a stall to the Worker's watch.
    await until(() => words[kPageRingAhead] === 0, 2000);
    await sleep(1000);
    assert.equal(asks.length, 1);
    await until(() => lane[0] === 0, 2 * kProcessorInitMs + 3000);
    assert.equal(made[0].state, 'closed');
    worker['audioEngineRing'](0, 0, 0);
    made.forEach((context) => context.close());
    globalThis.AudioContext = PageContext;
}

// NRDP has no statechange event, so its output notices a closed context by
// looking, and refuses one closed from the start.
{
    const worklet = new URL('../../src/wasm/web/rive_audio_worklet_nrdp.js', import.meta.url);
    installNrdpMock(() => readFileSync(worklet, 'utf8'));
    const closed = new AudioContext();
    const { runner } = audioRunner(closed);
    runner['audioWorkletUrl'] = 'rive_audio_worklet_nrdp.js';
    assert.equal(closed.state, 'closed');
    assert.equal(
        runner['audioRefusal'](),
        'real time audio cannot start on a closed AudioContext'
    );

    nrdp.audio.output.open();
    const context = new AudioContext();
    const page = audioRunner(context);
    page.runner['audioWorkletUrl'] = 'rive_audio_worklet_nrdp.js';
    assert.equal(page.runner['audioRefusal'](), null);
    page.start(11, 5);
    await until(() => page.events.length > 0, 1000);
    assert.deepEqual(page.events, [[11, 1, '']]);
    context.state = 'closed';
    await until(() => page.events.length > 1, 1000);
    assert.deepEqual(page.events[1], [11, kFailed, 'script audio context closed']);
    assert.equal(page.runner['audioState']()['context'], 'none');
    delete globalThis.nrdp;
}

// A page meeting the runner's early output: its pointer, activation, iOS
// session, gestures and timers, and contexts that start only where it lets them.
async function earlyAudio({ fine = true, touches = 0, policy = undefined, active = false,
    sticky = active, allowed = false, processor = true, hosted = false, nrdp = false,
    workletFails = false, early = undefined, framed = false, delegated = true,
    direct = false } = {}) {
    const saved = Object.getOwnPropertyDescriptors(globalThis);
    const made = [];
    const nodes = [];
    const warnings = [];
    let listening = [];
    const activation = { isActive: active, hasBeenActive: sticky };
    const session = { type: 'auto' };
    let intervals = 0;
    let parentClicked = false;
    let inGesture = false;
    class EarlyContext {
        constructor() {
            this.state = allowed ? 'running' : 'suspended';
            this.sampleRate = 48000;
            this.destination = {};
            this.listeners = [];
            this.added = [];
            this.resumes = 0;
            this.suspends = 0;
            const fails = workletFails && made.length === 0;
            this.audioWorklet = {
                addModule: async (url) => {
                    if (fails) {
                        throw new Error('no worklet');
                    }
                    this.added.push(url);
                },
            };
            made.push(this);
        }
        addEventListener(name, listener) {
            this.listeners.push(listener);
        }
        removeEventListener(name, listener) {
            this.listeners = this.listeners.filter((other) => other !== listener);
        }
        set(state) {
            this.state = state;
            this.listeners.forEach((listener) => listener());
        }
        // A browser changes state later, once its device answers.
        resume() {
            this.resumes++;
            if (allowed || parentClicked || (direct ? inGesture : activation.hasBeenActive)) {
                queueMicrotask(() => this.set('running'));
            }
            return Promise.resolve();
        }
        suspend() {
            this.suspends++;
            queueMicrotask(() => this.set('suspended'));
            return Promise.resolve();
        }
        close() {
            this.set('closed');
            return Promise.resolve();
        }
    }
    const page = new EventTarget();
    Object.assign(globalThis, {
        AudioContext: EarlyContext,
        AudioWorkletNode: class {
            constructor(context, name, options) {
                this.context = context;
                this.connected = false;
                this.posted = [];
                this.port = { onmessage: null, postMessage: (message) => this.posted.push(message) };
                nodes.push(this);
            }
            connect(destination) {
                this.connected = destination === this.context.destination;
            }
            disconnect() {}
        },
        matchMedia: (query) => ({ matches: fine && query.includes('(pointer: fine)') }),
        crossOriginIsolated: true,
        addEventListener: (type, listener, options) => {
            listening.push([type, listener]);
            page.addEventListener(type, listener, options);
        },
        removeEventListener: (type, listener, options) => {
            listening = listening.filter(([t, l]) => t !== type || l !== listener);
            page.removeEventListener(type, listener, options);
        },
        setInterval: (...args) => (intervals++, saved.setInterval.value(...args)),
        top: framed ? {} : globalThis,
        document: { permissionsPolicy: { allowsFeature: (name) => name !== 'autoplay' || delegated } },
    });
    Object.defineProperty(globalThis, 'navigator', {
        value: {
            audioSession: session,
            userActivation: activation,
            maxTouchPoints: touches,
            ...(policy && { getAutoplayPolicy: (type) => (type === 'audiocontext' ? policy : 'allowed') }),
        },
        configurable: true,
    });
    if (nrdp) {
        globalThis.nrdp = { audio: { output: {} } };
    }
    const warn = console.warn;
    console.warn = (text) => warnings.push(text);
    const memory = { buffer: new SharedArrayBuffer(1 << 16) };
    const runner = installRiveScripting({});
    runner.attach({
        ...pageHost(),
        memory: () => memory,
        heapU8: () => new Uint8Array(memory.buffer),
        exports: { ...pageHost().exports, _rive_shared_table: () => 1024 },
        processorEvent: () => {},
    });
    runner['audioWorkletUrl'] = 'rive_audio_worklet.mjs';
    runner['audioContext'] = hosted ? new EarlyContext() : undefined;
    runner['audioEarly'] = early;
    runner.register(1, moduleOf(custom(processor ? 'rive.audio' : 'rive.jobs',
        [...(processor ? processorModule : jobModule(0, 0, false))])));
    await runner.prepare();
    await sleep(0);
    const format = { sampleRate: 48000, maxFrames: 128, channels: 2 };
    return {
        runner, made, nodes, warnings, session, activation, page,
        intervals: () => intervals,
        gestures: () => listening.length,
        start: (owner) => runner['audioStart'](owner, 5, () => processorModule, 0,
            new Uint8Array(0), format, 4, 1).id,
        // A frame allowed to autoplay plays on its parent's gesture.
        parentClick() {
            parentClicked = true;
        },
        click(type = 'pointerdown') {
            activation.isActive = activation.hasBeenActive = true;
            inGesture = true;
            page.dispatchEvent(new Event(type));
            inGesture = false;
        },
        restore() {
            console.warn = warn;
            made.forEach((context) => context.state !== 'closed' && context.close());
            for (const name of Reflect.ownKeys(globalThis)) {
                if (!Object.hasOwn(saved, name) &&
                    Object.getOwnPropertyDescriptor(globalThis, name).configurable) {
                    delete globalThis[name];
                }
            }
            Object.defineProperties(globalThis, saved);
        },
    };
}

// A file with processors builds the runner's output as it prepares, so its
// constructor's stall is not the press's: one context, suspended, the worklet
// added and the node in the mix. A file without processors builds nothing.
{
    const page = await earlyAudio();
    try {
        assert.equal(page.made.length, 1);
        const [context] = page.made;
        assert.equal(context.state, 'suspended');
        assert.deepEqual(context.added, ['rive_audio_worklet.mjs']);
        assert.equal(page.nodes.length, 1);
        assert.equal(page.nodes[0].context, context);
        assert.equal(page.nodes[0].connected, true);
        assert.equal(page.runner['audioState']()['context'], 'suspended');
    } finally {
        page.restore();
    }
    const none = await earlyAudio({ processor: false });
    try {
        assert.equal(none.made.length, 0);
        assert.equal(none.runner['audioState']()['context'], 'none');
    } finally {
        none.restore();
    }
}

// It waits for a start, not a gesture: a press that starts nothing (entering
// a page without sound) leaves it suspended and rendering nothing, no watch polls
// it, and the runner neither listens for gestures nor warns.
{
    const page = await earlyAudio();
    try {
        assert.equal(page.made.length, 1);
        assert.equal(page.gestures(), 0);
        page.click('pointerdown');
        page.click('pointerup');
        page.click('keydown');
        await sleep(1200);
        assert.equal(page.made[0].resumes, 0);
        assert.equal(page.made[0].state, 'suspended');
        assert.equal(page.intervals(), 0);
        assert.deepEqual(page.warnings, []);
    } finally {
        page.restore();
    }
}

// The first start resumes it at once, inside the gesture that started it,
// and only then sets iOS's session to playback. Later starts only post.
{
    const page = await earlyAudio();
    try {
        assert.equal(page.made.length, 1);
        assert.equal(page.session.type, 'auto');
        page.activation.isActive = page.activation.hasBeenActive = true;
        const first = page.start(11);
        const [context] = page.made;
        assert.equal(context.resumes, 1);
        assert.equal(page.session.type, 'playback');
        assert.equal(page.intervals(), 1, 'the stall watch runs from the first start');
        await sleep(0);
        assert.equal(context.state, 'running');
        assert.equal(page.gestures(), 0);
        const second = page.start(12);
        assert.equal(context.resumes, 1);
        assert.equal(page.made.length, 1);
        const [node] = page.nodes;
        assert.deepEqual(node.posted.map((message) => [message.id, message.bytes === null]),
            [[first, false], [second, true]]);
        assert.deepEqual(page.warnings, []);
    } finally {
        page.restore();
    }
}

// A first start outside a gesture waits for one. A page that never had one
// doesn't resume, as Chrome would warn; its next click does, and the runner
// warns once meanwhile. After one, the resume takes and the wait ends.
{
    const page = await earlyAudio();
    try {
        assert.equal(page.made.length, 1);
        page.start(11);
        const [context] = page.made;
        assert.equal(context.resumes, 0);
        assert.equal(page.gestures(), 4);
        await sleep(1200);
        assert.deepEqual(page.warnings, ['script audio waits for a click, tap or key press on the page']);
        page.click('pointerdown');
        assert.equal(context.resumes, 1);
        await sleep(0);
        assert.equal(context.state, 'running');
        assert.equal(page.gestures(), 0);
    } finally {
        page.restore();
    }
    const sticky = await earlyAudio({ sticky: true });
    try {
        assert.equal(sticky.made.length, 1);
        sticky.start(11);
        assert.equal(sticky.made[0].resumes, 1);
        assert.equal(sticky.gestures(), 4);
        await sleep(0);
        assert.equal(sticky.made[0].state, 'running');
        assert.equal(sticky.gestures(), 0);
    } finally {
        sticky.restore();
    }
}

// Safari resumes only inside a gesture, so a start in a timer waits for one.
{
    const page = await earlyAudio({ direct: true });
    try {
        page.activation.isActive = page.activation.hasBeenActive = true;
        page.start(11);
        const [context] = page.made;
        assert.equal(context.resumes, 1);
        await sleep(0);
        assert.equal(context.state, 'suspended');
        assert.equal(page.gestures(), 4);
        page.click('pointerdown');
        assert.equal(context.resumes, 2);
        await sleep(0);
        assert.equal(context.state, 'running');
        assert.equal(page.gestures(), 0);
    } finally {
        page.restore();
    }
}

// A rate read inside a gesture lets a start after an await play at once.
{
    const page = await earlyAudio({ direct: true });
    try {
        let rate = 0;
        page.page.addEventListener('pointerdown', () => (rate = page.runner['audioSampleRate']()));
        page.click('pointerdown');
        assert.equal(rate, 48000);
        await sleep(0);
        page.start(11);
        const [context] = page.made;
        await sleep(0);
        assert.equal(context.state, 'running');
        assert.equal(context.resumes, 1);
        assert.equal(page.gestures(), 0);
    } finally {
        page.restore();
    }
}

// A rate read before any gesture begins the output on the next one.
{
    const page = await earlyAudio({ direct: true });
    try {
        assert.equal(page.runner['audioSampleRate'](), 48000);
        const [context] = page.made;
        page.click('pointerdown');
        await sleep(0);
        assert.equal(context.state, 'running');
        assert.equal(context.resumes, 1);
        page.start(11);
        await sleep(0);
        assert.equal(context.resumes, 1);
        assert.equal(page.gestures(), 0);
    } finally {
        page.restore();
    }
}

// A frame its parent allows to autoplay plays on the parent's gesture, which
// the frame's own activation never shows, so a first start there resumes.
{
    const page = await earlyAudio({ framed: true });
    try {
        assert.equal(page.made.length, 1);
        const [context] = page.made;
        page.parentClick();
        page.start(11);
        assert.equal(context.resumes, 1);
        await sleep(0);
        assert.equal(context.state, 'running');
        assert.equal(page.gestures(), 0);
        assert.deepEqual(page.warnings, []);
    } finally {
        page.restore();
    }
    const undelegated = await earlyAudio({ framed: true, delegated: false });
    try {
        undelegated.start(11);
        assert.equal(undelegated.made[0].resumes, 0);
        assert.equal(undelegated.gestures(), 4);
    } finally {
        undelegated.restore();
    }
}

// A context the page lets start at once, after an earlier gesture or where
// autoplay is allowed, is held suspended until the first start, which then
// resumes it without a gesture.
{
    const page = await earlyAudio({ allowed: true });
    try {
        assert.equal(page.made.length, 1);
        const [context] = page.made;
        assert.equal(context.suspends, 1);
        assert.equal(context.state, 'suspended');
        page.start(11);
        assert.equal(context.resumes, 1);
        await sleep(0);
        assert.equal(context.state, 'running');
        assert.equal(page.gestures(), 0);
        assert.equal(context.suspends, 1);
    } finally {
        page.restore();
    }
}

// Touch devices keep making the context at the first start, so iOS's session
// changes only once something plays. A tablet with a trackpad is one of them.
{
    for (const options of [{ fine: false }, { touches: 5 }]) {
        const touch = await earlyAudio(options);
        try {
            assert.equal(touch.made.length, 0);
            assert.equal(touch.session.type, 'auto');
            touch.start(11);
            assert.equal(touch.made.length, 1);
            assert.equal(touch.session.type, 'playback');
            assert.equal(touch.gestures(), 4);
        } finally {
            touch.restore();
        }
    }
    const desk = await earlyAudio();
    try {
        assert.equal(desk.made.length, 1);
    } finally {
        desk.restore();
    }
}

// A browser that says it would refuse a context warns as it makes one, so it
// waits for the first start; one that would allow it builds early.
{
    const refusing = await earlyAudio({ policy: 'disallowed' });
    try {
        assert.equal(refusing.made.length, 0);
        refusing.start(11);
        assert.equal(refusing.made.length, 1);
    } finally {
        refusing.restore();
    }
    const allowing = await earlyAudio({ policy: 'allowed' });
    try {
        assert.equal(allowing.made.length, 1);
    } finally {
        allowing.restore();
    }
}

// Only a context the runner owns, in a browser, is built early: a host's
// context is left to the host, and NRDP builds its output at the start.
{
    const owned = await earlyAudio();
    try {
        assert.equal(owned.runner['audioState']()['context'], 'suspended');
    } finally {
        owned.restore();
    }
    const host = await earlyAudio({ hosted: true });
    try {
        assert.equal(host.made.length, 1);
        assert.deepEqual(host.made[0].added, []);
        assert.equal(host.runner['audioState']()['context'], 'none');
    } finally {
        host.restore();
    }
    const nrdp = await earlyAudio({ nrdp: true });
    try {
        assert.equal(nrdp.made.length, 0);
        assert.equal(nrdp.runner['audioState']()['context'], 'none');
    } finally {
        nrdp.restore();
    }
}

// A host that turns the early build off gets the context at the first start.
{
    const page = await earlyAudio({ early: false });
    try {
        assert.equal(page.made.length, 0);
        assert.equal(page.runner['audioState']()['context'], 'none');
        page.start(11);
        assert.equal(page.made.length, 1);
        assert.equal(page.gestures(), 4);
        await until(() => page.nodes.length === 1, 1000);
        assert.equal(page.nodes[0].context, page.made[0]);
    } finally {
        page.restore();
    }
}

// A worklet that fails to load drops the early output, and the first start
// builds one the way it does without the early build.
{
    const page = await earlyAudio({ workletFails: true });
    try {
        assert.equal(page.made.length, 1);
        assert.equal(page.made[0].state, 'closed');
        page.start(11);
        assert.equal(page.made.length, 2);
        assert.equal(page.gestures(), 4);
        await until(() => page.nodes.length === 1, 1000);
        assert.equal(page.nodes[0].context, page.made[1]);
    } finally {
        page.restore();
    }
}

// A host that hands its context over after the runner built its own gets
// its own used: the start builds there, and the runner's closes.
{
    const page = await earlyAudio();
    try {
        assert.equal(page.made.length, 1);
        const [early] = page.made;
        const hosts = new AudioContext();
        page.runner['audioContext'] = hosts;
        page.activation.isActive = page.activation.hasBeenActive = true;
        page.start(11);
        assert.equal(early.state, 'closed');
        await until(() => page.nodes.length === 2, 1000);
        assert.equal(page.nodes[1].context, hosts);
        assert.equal(hosts.resumes, 0, "a host's context is the host's to resume");
        assert.equal(page.session.type, 'auto');
    } finally {
        page.restore();
    }
}

console.log('web host ok');
