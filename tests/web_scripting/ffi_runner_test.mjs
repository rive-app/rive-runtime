// Checks the web runner's JS FFI extension layer without librive:
//   node packages/runtime/tests/web_scripting/ffi_runner_test.mjs
import assert from 'assert';
import { installRiveScripting } from '../../src/wasm/web/rive_script_runner.mjs';
import { laneImportRefusal } from '../../src/wasm/web/rive_lane_imports.mjs';
import { errorText, instantiateLane } from '../../src/wasm/web/rive_lane.mjs';
import { memberImports } from '../../src/wasm/web/rive_parallel.mjs';
import { simulateThread, until } from './ffi_thread_sim.mjs';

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

const kOk = 0;
const kTrapped = 2;

function writeUtf16Managed(buf, ptr, text) {
    const view = new DataView(buf);
    view.setUint32(ptr - 4, text.length * 2, true);
    for (let i = 0; i < text.length; i++) {
        view.setUint16(ptr + i * 2, text.charCodeAt(i), true);
    }
}

function readUtf16Raw(buf, ptr, byteLen) {
    const view = new DataView(buf);
    let out = '';
    for (let i = 0; i < byteLen; i += 2) {
        out += String.fromCharCode(view.getUint16(ptr + i, true));
    }
    return out;
}

function createMockHost(overrides = {}) {
    const heap = new ArrayBuffer(4096);
    const u8 = new Uint8Array(heap);
    const f64 = new Float64Array(heap);
    const strings = new Map();
    let nextStr = 16;
    const hostCalls = [];
    const mintedWaits = [];
    const settledWaits = [];
    const boundaryCalls = [];
    let nextWaitToken = 100;

    const allocString = (text) => {
        const ptr = nextStr;
        nextStr += text.length + 8;
        strings.set(ptr, text);
        return ptr;
    };

    const defaultExports = {
        _rive_web_vm_module_export: () => {},
        _rive_web_vm_start_fuel: () => 0,
        _rive_web_vm_start_refusal: () => 0,
        _rive_web_vm_booting: () => {},
        _rive_web_vm_frame_boundary: (vm) => {
            boundaryCalls.push(vm);
            return 0;
        },
        _rive_web_ffi_mint_wait: (vm) => {
            const token = nextWaitToken++;
            mintedWaits.push({ vm, token });
            return token;
        },
        _rive_web_ffi_settle_wait: (vm, token, status) => {
            settledWaits.push({ vm, token, status });
        },
    };
    const host = {
        hostCall: (index) => (...args) => {
            hostCalls.push({ index, args });
            return 0;
        },
        heapU8: () => u8,
        heapF64: () => f64,
        stackSave: () => 0,
        stackAlloc: () => 256,
        stackRestore: () => {},
        malloc: () => 512,
        free: () => {},
        utf8: (ptr) => strings.get(ptr) ?? '',
        writeUtf8: (text, ptr) => {
            strings.set(ptr, text);
        },
        laneLog: () => {},
        laneFail: () => {},
        laneStop: () => null,
        pageOrigin: 0,
        ...overrides,
    };
    // Defaults and overrides together.
    host.exports = { ...defaultExports, ...(overrides.exports ?? {}) };
    return {
        host,
        heap,
        f64,
        strings,
        allocString,
        hostCalls,
        mintedWaits,
        settledWaits,
        boundaryCalls,
    };
}

// Builds a wasm module importing functions and forwarding each via an export of
// the same name (or custom export name), plus exporting a 1-page memory.
function bridgeModule(importsSpec, extraExports = []) {
    // importsSpec: [{ mod, name, exportName?, params: [valtype...], results: [valtype...] }]
    const types = [];
    const importEntries = [];
    const exportEntries = [[...named('memory'), 2, 0]];

    for (let i = 0; i < importsSpec.length; i++) {
        const spec = importsSpec[i];
        types.push([0x60, spec.params.length, ...spec.params, spec.results.length, ...spec.results]);
        importEntries.push([...named(spec.mod), ...named(spec.name), 0, i]);
        exportEntries.push([...named(spec.exportName ?? spec.name), 0, i]);
    }
    const funcTypes = [];
    const bodies = [];
    for (let i = 0; i < extraExports.length; i++) {
        const ex = extraExports[i];
        const typeIdx = types.length;
        types.push([0x60, ex.params.length, ...ex.params, ex.results.length, ...ex.results]);
        funcTypes.push([typeIdx]);
        const funcIdx = importsSpec.length + i;
        exportEntries.push([...named(ex.name), 0, funcIdx]);
        bodies.push([ex.body.length, ...ex.body]);
    }

    const secs = [
        section(1, vector(types)),
        section(2, vector(importEntries)),
    ];
    if (funcTypes.length > 0) {
        secs.push(section(3, vector(funcTypes)));
    }
    secs.push(section(5, vector([[0x00, 1]])));
    secs.push(section(7, vector(exportEntries)));
    if (bodies.length > 0) {
        secs.push(section(10, vector(bodies)));
    }
    return moduleOf(...secs);
}

const I32 = 0x7f;

// Lets every promise an async call chained settle.
const settled = () => new Promise((resolve) => setTimeout(resolve, 0));

// A job whose output is the u32 has(extName, '') answers on its lane.
function hasJobWasm(extName) {
    const name = [];
    for (const c of extName) {
        name.push(c.charCodeAt(0), 0);
    }
    const outWords = [...new Uint8Array(Uint32Array.of(64, 4).buffer)];
    const body = [
        0,
        0x41, 0xc0, 0x00,        // i32.const 64 (store address)
        0x41, 0x80, 0x01,        // module name at 128
        0x41, name.length,       // its byte length
        0x41, 0, 0x41, 0,        // field ''
        0x10, 0,                 // call has
        0x36, 0x02, 0x00,        // i32.store
        0x41, 16,                // output words at 16
        0x0b,
    ];
    return moduleOf(
        section(1, vector([
            [0x60, 4, I32, I32, I32, I32, 1, I32],
            [0x60, 1, I32, 1, I32],
            [0x60, 2, I32, I32, 1, I32],
        ])),
        section(2, vector([[...named('rive_ffi_v1'), ...named('has'), 0, 0]])),
        section(3, vector([[1], [2]])),
        section(5, vector([[0x00, 1]])),
        section(7, vector([
            [...named('memory'), 2, 0],
            [...named('__rive_lane_alloc'), 0, 1],
            [...named('__rive_job_0'), 0, 2],
        ])),
        section(10, vector([
            [5, 0, 0x41, 0x80, 0x08, 0x0b],
            [body.length, ...body],
        ])),
        section(11, vector([
            [0, 0x41, 16, 0x0b, ...leb(outWords.length), ...outWords],
            [0, 0x41, 0x80, 0x01, 0x0b, ...leb(name.length), ...name],
        ]))
    );
}

// ---------------------------------------------------------------------------
// 1. Extension registration, duplicates, grant sets, ungranted isolation, has
// ---------------------------------------------------------------------------
{
    const runner = installRiveScripting({});
    const mock = createMockHost();
    runner.attach(mock.host);

    // Invalid registrations fail cleanly.
    assert.equal(runner['registerExtension'](null), false);
    assert.equal(runner['registerExtension']({}), false);
    assert.equal(runner['registerExtension']({ 'name': '' }), false);
    assert.equal(runner['registerExtension']({ 'name': 'bad.abi', 'abiVersion': 2 }), false);
    assert.equal(
        runner['registerExtension']({ 'name': 'bad.fn', 'createMainImports': 123 }),
        false
    );
    assert.equal(
        runner['registerExtension']({ 'name': 'bad.res', 'resources': 'nope' }),
        false
    );

    let capturedRt = null;
    const ext = {
        'name': 'acme.store',
        'abiVersion': 1,
        'mainFields': ['ping'],
        'laneFields': ['lanePing'],
        'createMainImports': (rt) => {
            capturedRt = rt;
            return {
                'ping': () => 42,
            };
        },
        'createLaneImports': () => ({
            'lanePing': () => 99,
        }),
    };
    assert.equal(runner['registerExtension'](ext), true);
    assert.equal(runner['registerExtension'](ext), false, 'duplicate extension refused');

    const g1 = runner['createGrantSet'](['acme.store']);
    const g2 = runner['createGrantSet'](['acme.store']);
    assert.ok(g1 >= 1 && g2 === g1 + 1, 'grant set ids are monotonic');

    // Destroying g2 before register leaves VM 2 ungranted.
    runner['releaseGrantSet'](g2);

    const wasm = bridgeModule([
        { mod: 'rive_ffi_v1', name: 'has', params: [I32, I32, I32, I32], results: [I32] },
        { mod: 'ffi:acme.store', name: 'ping', params: [], results: [I32] },
        { mod: 'ffi-lane:acme.store', name: 'lanePing', params: [], results: [I32] },
    ]);

    runner.register(1, wasm, g1);
    // Destroying g1 AFTER register keeps VM 1's snapshotted grants.
    runner['releaseGrantSet'](g1);
    runner.register(2, wasm, g2);
    runner.register(3, wasm, 0);

    assert.equal(runner.start(1), null);
    assert.equal(runner.start(2), null);
    assert.equal(runner.start(3), null);
    assert.ok(capturedRt !== null);

    const pingPtr = mock.allocString('ping');
    const lanePingPtr = mock.allocString('lanePing');
    const hasPtr = mock.allocString('has');
    const trapPtr = 1024;
    const resPtr = 0;

    // Granted VM 1 calls ping & lanePing directly.
    assert.equal(runner.call(1, pingPtr, 0, 0, resPtr, trapPtr, 256), kOk);
    assert.equal(mock.f64[0], 42);
    assert.equal(runner.call(1, lanePingPtr, 0, 0, resPtr, trapPtr, 256), kOk);
    assert.equal(mock.f64[0], 99);

    // Ungranted VM 2 and VM 3 instantiate, but calling ungranted imports
    // traps with native's text.
    assert.equal(runner.call(2, pingPtr, 0, 0, resPtr, trapPtr, 256), kTrapped);
    assert.equal(
        mock.strings.get(trapPtr),
        'acme.store.ping: extension is not granted to this file'
    );
    assert.equal(runner.call(3, pingPtr, 0, 0, resPtr, trapPtr, 256), kTrapped);
    assert.match(mock.strings.get(trapPtr), /extension is not granted to this file/);

    // Check rive_ffi_v1.has directly on VM 1 and VM 2 without entering librive.
    const checkHas = (vm, mod, field) => {
        // Write UTF-16 strings into VM memory via runner.write or capturedRt.
        const modBuf = new Uint8Array(mod.length * 2);
        for (let i = 0; i < mod.length; i++) {
            modBuf[i * 2] = mod.charCodeAt(i) & 0xff;
            modBuf[i * 2 + 1] = mod.charCodeAt(i) >>> 8;
        }
        const fieldBuf = new Uint8Array(field.length * 2);
        for (let i = 0; i < field.length; i++) {
            fieldBuf[i * 2] = field.charCodeAt(i) & 0xff;
            fieldBuf[i * 2 + 1] = field.charCodeAt(i) >>> 8;
        }
        mock.host.heapU8().set(modBuf, 2048);
        assert.equal(runner.write(vm, 128, 2048, modBuf.length), 1);
        mock.host.heapU8().set(fieldBuf, 2048);
        assert.equal(runner.write(vm, 256, 2048, fieldBuf.length), 1);
        const argsByteOffset = 64;
        mock.f64[argsByteOffset >> 3] = 128;
        mock.f64[(argsByteOffset >> 3) + 1] = modBuf.length;
        mock.f64[(argsByteOffset >> 3) + 2] = 256;
        mock.f64[(argsByteOffset >> 3) + 3] = fieldBuf.length;
        assert.equal(runner.call(vm, hasPtr, 4, argsByteOffset, resPtr, trapPtr, 256), kOk);
        return mock.f64[0];
    };

    mock.hostCalls.length = 0;
    assert.equal(checkHas(1, 'acme.store', ''), 1);
    assert.equal(checkHas(1, 'acme.store', 'ping'), 1);
    assert.equal(checkHas(1, 'acme.store', 'lanePing'), 1);
    assert.equal(checkHas(1, 'acme.store', 'missing'), 0);
    assert.equal(checkHas(1, 'other.ext', ''), 0);
    assert.equal(checkHas(2, 'acme.store', ''), 0);
    assert.equal(checkHas(3, 'acme.store', 'ping'), 0);
    // As natively, a module name may carry its import prefix.
    assert.equal(checkHas(1, 'ffi:acme.store', ''), 1);
    assert.equal(checkHas(1, 'ffi:acme.store', 'ping'), 1);
    assert.equal(checkHas(1, 'ffi-lane:acme.store', 'lanePing'), 1);
    assert.equal(checkHas(1, 'ffi:', ''), 0, 'a bare prefix names nothing');
    assert.equal(checkHas(2, 'ffi:acme.store', ''), 0);
    assert.equal(mock.hostCalls.length, 0, 'rive_ffi_v1.has never enters librive');

    // Out-of-bounds / odd byte length on has traps, saying which.
    mock.f64[8] = 65530;
    mock.f64[9] = 16;
    mock.f64[10] = 0;
    mock.f64[11] = 0;
    assert.equal(runner.call(1, hasPtr, 4, 64, resPtr, trapPtr, 256), kTrapped);
    assert.match(mock.strings.get(trapPtr), /out of bounds/);
    mock.f64[8] = 128;
    mock.f64[9] = 3; // odd byte length
    assert.equal(runner.call(1, hasPtr, 4, 64, resPtr, trapPtr, 256), kTrapped);
    assert.match(mock.strings.get(trapPtr), /odd UTF-16 byte length \(3\)/);

    runner.release(1);
    runner.release(2);
    runner.release(3);
}

// ---------------------------------------------------------------------------
// 2. Resource handles: bit 23, wrong type, stale, duplicate, gen wrap,
//    deferred destroy during async, teardown cleanup
// ---------------------------------------------------------------------------
{
    const runner = installRiveScripting({});
    const mock = createMockHost();
    runner.attach(mock.host);

    const destroyed = [];
    let rt = null;
    runner['registerExtension']({
        'name': 'acme.res',
        'resources': [
            { 'name': 'Store', 'destroy': (obj) => destroyed.push(['Store', obj.id]) },
            { 'name': 'Cursor', 'destroy': (obj) => destroyed.push(['Cursor', obj.id]) },
        ],
        'createMainImports': (runtime) => {
            rt = runtime;
            return {};
        },
    });

    const wasm = bridgeModule([
        { mod: 'rive_ffi_v1', name: 'release', params: [I32], results: [] },
    ]);
    const g = runner['createGrantSet'](['acme.res']);
    runner.register(1, wasm, g);
    assert.equal(runner.start(1), null);
    assert.ok(rt !== null);

    const relPtr = mock.allocString('release');
    const releaseHandle = (h) => {
        mock.f64[8] = h;
        assert.equal(runner.call(1, relPtr, 1, 64, 0, 1024, 256), kOk);
    };

    const objA = { id: 'A' };
    const hA = rt['mintResource'](objA, 0, false, 'Store.open');
    assert.ok((hA & 0x800000) !== 0, 'JS handle has bit 23 set');
    assert.equal(hA & 0x80000000, 0, 'JS handle has bit 31 clear');
    assert.equal(rt['resolveResource'](hA, 0, false, 'Store.get'), objA);
    assert.equal(rt['resolveResource'](0, 0, true, 'Store.get'), null);
    assert.equal(rt['mintResource'](null, 0, true, 'Store.open'), 0);
    assert.throws(() => rt['mintResource'](null, 0, false, 'Store.open'), /Store\.open/);

    // Minting a live object again shares it, as natively: a new handle, one
    // object, destroyed once after its last handle. Under another type it
    // traps.
    const hA2 = rt['mintResource'](objA, 0, false, 'Store.open');
    assert.notEqual(hA2, hA);
    assert.equal(rt['resolveResource'](hA2, 0, false, 'Store.get'), objA);
    assert.throws(
        () => rt['mintResource'](objA, 1, false, 'Cursor.open'),
        /Cursor\.open: extension returned a live resource under a different type/
    );
    // A primitive is a resource per type: the same number under two types
    // is two objects, each destroyed after its own handles.
    const n1 = rt['mintResource'](7, 0, false, 'Store.open');
    const n2 = rt['mintResource'](7, 1, false, 'Cursor.open');
    assert.equal(rt['resolveResource'](n1, 0, false, 'Store.get'), 7);
    assert.equal(rt['resolveResource'](n2, 1, false, 'Cursor.get'), 7);
    assert.throws(() => rt['resolveResource'](n1, 1, false, 'Cursor.get'));
    releaseHandle(n1);
    assert.deepEqual(destroyed, [['Store', undefined]]);
    releaseHandle(n2);
    assert.deepEqual(destroyed, [['Store', undefined], ['Cursor', undefined]]);
    destroyed.length = 0;

    // Wrong type index traps.
    assert.throws(
        () => rt['resolveResource'](hA, 1, false, 'Cursor.next'),
        /Cursor\.next: invalid or stale resource handle/
    );

    // Non-JS handle (bit 23 clear) rejected by resolve, forwarded to librive on release.
    assert.throws(
        () => rt['resolveResource'](1, 0, false, 'Store.get'),
        /invalid or stale resource handle/
    );
    mock.hostCalls.length = 0;
    releaseHandle(123);
    assert.equal(mock.hostCalls.length, 1, 'non-JS handle forwards to librive release');

    // Releasing JS handle runs destroy directly in JS without entering
    // librive, after the last of the object's handles.
    mock.hostCalls.length = 0;
    releaseHandle(hA2);
    assert.deepEqual(destroyed, [], 'another handle still holds the object');
    assert.equal(rt['resolveResource'](hA, 0, false, 'Store.get'), objA);
    releaseHandle(hA);
    assert.equal(mock.hostCalls.length, 0, 'JS handle release never enters librive');
    assert.deepEqual(destroyed, [['Store', 'A']]);

    // Stale handle traps after release.
    assert.throws(
        () => rt['resolveResource'](hA, 0, false, 'Store.get'),
        /Store\.get: invalid or stale resource handle/
    );
    // Double release is a safe no-op.
    releaseHandle(hA);
    assert.deepEqual(destroyed, [['Store', 'A']]);

    // Generation wraps after 128 releases and moves the slot to retired cooldown.
    let prev = hA;
    for (let i = 0; i < 127; i++) {
        const h = rt['mintResource']({ id: 'w' + i }, 0, false, 'Store.open');
        assert.equal(h & 0x7fffff, prev & 0x7fffff, 'reuses slot while gen < 128');
        assert.notEqual(h, prev);
        releaseHandle(h);
        prev = h;
    }
    // Now slot 0 has wrapped to gen 0 and sits in retiredSlots; next mint takes slot 1!
    const afterWrap = rt['mintResource']({ id: 'afterWrap' }, 0, false, 'Store.open');
    assert.equal(afterWrap & 0x7fffff, 2, 'wrapped slot enters cooldown; new slot allocated');
    releaseHandle(afterWrap);

    // Deferred destroy while async call is pending.
    destroyed.length = 0;
    const objAsync = { id: 'asyncObj' };
    const hAsync = rt['mintResource'](objAsync, 0, false, 'Store.open');
    let resolvePending;
    const pendingPromise = new Promise((r) => {
        resolvePending = r;
    });
    const tok = rt['startAsync'](
        hAsync,
        0,
        'Store.readAsync',
        () => pendingPromise,
        () => ({ 'status': 0, 'bytes': null })
    );
    assert.ok(tok > 0);
    // Release handle while async is still pending.
    releaseHandle(hAsync);
    assert.deepEqual(destroyed, [], 'destroy deferred while async is pending');
    assert.throws(
        () => rt['resolveResource'](hAsync, 0, false, 'Store.get'),
        /invalid or stale resource handle/,
        'handle is stale immediately after release'
    );
    resolvePending();
    await settled();
    assert.deepEqual(destroyed, [['Store', 'asyncObj']], 'destroy runs once async settles');

    // Teardown destroys live resources, including those a never settling
    // call holds, and turns unsettled promises into no-ops.
    destroyed.length = 0;
    const live1 = { id: 'live1' };
    const live2 = { id: 'live2' };
    rt['mintResource'](live1, 0, false, 'Store.open');
    const hLive2 = rt['mintResource'](live2, 1, false, 'Cursor.open');
    let resolveLate;
    const latePromise = new Promise((r) => {
        resolveLate = r;
    });
    rt['startAsync'](
        hLive2,
        1,
        'Cursor.nextAsync',
        () => latePromise,
        () => ({ 'status': 0, 'bytes': null })
    );
    const settledBefore = mock.settledWaits.length;
    runner.release(1);
    assert.deepEqual(
        destroyed,
        [
            ['Store', 'live1'],
            ['Cursor', 'live2'],
        ],
        'the VM going releases every pin, an unsettled call\'s too'
    );
    resolveLate();
    await settled();
    assert.equal(
        mock.settledWaits.length,
        settledBefore,
        'unsettled promise becomes no-op after VM teardown'
    );
    assert.equal(destroyed.length, 2, 'and nothing is destroyed twice');
}

// ---------------------------------------------------------------------------
// 3. Memory validation + sync string/bytes fast & overflow paths
//    (Explicitly verify ZERO reliance on TextDecoder / TextEncoder!)
// ---------------------------------------------------------------------------
{
    const SavedDecoder = globalThis.TextDecoder;
    const SavedEncoder = globalThis.TextEncoder;
    globalThis.TextDecoder = undefined;
    globalThis.TextEncoder = undefined;
    try {
        const runner = installRiveScripting({});
        const mock = createMockHost();
        runner.attach(mock.host);

        let rt = null;
        runner['registerExtension']({
            'name': 'acme.mem',
            'createMainImports': (runtime) => {
                rt = runtime;
                return {};
            },
        });
        const wasm = bridgeModule([
            { mod: 'rive_ffi_v1', name: 'take', params: [I32, I32, I32], results: [I32] },
        ]);
        const g = runner['createGrantSet'](['acme.mem']);
        runner.register(1, wasm, g);
        assert.equal(runner.start(1), null);

        const mem = rt['memory']();
        const buf = mem.buffer;
        const view = new DataView(buf);
        const takePtr = mock.allocString('take');
        const take = (token, dst, cap) => {
            mock.f64[8] = token;
            mock.f64[9] = dst;
            mock.f64[10] = cap;
            assert.equal(runner.call(1, takePtr, 3, 64, 0, 1024, 256), kOk);
            return mock.f64[0];
        };

        // readString: valid ASCII, non-ASCII, odd address, and > 4096 code units (chunked).
        writeUtf16Managed(buf, 256, 'hello 🌍');
        assert.equal(rt['readString'](256, false, 'fn'), 'hello 🌍');
        writeUtf16Managed(buf, 301, 'odd!');
        assert.equal(rt['readString'](301, false, 'fn'), 'odd!');
        const bigStr = 'A'.repeat(5000) + 'Ω';
        writeUtf16Managed(buf, 1024, bigStr);
        assert.equal(rt['readString'](1024, false, 'fn'), bigStr);
        assert.equal(rt['readString'](0, true, 'fn'), null);

        // readString errors.
        assert.throws(() => rt['readString'](0, false, 'fn'), /fn:/);
        assert.throws(() => rt['readString'](2, false, 'fn'), /out of bounds/);
        assert.throws(() => rt['readString'](65540, false, 'fn'), /out of bounds/);
        view.setUint32(252, 3, true); // odd byte length
        assert.throws(() => rt['readString'](256, false, 'fn'), /UTF-16/);
        view.setUint32(252, 70000, true); // overflows memory
        assert.throws(() => rt['readString'](256, false, 'fn'), /out of bounds/);

        // readManagedBytes.
        view.setUint32(512 - 4, 12, true);
        const mb = rt['readManagedBytes'](512, 4, 4, false, 'fn');
        assert.equal(mb['byteOffset'], 512);
        assert.equal(mb['byteLength'], 12);
        assert.equal(rt['readManagedBytes'](0, 4, 4, true, 'fn'), null);
        assert.throws(() => rt['readManagedBytes'](0, 4, 4, false, 'fn'), /fn:/);
        assert.throws(() => rt['readManagedBytes'](514, 4, 4, false, 'fn'), /unaligned/);
        view.setUint32(512 - 4, 10, true); // not multiple of 4
        assert.throws(() => rt['readManagedBytes'](512, 4, 4, false, 'fn'), /invalid buffer/);
        view.setUint32(512 - 4, 100000, true); // OOB
        assert.throws(() => rt['readManagedBytes'](512, 4, 4, false, 'fn'), /out of bounds/);

        // readTypedArray.
        const backingPtr = 2048;
        view.setUint32(backingPtr - 4, 32, true);
        const viewPtr = 600;
        view.setUint32(viewPtr - 4, 12, true);
        view.setUint32(viewPtr, backingPtr, true);
        view.setUint32(viewPtr + 4, backingPtr + 8, true);
        view.setUint32(viewPtr + 8, 16, true);
        const ta = rt['readTypedArray'](viewPtr, 4, 4, false, 'fn');
        assert.equal(ta['byteOffset'], backingPtr + 8);
        assert.equal(ta['byteLength'], 16);
        assert.equal(rt['readTypedArray'](0, 4, 4, true, 'fn'), null);
        // Corrupted rtSize != 12
        view.setUint32(viewPtr - 4, 8, true);
        assert.throws(() => rt['readTypedArray'](viewPtr, 4, 4, false, 'fn'), /header/);
        view.setUint32(viewPtr - 4, 12, true);
        // Unaligned dataStart
        view.setUint32(viewPtr + 4, backingPtr + 2, true);
        assert.throws(() => rt['readTypedArray'](viewPtr, 4, 4, false, 'fn'), /unaligned/);
        view.setUint32(viewPtr + 4, backingPtr + 8, true);
        // Non-multiple byteLength
        view.setUint32(viewPtr + 8, 6, true);
        assert.throws(() => rt['readTypedArray'](viewPtr, 4, 4, false, 'fn'), /byte length/);
        // Slice outside backing buffer
        view.setUint32(viewPtr + 8, 28, true); // 8 + 28 = 36 > 32
        assert.throws(() => rt['readTypedArray'](viewPtr, 4, 4, false, 'fn'), /outside backing/);
        // OOB dataStart
        view.setUint32(viewPtr, 0, true);
        view.setUint32(viewPtr + 4, 65532, true);
        view.setUint32(viewPtr + 8, 16, true);
        assert.throws(() => rt['readTypedArray'](viewPtr, 4, 4, false, 'fn'), /out of bounds/);

        // readStruct.
        const st = rt['readStruct'](64, 16, 4, 'fn');
        assert.equal(st['offset'], 64);
        assert.ok(st['view'] instanceof DataView);
        assert.throws(() => rt['readStruct'](0, 16, 4, 'fn'), /null struct/);
        assert.throws(() => rt['readStruct'](66, 16, 4, 'fn'), /unaligned/);
        assert.throws(() => rt['readStruct'](65528, 16, 4, 'fn'), /out of bounds/);

        // writeString: fast path vs overflow + take(0).
        const fastLen = rt['writeString'](4096, 64, 'fast!', false, 'fn');
        assert.equal(fastLen, 10);
        assert.equal(readUtf16Raw(buf, 4096, 10), 'fast!');
        assert.equal(take(0, 5000, 64), 0, 'fast path leaves nothing in lastResult');

        const overflowStr = 'overflow-string-exceeds-cap-🚀';
        const overLen = rt['writeString'](4096, 8, overflowStr, false, 'fn');
        assert.equal(overLen, overflowStr.length * 2);
        mock.hostCalls.length = 0;
        assert.equal(take(0, 5000, overLen), overLen);
        assert.equal(mock.hostCalls.length, 0, 'take(0) for JS overflow never enters librive');
        assert.equal(readUtf16Raw(buf, 5000, overLen), overflowStr);
        assert.equal(take(0, 5000, overLen), 0, 'take(0) clears lastResult');

        assert.equal(rt['writeString'](4096, 64, null, true, 'fn'), 0xffffffff);
        assert.throws(() => rt['writeString'](4096, 64, null, false, 'fn'), /fn:/);

        // writeBytes: Uint8Array, ArrayBuffer, ArrayBufferView (fast & overflow).
        const smallBytes = new Uint8Array([1, 2, 3, 4]);
        assert.equal(rt['writeBytes'](4096, 16, smallBytes, false, 'fn'), 4);
        assert.deepEqual([...new Uint8Array(buf, 4096, 4)], [1, 2, 3, 4]);

        const bigArr = new Float32Array([1.5, 2.5, 3.5, 4.5]);
        assert.equal(rt['writeBytes'](4096, 4, bigArr, false, 'fn'), 16);
        assert.equal(take(0, 5200, 16), 16);
        assert.deepEqual([...new Float32Array(buf, 5200, 4)], [1.5, 2.5, 3.5, 4.5]);

        const ab = new Uint8Array([9, 8, 7]).buffer;
        assert.equal(rt['writeBytes'](4096, 16, ab, false, 'fn'), 3);
        assert.deepEqual([...new Uint8Array(buf, 4096, 3)], [9, 8, 7]);
        assert.equal(rt['writeBytes'](4096, 16, null, true, 'fn'), 0xffffffff);

        runner.release(1);
    } finally {
        globalThis.TextDecoder = SavedDecoder;
        globalThis.TextEncoder = SavedEncoder;
    }
}

// ---------------------------------------------------------------------------
// 4. In-call re-entrancy refusal and GC (frameBoundary) refusal
// ---------------------------------------------------------------------------
{
    const runner = installRiveScripting({});
    const mock = createMockHost();
    runner.attach(mock.host);

    const probePtr = mock.allocString('probe');
    const triggerPtr = mock.allocString('trigger');
    const trapPtr = 1024;
    let reenterOutcome = -1;
    let reenterTrap = '';
    let boundaryDuringCall = -1;

    runner['registerExtension']({
        'name': 'acme.reenter',
        'createMainImports': (rt) => ({
            'trigger': () => {
                rt['enter']('acme.reenter.trigger');
                try {
                    // Re-entering script module must trap!
                    reenterOutcome = runner.call(1, probePtr, 0, 0, 0, trapPtr, 256);
                    reenterTrap = mock.strings.get(trapPtr);
                    // frameBoundary must skip this VM while inside an FFI call!
                    const before = mock.boundaryCalls.length;
                    runner['frameBoundary']();
                    boundaryDuringCall = mock.boundaryCalls.length - before;
                } finally {
                    rt['leave']();
                }
            },
        }),
    });

    const wasm = bridgeModule(
        [{ mod: 'ffi:acme.reenter', name: 'trigger', params: [], results: [] }],
        [{ name: 'probe', params: [], results: [I32], body: [0, 0x41, 7, 0x0b] }]
    );
    const g = runner['createGrantSet'](['acme.reenter']);
    runner.register(1, wasm, g);
    assert.equal(runner.start(1), null);

    assert.equal(runner.call(1, triggerPtr, 0, 0, 0, 1500, 256), kOk);
    assert.equal(reenterOutcome, kTrapped);
    assert.equal(reenterTrap, 'cannot re-enter script module during an FFI call');
    assert.equal(boundaryDuringCall, 0, 'frameBoundary refused during FFI call');

    // After FFI call returns, both call and frameBoundary succeed normally.
    assert.equal(runner.call(1, probePtr, 0, 0, 0, trapPtr, 256), kOk);
    assert.equal(mock.f64[0], 7);
    runner['frameBoundary']();
    assert.deepEqual(mock.boundaryCalls, [1]);

    runner.release(1);
}

// ---------------------------------------------------------------------------
// 5. Async flow: Promise resolve/reject, plain value, cancel, finishWake
// ---------------------------------------------------------------------------
{
    const runner = installRiveScripting({});
    const mock = createMockHost();
    runner.attach(mock.host);

    let rt = null;
    runner['registerExtension']({
        'name': 'acme.async',
        'createMainImports': (runtime) => {
            rt = runtime;
            return {};
        },
    });
    const wasm = bridgeModule([
        { mod: 'rive_ffi_v1', name: 'take', params: [I32, I32, I32], results: [I32] },
    ]);
    const g = runner['createGrantSet'](['acme.async']);
    runner.register(1, wasm, g);
    assert.equal(runner.start(1), null);

    const buf = rt['memory']().buffer;
    const takePtr = mock.allocString('take');
    const take = (token, dst, cap) => {
        mock.f64[8] = token;
        mock.f64[9] = dst;
        mock.f64[10] = cap;
        assert.equal(runner.call(1, takePtr, 3, 64, 0, 1024, 256), kOk);
        return mock.f64[0];
    };

    // (a) Promise resolve with payload bytes -> take(token) -> ffiFinishWake frees buffer.
    const tok1 = rt['startAsync'](
        0,
        0,
        'asyncOk',
        () => Promise.resolve(new Uint8Array([10, 20, 30, 40])),
        (val) => ({ 'status': val.byteLength, 'bytes': val })
    );
    await settled();
    assert.deepEqual(mock.settledWaits.at(-1), { vm: 1, token: tok1, status: 4 });
    assert.equal(take(tok1, 512, 4), 4);
    assert.deepEqual([...new Uint8Array(buf, 512, 4)], [10, 20, 30, 40]);
    runner['ffiFinishWake'](1, tok1);
    assert.equal(take(tok1, 512, 4), 0, 'ffiFinishWake freed settled result buffer');

    // (b) Promise reject -> negative status = -(errBytes + 1), UTF-16LE message via take.
    const tok2 = rt['startAsync'](
        0,
        0,
        'asyncFail',
        () => Promise.reject(new Error('boom!')),
        () => ({ 'status': 0, 'bytes': null })
    );
    await settled();
    const rej = mock.settledWaits.at(-1);
    assert.equal(rej.token, tok2);
    assert.equal(rej.status, -(5 * 2 + 1));
    assert.equal(take(tok2, 600, 10), 10);
    assert.equal(readUtf16Raw(buf, 600, 10), 'boom!');
    runner['ffiFinishWake'](1, tok2);
    assert.equal(take(tok2, 600, 10), 0);

    // (c) Plain (non-Promise) value settles at once on microtask.
    const tok3 = rt['startAsync'](
        0,
        0,
        'asyncPlain',
        () => 1,
        (val) => ({ 'status': val, 'bytes': null })
    );
    await settled();
    assert.deepEqual(mock.settledWaits.at(-1), { vm: 1, token: tok3, status: 1 });
    runner['ffiFinishWake'](1, tok3);

    // (d) Cancellation makes late promise settlement a no-op.
    let resolveCancelled;
    const tok4 = rt['startAsync'](
        0,
        0,
        'asyncCancel',
        () => new Promise((r) => (resolveCancelled = r)),
        (val) => ({ 'status': val.byteLength, 'bytes': val })
    );
    const beforeCancel = mock.settledWaits.length;
    runner['ffiCancelWait'](1, tok4);
    resolveCancelled(new Uint8Array([1, 2, 3]));
    await settled();
    assert.equal(mock.settledWaits.length, beforeCancel, 'cancelled wait never settles');
    assert.equal(take(tok4, 512, 4), 0);

    runner.release(1);
}

// ---------------------------------------------------------------------------
// 6. laneImportRefusal rules + job & worker lane FFI execution
// ---------------------------------------------------------------------------
{
    // laneImportRefusal policy checks.
    assert.equal(laneImportRefusal('job', 'ffi-lane:acme.store', 'hash'), null);
    assert.equal(laneImportRefusal('worker', 'ffi-lane:acme.store', 'hash'), null);
    assert.match(
        laneImportRefusal('processor', 'ffi-lane:acme.store', 'hash'),
        /audio processor/
    );
    assert.notEqual(laneImportRefusal('job', 'ffi:acme.store', 'open'), null);
    assert.notEqual(laneImportRefusal('worker', 'ffi:acme.store', 'open'), null);
    assert.notEqual(laneImportRefusal('processor', 'ffi:acme.store', 'open'), null);
    assert.equal(laneImportRefusal('job', 'rive_ffi_v1', 'has'), null);
    assert.equal(laneImportRefusal('job', 'rive_ffi_v1', 'take'), null);
    assert.notEqual(laneImportRefusal('job', 'rive_ffi_v1', 'release'), null);
    assert.equal(laneImportRefusal('worker', 'rive_ffi_v1', 'has'), null);
    assert.equal(laneImportRefusal('worker', 'rive_ffi_v1', 'take'), null);
    assert.notEqual(laneImportRefusal('processor', 'rive_ffi_v1', 'has'), null);

    // Job lane calling a granted free sync FFI function + overflow take(0).
    const runner = installRiveScripting({});
    const mock = createMockHost();
    runner.attach(mock.host);

    runner['registerExtension']({
        'name': 'acme.hash',
        'laneFields': ['compute', 'computeAsync'],
        'laneAsyncFields': ['computeAsync'],
        'createLaneImports': (rt) => ({
            'compute': (outPtr, outCap) => {
                rt['enter']('acme.hash.compute');
                try {
                    return rt['writeBytes'](
                        outPtr,
                        outCap,
                        new Uint8Array([0xde, 0xad, 0xbe, 0xef, 0x01, 0x02]),
                        false,
                        'acme.hash.compute'
                    );
                } finally {
                    rt['leave']();
                }
            },
            'computeAsync': (val) =>
                rt['startWorkerAsync'](
                    'acme.hash',
                    'computeAsync',
                    () => Promise.resolve(val + 10),
                    (n) => {
                        const out = new Uint8Array(4);
                        new DataView(out.buffer).setInt32(0, n, true);
                        return { 'status': 4, 'bytes': out };
                    },
                    'acme.hash.computeAsync'
                ),
        }),
    });
    const g = runner['createGrantSet'](['acme.hash']);

    // Job calls compute(64, 2) -> overflows (returns 6) -> take(0, 64, 6) -> returns [64, 6] at 16.
    const jobWords = [...new Uint8Array(Uint32Array.of(64, 6).buffer)];
    const jobBody = [
        0,
        0x41, 0xc0, 0x00,
        0x41, 2,
        0x10, 0,
        0x1a,
        0x41, 0,
        0x41, 0xc0, 0x00,
        0x41, 6,
        0x10, 1,
        0x1a,
        0x41, 16,
        0x0b,
    ];
    const validJobWasm = moduleOf(
        section(1, vector([
            [0x60, 2, I32, I32, 1, I32],
            [0x60, 3, I32, I32, I32, 1, I32],
            [0x60, 1, I32, 1, I32],
            [0x60, 2, I32, I32, 1, I32],
        ])),
        section(2, vector([
            [...named('ffi-lane:acme.hash'), ...named('compute'), 0, 0],
            [...named('rive_ffi_v1'), ...named('take'), 0, 1],
        ])),
        section(3, vector([[2], [3]])),
        section(5, vector([[0x00, 1]])),
        section(7, vector([
            [...named('memory'), 2, 0],
            [...named('__rive_lane_alloc'), 0, 2],
            [...named('__rive_job_0'), 0, 3],
        ])),
        section(10, vector([
            [5, 0, 0x41, 0x80, 0x08, 0x0b],
            [jobBody.length, ...jobBody],
        ])),
        section(11, vector([[0, 0x41, 16, 0x0b, ...leb(jobWords.length), ...jobWords]]))
    );

    const jobRes = runner['runJob'](1, 50, () => validJobWasm, 0, new Uint8Array(0), () => 0, 256, g);
    assert.equal(jobRes.ok, true, jobRes.error);
    assert.deepEqual([...jobRes.output], [0xde, 0xad, 0xbe, 0xef, 0x01, 0x02]);

    // Ungranted job traps on ffi-lane call, as natively.
    const ungrantedJob = runner['runJob'](2, 50, () => validJobWasm, 0, new Uint8Array(0), () => 0, 256, 0);
    assert.equal(ungrantedJob.ok, false);
    assert.match(ungrantedJob.error, /acme\.hash\.compute: extension is not granted to this file/);

    // Worker lane calling free async JS function via startWorkerAsync.
    // __rive_worker_0 calls computeAsync(32); __rive_worker_wake(tok, status)
    // calls take(tok, 64, 4) and finished(1, 64, 4).
    const F64 = 0x7c;
    const workerStartBody = [0, 0x41, 32, 0x10, 0, 0x1a, 0x0b];
    const workerWakeBody = [
        0,
        0x20, 0,          // local.get 0 (tok)
        0x41, 0xc0, 0x00, // 64
        0x41, 4,          // 4
        0x10, 1,          // call take
        0x1a,             // drop
        0x41, 1,          // ok = 1
        0x41, 0xc0, 0x00, // 64
        0x41, 4,          // 4
        0x10, 2,          // call finished
        0x0b,
    ];
    const workerWasm = moduleOf(
        section(1, vector([
            [0x60, 1, I32, 1, I32],           // 0: computeAsync(val) -> tok
            [0x60, 3, I32, I32, I32, 1, I32], // 1: take(tok, out, cap) -> n
            [0x60, 3, I32, I32, I32, 0],      // 2: finished(ok, at, len)
            [0x60, 1, I32, 1, I32],           // 3: __rive_lane_alloc
            [0x60, 1, I32, 0],                // 4: __rive_lane_free
            [0x60, 2, I32, I32, 0],           // 5: __rive_worker_0
            [0x60, 2, I32, F64, 0],           // 6: __rive_worker_wake
        ])),
        section(2, vector([
            [...named('ffi-lane:acme.hash'), ...named('computeAsync'), 0, 0],
            [...named('rive_ffi_v1'), ...named('take'), 0, 1],
            [...named('rive_worker_v1'), ...named('finished'), 0, 2],
        ])),
        section(3, vector([[3], [4], [5], [6]])),
        section(5, vector([[0x00, 1]])),
        section(7, vector([
            [...named('memory'), 2, 0],
            [...named('__rive_lane_alloc'), 0, 3],
            [...named('__rive_lane_free'), 0, 4],
            [...named('__rive_worker_0'), 0, 5],
            [...named('__rive_worker_wake'), 0, 6],
        ])),
        section(10, vector([
            [5, 0, 0x41, 0x80, 0x08, 0x0b],
            [2, 0, 0x0b],
            [workerStartBody.length, ...workerStartBody],
            [workerWakeBody.length, ...workerWakeBody],
        ]))
    );

    let workerOutput = null;
    const started = runner['workerStart'](
        10,
        51,
        () => workerWasm,
        0,
        new Uint8Array(0),
        {
            wait: () => 0,
            stopping: () => 0,
            finished: (ok, bytes) => {
                assert.equal(ok, 1);
                workerOutput = bytes.slice();
            },
        },
        g
    );
    assert.equal(started.ok, true, started.error);
    await settled();
    assert.ok(workerOutput !== null, 'worker woke and finished');
    assert.equal(new DataView(workerOutput.buffer).getInt32(0, true), 42);
    runner['workerEnd'](started.id);
}

// ---------------------------------------------------------------------------
// Grant sets: reference counts, configs, snapshots; has() from the snapshot;
// take() keeping a result a short buffer cannot hold.
// ---------------------------------------------------------------------------
{
    const runner = installRiveScripting({});
    const mock = createMockHost();
    runner.attach(mock.host);

    const rts = new Map();
    runner['registerExtension']({
        'name': 'acme.cfg',
        'createMainImports': (rt) => {
            rts.set(rts.size + 1, rt);
            return { 'ping': () => 1 };
        },
    });
    runner['registerExtension']({
        'name': 'acme.lanes',
        'createLaneImports': () => ({ 'crc': () => 7 }),
    });

    // Names, { name, config } objects, repeats and junk.
    assert.equal(runner['createGrantSet']([]), 0, 'nothing granted is set 0');
    assert.equal(runner['createGrantSet'](['', null, { 'name': 3 }]), 0);
    const g = runner['createGrantSet']([
        { 'name': 'acme.cfg', 'config': 'root=/data' },
        'acme.lanes',
        { 'name': 'acme.cfg', 'config': 'ignored repeat' },
    ]);
    assert.ok(g !== 0);

    const wasm = bridgeModule([
        { mod: 'rive_ffi_v1', name: 'has', params: [I32, I32, I32, I32], results: [I32] },
        { mod: 'rive_ffi_v1', name: 'take', params: [I32, I32, I32], results: [I32] },
        { mod: 'ffi:acme.cfg', name: 'ping', params: [], results: [I32] },
    ]);

    // A file retains the set (as librive's File::import does) and the host
    // drops its own reference: the set lives on.
    runner['retainGrantSet'](g);
    runner['releaseGrantSet'](g);
    runner.register(1, wasm, g);
    assert.equal(runner.start(1), null);
    assert.equal(rts.get(1)['grantConfig'](), 'root=/data');

    // The file goes: the set goes with its last reference, but VM 1 keeps
    // its snapshot, and a VM registered now is granted nothing.
    runner['releaseGrantSet'](g);
    runner.register(2, wasm, g);
    assert.equal(runner.start(2), null);
    assert.equal(rts.size, 1, 'VM 2 linked no extension');

    // A plain name grants no config; destroyGrantSet still releases.
    const plain = runner['createGrantSet'](['acme.cfg']);
    runner.register(3, wasm, plain);
    runner['destroyGrantSet'](plain);
    assert.equal(runner.start(3), null);
    assert.equal(rts.get(2)['grantConfig'](), '');

    const hasPtr = mock.allocString('has');
    const takePtr = mock.allocString('take');
    const checkHas = (vm, mod, field) => {
        const put = (text, at) => {
            const bytes = new Uint8Array(text.length * 2);
            for (let i = 0; i < text.length; i++) {
                bytes[i * 2] = text.charCodeAt(i) & 0xff;
                bytes[i * 2 + 1] = text.charCodeAt(i) >>> 8;
            }
            mock.host.heapU8().set(bytes, 2048);
            assert.equal(runner.write(vm, at, 2048, bytes.length), 1);
            return bytes.length;
        };
        mock.f64[8] = 128;
        mock.f64[9] = put(mod, 128);
        mock.f64[10] = 256;
        mock.f64[11] = field.length > 0 ? put(field, 256) : 0;
        assert.equal(runner.call(vm, hasPtr, 4, 64, 0, 1024, 256), kOk);
        return mock.f64[0];
    };
    // Answered from VM 1's snapshot though the set is gone.
    assert.equal(checkHas(1, 'acme.cfg', ''), 1);
    assert.equal(checkHas(1, 'acme.cfg', 'ping'), 1);
    assert.equal(checkHas(1, 'acme.cfg', 'missing'), 0);
    assert.equal(checkHas(1, 'acme.lanes', ''), 1);
    assert.equal(checkHas(1, 'acme.lanes', 'crc'), 1);
    assert.equal(checkHas(2, 'acme.cfg', ''), 0);
    assert.equal(checkHas(3, 'acme.cfg', ''), 1);
    assert.equal(checkHas(3, 'acme.lanes', ''), 0);

    // take(0): a short buffer copies nothing and keeps the result.
    const rt = rts.get(1);
    const take = (token, dst, cap) => {
        mock.f64[8] = token;
        mock.f64[9] = dst;
        mock.f64[10] = cap;
        assert.equal(runner.call(1, takePtr, 3, 64, 0, 1024, 256), kOk);
        return mock.f64[0];
    };
    const buf = rt['memory']().buffer;
    new Uint8Array(buf, 600, 16).fill(0xee);
    assert.equal(rt['writeBytes'](512, 2, new Uint8Array([1, 2, 3, 4, 5, 6]), false, 'fn'), 6);
    assert.equal(take(0, 600, 4), 6, 'short buffer reports the size');
    assert.deepEqual([...new Uint8Array(buf, 600, 4)], [0xee, 0xee, 0xee, 0xee]);
    assert.equal(take(0, 600, 6), 6, 'the retry gets it');
    assert.deepEqual([...new Uint8Array(buf, 600, 6)], [1, 2, 3, 4, 5, 6]);
    assert.equal(take(0, 600, 6), 0, 'and it is gone');

    // The same for a settled async result.
    const tok = rt['startAsync'](
        0,
        0,
        'asyncShort',
        () => Promise.resolve(new Uint8Array([9, 8, 7, 6])),
        (val) => ({ 'status': val.byteLength, 'bytes': val })
    );
    await settled();
    assert.equal(take(tok, 700, 2), 4);
    assert.equal(take(tok, 700, 4), 4);
    assert.deepEqual([...new Uint8Array(buf, 700, 4)], [9, 8, 7, 6]);
    assert.equal(take(tok, 700, 4), 0);

    runner.release(1);
    runner.release(2);
    runner.release(3);

    // A job's has(): an extension granted without lane functions answers
    // has(ext, '') with 0 on a lane; one with lane functions with 1.
    const hasJob = hasJobWasm;
    const both = runner['createGrantSet'](['acme.cfg', 'acme.lanes']);
    const runHas = (id, extName) => {
        const res = runner['runJob'](
            1, id, () => hasJob(extName), 0, new Uint8Array(0), () => 0, 256, both);
        assert.equal(res.ok, true, res.error);
        return new DataView(res.output.buffer, res.output.byteOffset, 4).getUint32(0, true);
    };
    assert.equal(runHas(60, 'acme.lanes'), 1);
    assert.equal(runHas(61, 'acme.cfg'), 0, 'no lane functions: 0 on a lane');
    assert.equal(runHas(62, 'acme.none'), 0);
    runner['releaseGrantSet'](both);
}

// ---------------------------------------------------------------------------
// Lane modules calling an extension's lane functions, by extension name.
// ---------------------------------------------------------------------------

// A job calling compute(64, 2), which overflows to 6 bytes, then take(0,
// 64, 6): its output is compute's result.
function computeJobWasm(extName) {
    const jobWords = [...new Uint8Array(Uint32Array.of(64, 6).buffer)];
    const body = [
        0,
        0x41, 0xc0, 0x00,
        0x41, 2,
        0x10, 0,
        0x1a,
        0x41, 0,
        0x41, 0xc0, 0x00,
        0x41, 6,
        0x10, 1,
        0x1a,
        0x41, 16,
        0x0b,
    ];
    return moduleOf(
        section(1, vector([
            [0x60, 2, I32, I32, 1, I32],
            [0x60, 3, I32, I32, I32, 1, I32],
            [0x60, 1, I32, 1, I32],
            [0x60, 2, I32, I32, 1, I32],
        ])),
        section(2, vector([
            [...named('ffi-lane:' + extName), ...named('compute'), 0, 0],
            [...named('rive_ffi_v1'), ...named('take'), 0, 1],
        ])),
        section(3, vector([[2], [3]])),
        section(5, vector([[0x00, 1]])),
        section(7, vector([
            [...named('memory'), 2, 0],
            [...named('__rive_lane_alloc'), 0, 2],
            [...named('__rive_job_0'), 0, 3],
        ])),
        section(10, vector([
            [5, 0, 0x41, 0x80, 0x08, 0x0b],
            [body.length, ...body],
        ])),
        section(11, vector([[0, 0x41, 16, 0x0b, ...leb(jobWords.length), ...jobWords]]))
    );
}

// A worker whose start calls computeAsync(arg) and whose wake takes 4 bytes
// into 64 and finishes with them.
function computeWorkerWasm(extName, arg) {
    const F64 = 0x7c;
    const startBody = [0, 0x41, arg, 0x10, 0, 0x1a, 0x0b];
    const wakeBody = [
        0,
        0x20, 0,
        0x41, 0xc0, 0x00,
        0x41, 4,
        0x10, 1,
        0x1a,
        0x41, 1,
        0x41, 0xc0, 0x00,
        0x41, 4,
        0x10, 2,
        0x0b,
    ];
    return moduleOf(
        section(1, vector([
            [0x60, 1, I32, 1, I32],
            [0x60, 3, I32, I32, I32, 1, I32],
            [0x60, 3, I32, I32, I32, 0],
            [0x60, 1, I32, 1, I32],
            [0x60, 1, I32, 0],
            [0x60, 2, I32, I32, 0],
            [0x60, 2, I32, F64, 0],
        ])),
        section(2, vector([
            [...named('ffi-lane:' + extName), ...named('computeAsync'), 0, 0],
            [...named('rive_ffi_v1'), ...named('take'), 0, 1],
            [...named('rive_worker_v1'), ...named('finished'), 0, 2],
        ])),
        section(3, vector([[3], [4], [5], [6]])),
        section(5, vector([[0x00, 1]])),
        section(7, vector([
            [...named('memory'), 2, 0],
            [...named('__rive_lane_alloc'), 0, 3],
            [...named('__rive_lane_free'), 0, 4],
            [...named('__rive_worker_0'), 0, 5],
            [...named('__rive_worker_wake'), 0, 6],
        ])),
        section(10, vector([
            [5, 0, 0x41, 0x80, 0x08, 0x0b],
            [2, 0, 0x0b],
            [startBody.length, ...startBody],
            [wakeBody.length, ...wakeBody],
        ]))
    );
}

const encodeI32 = (n) => {
    const out = new Uint8Array(4);
    new DataView(out.buffer).setInt32(0, n, true);
    return { 'status': 4, 'bytes': out };
};

// Runs fn with console[method] collected instead of printed.
async function capturing(method, fn) {
    const lines = [];
    const saved = console[method];
    console[method] = (...args) => lines.push(args.join(' '));
    try {
        await fn();
    } finally {
        console[method] = saved;
    }
    return lines;
}

// has(mod, field) on a VM through a module importing rive_ffi_v1.has.
function hasProbe(runner, mock) {
    const hasPtr = mock.allocString('has');
    return (vm, mod, field = '') => {
        const put = (text, at) => {
            const bytes = new Uint8Array(text.length * 2);
            for (let i = 0; i < text.length; i++) {
                bytes[i * 2] = text.charCodeAt(i) & 0xff;
                bytes[i * 2 + 1] = text.charCodeAt(i) >>> 8;
            }
            mock.host.heapU8().set(bytes, 2048);
            assert.equal(runner.write(vm, at, 2048, bytes.length), 1);
            return bytes.length;
        };
        mock.f64[8] = 128;
        mock.f64[9] = put(mod, 128);
        mock.f64[10] = 256;
        mock.f64[11] = put(field, 256);
        assert.equal(runner.call(vm, hasPtr, 4, 64, 0, 1024, 256), kOk);
        return mock.f64[0];
    };
}

// ---------------------------------------------------------------------------
// 7. Registration closes when the first script VM starts; has() answers from
//    what a VM linked.
// ---------------------------------------------------------------------------
{
    const runner = installRiveScripting({});
    const mock = createMockHost();
    runner.attach(mock.host);

    assert.equal(
        runner['registerExtension']({ 'name': 'acme.early', 'createMainImports': () => ({}) }),
        true
    );
    // Valid until a VM starts, even after one registers.
    const wasm = bridgeModule([
        { mod: 'rive_ffi_v1', name: 'has', params: [I32, I32, I32, I32], results: [I32] },
    ]);
    const g = runner['createGrantSet'](['acme.early', 'acme.late']);
    runner.register(1, wasm, g);
    assert.equal(
        runner['registerExtension']({ 'name': 'acme.before', 'createMainImports': () => ({}) }),
        true
    );
    assert.equal(runner.start(1), null);

    let accepted = null;
    const warned = await capturing('warn', () => {
        accepted = runner['registerExtension']({
            'name': 'acme.late',
            'createMainImports': () => ({ 'ping': () => 1 }),
        });
    });
    assert.equal(accepted, false, 'registration closed with the first VM');
    assert.equal(warned.length, 1);
    assert.match(warned[0], /runtime extension 'acme\.late' was not registered/);
    assert.match(warned[0], /registration closed when the first script VM started/);
    // An invalid extension is still refused quietly.
    assert.equal(runner['registerExtension']({ 'name': '' }), false);

    // Neither this VM nor a later one has what never registered, though
    // both are granted it.
    const has = hasProbe(runner, mock);
    assert.equal(has(1, 'acme.early'), 1);
    assert.equal(has(1, 'acme.late'), 0);
    runner.register(2, wasm, g);
    assert.equal(runner.start(2), null);
    assert.equal(has(2, 'acme.late'), 0);
    assert.equal(has(2, 'acme.early'), 1);

    runner.release(1);
    runner.release(2);
    runner['releaseGrantSet'](g);
}

// ---------------------------------------------------------------------------
// 8. A JS call into an extension is mirrored into librive's guard; destroy
//    that throws is reported, not thrown; async calls get a signal; errors
//    of any shape become text.
// ---------------------------------------------------------------------------
{
    const entered = [];
    const runner = installRiveScripting({});
    const mock = createMockHost({
        exports: {
            '_rive_web_ffi_enter': (vm) => entered.push(['enter', vm]),
            '_rive_web_ffi_leave': (vm) => entered.push(['leave', vm]),
        },
    });
    runner.attach(mock.host);

    let rt = null;
    runner['registerExtension']({
        'name': 'acme.throwy',
        'resources': [
            {
                'name': 'Res',
                'destroy': (obj) => {
                    if (obj.how === 'null') {
                        throw Object.create(null);
                    }
                    throw new Error('nope ' + obj.how);
                },
            },
        ],
        'createMainImports': (runtime) => {
            rt = runtime;
            return {
                'ping': () => {
                    rt['enter']('acme.throwy.ping');
                    try {
                        return 5;
                    } finally {
                        rt['leave']();
                    }
                },
            };
        },
    });
    const wasm = bridgeModule([
        { mod: 'ffi:acme.throwy', name: 'ping', params: [], results: [I32] },
        { mod: 'rive_ffi_v1', name: 'release', params: [I32], results: [] },
        { mod: 'rive_ffi_v1', name: 'take', params: [I32, I32, I32], results: [I32] },
    ]);
    const g = runner['createGrantSet'](['acme.throwy']);
    runner.register(1, wasm, g);
    assert.equal(runner.start(1), null);

    // librive sees the call as natively, so a module call or collection it
    // reaches meanwhile refuses.
    const pingPtr = mock.allocString('ping');
    assert.equal(runner.call(1, pingPtr, 0, 0, 0, 1024, 256), kOk);
    assert.equal(mock.f64[0], 5);
    assert.deepEqual(entered, [
        ['enter', 1],
        ['leave', 1],
    ]);

    // Release that destroys, with destroy throwing: the script goes on.
    const releasePtr = mock.allocString('release');
    const handle = rt['mintResource']({ how: 'release' }, 0, false, 'acme.throwy.open');
    mock.f64[8] = handle;
    let outcome = -1;
    const released = await capturing('error', () => {
        outcome = runner.call(1, releasePtr, 1, 64, 0, 1024, 256);
    });
    assert.equal(outcome, kOk, 'a throwing destroy does not trap the script');
    assert.equal(released.length, 1);
    assert.match(released[0], /runtime extension 'acme\.throwy': Res\.destroy threw: nope release/);

    // Async calls get { signal, isCancelled() }: aborted when the script
    // stops waiting, and when the VM goes for one that never settles.
    const ctxs = [];
    const never = () => new Promise(() => {});
    const tokA = rt['startAsync'](0, -1, 'acme.throwy.wait', (ctx) => {
        ctxs.push(ctx);
        return never();
    }, encodeI32);
    const pinned = rt['mintResource']({ how: 'teardown' }, 0, false, 'acme.throwy.open');
    rt['startAsync'](pinned, 0, 'acme.throwy.hold', (ctx) => {
        ctxs.push(ctx);
        return never();
    }, encodeI32);
    assert.equal(ctxs.length, 2);
    assert.ok(ctxs[0]['signal'] instanceof AbortSignal);
    assert.equal(ctxs[0]['isCancelled'](), false);
    runner['ffiCancelWait'](1, tokA);
    assert.equal(ctxs[0]['signal'].aborted, true);
    assert.equal(ctxs[0]['isCancelled'](), true);
    assert.equal(ctxs[1]['isCancelled'](), false);

    // Rejections of any shape settle with text, and leave nothing unhandled.
    const odd = [Object.create(null), Symbol('sym'), { get message() { throw new Error('getter'); } }];
    const tokens = odd.map((thrown) =>
        rt['startAsync'](0, -1, 'acme.throwy.fail', () => Promise.reject(thrown), encodeI32)
    );
    await settled();
    for (const token of tokens) {
        const settledWait = mock.settledWaits.find((w) => w.token === token);
        assert.ok(settledWait !== undefined && settledWait.status < 0, 'rejected with text');
    }

    // The VM going drops the pin a never settling call held, and destroy
    // throwing there is reported too.
    const tornDown = await capturing('error', () => runner.release(1));
    assert.equal(ctxs[1]['isCancelled'](), true);
    assert.equal(tornDown.length, 1);
    assert.match(tornDown[0], /Res\.destroy threw: nope teardown/);

    // errorText itself.
    assert.equal(errorText(new Error('plain')), 'plain');
    assert.equal(errorText('text'), 'text');
    assert.equal(errorText(Object.create(null)), '[object Object]');
    assert.equal(errorText(Symbol('s')), 'Symbol(s)');
    const hostile = {
        get message() {
            throw new Error('no');
        },
        toString() {
            throw new Error('no');
        },
    };
    assert.equal(errorText(hostile), '[object Object]');
    runner['releaseGrantSet'](g);
}

// ---------------------------------------------------------------------------
// 9. Lanes on the page's thread: has() for a lane, and a worker's async call
//    by arguments (as generated bindings make it) with its signal.
// ---------------------------------------------------------------------------
{
    const runner = installRiveScripting({});
    const mock = createMockHost();
    runner.attach(mock.host);
    const seen = [];
    runner['registerExtension']({
        'name': 'acme.mainonly',
        'createMainImports': () => ({ 'ping': () => 1 }),
    });
    runner['registerExtension']({
        'name': 'acme.hash',
        'laneFields': ['compute', 'computeAsync'],
        'laneAsyncFields': ['computeAsync'],
        'createLaneImports': (rt) => ({
            'compute': () => 0,
            'computeAsync': (val) =>
                rt['startWorkerAsync'](
                    'acme.hash', 'computeAsync', [val], encodeI32, 'acme.hash.computeAsync'),
        }),
        'callAsync': (field, args, ctx) => {
            seen.push({ field, args, ctx });
            return args[0] === 0 ? new Promise(() => {}) : args[0] + 10;
        },
        'encodeAsync': (field, value) => encodeI32(value),
    });
    const g = runner['createGrantSet'](['acme.mainonly', 'acme.hash']);
    const runHas = (id, extName) => {
        const res = runner['runJob'](
            1, id, () => hasJobWasm(extName), 0, new Uint8Array(0), () => 0, 256, g);
        assert.equal(res.ok, true, res.error);
        return new DataView(res.output.buffer, res.output.byteOffset, 4).getUint32(0, true);
    };
    assert.equal(runHas(70, 'acme.mainonly'), 0, 'a lane has no main functions');
    assert.equal(runHas(71, 'acme.hash'), 1);
    assert.equal(runHas(72, 'ffi-lane:acme.hash'), 1, 'the lane prefix is stripped');
    assert.equal(runHas(73, 'ffi:acme.hash'), 0, 'a lane reaches no main module');
    assert.equal(runHas(74, 'ffi-lane:'), 0);

    let output = null;
    const natives = {
        wait: () => 0,
        stopping: () => 0,
        finished: (ok, bytes) => {
            output = bytes.slice();
        },
    };
    const started = runner['workerStart'](
        11, 75, () => computeWorkerWasm('acme.hash', 32), 0, new Uint8Array(0), natives, g);
    assert.equal(started.ok, true, started.error);
    await until(() => output !== null, 'the worker to finish');
    assert.equal(new DataView(output.buffer).getInt32(0, true), 42);
    assert.deepEqual(seen[0].args, [32]);
    runner['workerEnd'](started.id);

    // A call the worker never sees settle is aborted as the worker ends.
    output = null;
    const hung = runner['workerStart'](
        12, 76, () => computeWorkerWasm('acme.hash', 0), 0, new Uint8Array(0), natives, g);
    assert.equal(hung.ok, true, hung.error);
    assert.equal(seen.length, 2);
    assert.equal(seen[1].ctx['isCancelled'](), false);
    runner['workerEnd'](hung.id);
    assert.equal(seen[1].ctx['isCancelled'](), true);
    assert.equal(seen[1].ctx['signal'].aborted, true);
    runner['releaseGrantSet'](g);
}

// ---------------------------------------------------------------------------
// 10. A pool thread's lanes: the extension made there from its moduleUrl for
//     sync calls, a worker's async calls run on the page through librive,
//     and an extension without one failing closed.
// ---------------------------------------------------------------------------
{
    const pageMock = createMockHost();
    const threadMock = createMockHost();
    const pageCalls = [];
    const imported = [];
    const settles = [];
    const workerOfLane = new Map();
    let thread = null;

    const makeHash = (tag, where) => ({
        'name': 'acme.hash',
        'moduleUrl': 'mem://acme/hash.mjs',
        'exportName': 'makeHash',
        'moduleArgs': [0x55],
        'laneFields': ['compute', 'computeAsync'],
        'laneAsyncFields': ['computeAsync'],
        'createLaneImports': (rt) => ({
            'compute': (outPtr, outCap) => {
                rt['enter']('acme.hash.compute');
                try {
                    return rt['writeBytes'](
                        outPtr, outCap, new Uint8Array([tag, 1, 2, 3, 4, 5]), false,
                        'acme.hash.compute');
                } finally {
                    rt['leave']();
                }
            },
            'computeAsync': (val) =>
                rt['startWorkerAsync'](
                    'acme.hash',
                    'computeAsync',
                    // 7 sends what no thread can receive.
                    val === 7 ? [val, () => {}] : [val],
                    encodeI32,
                    'acme.hash.computeAsync'),
        }),
        'callAsync': (field, args, ctx) => {
            pageCalls.push({ where, field, args, ctx });
            return args[0] === 0 ? new Promise(() => {}) : Promise.resolve(args[0] + 10);
        },
        'encodeAsync': (field, value) => encodeI32(value),
    });

    const sim = simulateThread({
        importModule: async (url) => {
            imported.push(url);
            return { 'makeHash': (tag) => makeHash(tag, 'thread') };
        },
        // librive wakes the worker on its thread.
        onWorkerSettle: (lane, token, status, bytes) => {
            settles.push({ lane, token, status, bytes });
            setTimeout(() => thread['workerWake'](workerOfLane.get(lane), token, status), 0);
        },
    });
    Object.assign(pageMock.host.exports, sim.bridge(pageMock.host));
    Object.assign(threadMock.host.exports, sim.bridge(threadMock.host));
    const page = installRiveScripting({});
    page.attach(pageMock.host);
    thread = installRiveScripting(sim.threadModule);
    thread.attach(threadMock.host);

    assert.equal(page['registerExtension'](makeHash(0xaa, 'page')), true);
    assert.equal(
        page['registerExtension']({
            'name': 'acme.local',
            'laneFields': ['compute'],
            'createLaneImports': () => ({ 'compute': () => 0 }),
        }),
        true
    );
    // What a pool thread reads: how to load extensions, and grant sets.
    assert.deepEqual(JSON.parse(sim.store.get(0)), [
        { 'n': 'acme.hash', 'u': 'mem://acme/hash.mjs', 'e': 'makeHash', 'a': [0x55] },
    ]);
    const g = page['createGrantSet'](['acme.hash', { 'name': 'acme.local', 'config': 'c' }]);
    assert.deepEqual(JSON.parse(sim.store.get(g)), {
        'g': [['acme.hash', ''], ['acme.local', 'c']],
    });

    // Idle threads load as the page attaches them; prepare() waits for it.
    let hooked = 0;
    const onNew = () => hooked++;
    page['attachThreads'](() => [sim.worker], () => null, () => [sim.worker], onNew);
    page['attachThreads'](() => [sim.worker], () => null, () => [sim.worker], onNew);
    assert.equal(hooked, 1, 'new threads are hooked once');
    await page.prepare();
    assert.deepEqual(imported, ['mem://acme/hash.mjs']);

    // A job's sync call runs on the thread's own instance. Its first lane
    // says once why a granted extension stays unlinked there.
    let job = null;
    const firstWarned = await capturing('warn', () => {
        job = thread['runJob'](
            1, 80, () => computeJobWasm('acme.hash'), 0, new Uint8Array(0), () => 0, 256, g);
    });
    assert.equal(job.ok, true, job.error);
    assert.equal(firstWarned.length, 1);
    assert.match(
        firstWarned[0],
        /'acme\.local' is not loaded on this worker thread \(it has no moduleUrl/
    );
    assert.deepEqual([...job.output], [0x55, 1, 2, 3, 4, 5]);

    // Ungranted there, as natively.
    const denied = thread['runJob'](
        2, 80, () => computeJobWasm('acme.hash'), 0, new Uint8Array(0), () => 0, 256, 0);
    assert.equal(denied.ok, false);
    assert.match(denied.error, /acme\.hash\.compute: extension is not granted to this file/);

    // Without a moduleUrl the extension is not on the thread: it fails
    // closed, said once.
    let local = null;
    const localWarned = await capturing('warn', () => {
        local = thread['runJob'](
            3, 81, () => computeJobWasm('acme.local'), 0, new Uint8Array(0), () => 0, 256, g);
        thread['runJob'](
            3, 81, () => computeJobWasm('acme.local'), 0, new Uint8Array(0), () => 0, 256, g);
    });
    assert.equal(local.ok, false);
    assert.match(local.error, /runtime extension 'acme\.local' is not loaded on this thread/);
    assert.deepEqual(localWarned, []);

    // A worker's async call runs on the page, and its result reaches the
    // worker through librive.
    let tokens = 1000;
    let output = null;
    const natives = {
        ffiMintWait: () => tokens++,
        ffiSettleWait: () => assert.fail('a pool thread settles through the bridge'),
        wait: () => 0,
        stopping: () => 0,
        finished: (ok, bytes) => {
            output = bytes.slice();
        },
    };
    const startWorker = (lane, arg) => {
        const started = thread['workerStart'](
            lane, 82 + arg, () => computeWorkerWasm('acme.hash', arg), 0, new Uint8Array(0),
            natives, g);
        assert.equal(started.ok, true, started.error);
        workerOfLane.set(lane, started.id);
        return started.id;
    };
    const first = startWorker(20, 32);
    await until(() => output !== null, 'the worker to finish');
    assert.equal(new DataView(output.buffer).getInt32(0, true), 42);
    assert.deepEqual(
        pageCalls.map(({ where, field, args }) => ({ where, field, args })),
        [{ where: 'page', field: 'computeAsync', args: [32] }]
    );
    assert.equal(sim.calls.size, 0);
    thread['workerEnd'](first);

    // What cannot be posted settles the call with the reason.
    output = null;
    const unclonable = startWorker(21, 7);
    await until(() => output !== null, 'the worker to finish');
    const rejected = settles.at(-1);
    assert.ok(rejected.status < 0);
    assert.match(readUtf16Raw(rejected.bytes.buffer, 0, rejected.bytes.byteLength), /could not be cloned/);
    thread['workerEnd'](unclonable);

    // A worker ending drops its calls in librive, and the page's signal
    // aborts.
    const hung = startWorker(22, 0);
    await until(() => pageCalls.length === 2, 'the call to reach the page');
    const ctx = pageCalls[1].ctx;
    assert.equal(ctx['isCancelled'](), false);
    thread['workerEnd'](hung);
    assert.equal(sim.dropped.length, 1);
    assert.equal(ctx['isCancelled'](), true, 'librive no longer holds the call');
    await until(() => ctx['signal'].aborted, 'the page to hear of the cancel');

    // The page's grant set going drops it from the store.
    page['releaseGrantSet'](g);
    assert.equal(sim.store.has(g), false);
}

// ---------------------------------------------------------------------------
// A module picks the names it imports: librive hears only well formed ones
// ---------------------------------------------------------------------------
{
    const asked = new Set();
    const runner = installRiveScripting({});
    const mock = createMockHost({
        tableFunction: () => null,
        exports: {
            _rive_web_ffi_natives: (namePtr) => {
                asked.add(mock.strings.get(namePtr));
                return 0;
            },
        },
    });
    runner.attach(mock.host);
    const wasm = bridgeModule([
        { mod: 'ffi:acme.none', name: 'f', params: [], results: [I32] },
        { mod: 'ffi:' + 'a'.repeat(100000), name: 'g', params: [], results: [I32] },
        { mod: 'ffi:bad name', name: 'h', params: [], results: [I32] },
    ]);
    runner.register(1, wasm, 0);
    assert.equal(runner.start(1), null);
    assert.deepEqual([...asked], ['acme.none']);
}

// ---------------------------------------------------------------------------
// A module that imports from __proto__ or constructor changes no object of the
// page
// ---------------------------------------------------------------------------
{
    const runner = installRiveScripting({});
    const mock = createMockHost();
    runner.attach(mock.host);
    const wasm = bridgeModule(
        ['__proto__', 'constructor'].map((mod) => ({
            mod,
            name: 'polluted',
            exportName: 'from ' + mod,
            params: [],
            results: [I32],
        }))
    );
    runner.register(1, wasm, 0);
    assert.equal(runner.start(1), null);
    assert.equal({}.polluted, undefined);
    assert.equal(Object.polluted, undefined);

    const freezer = new WebAssembly.Module(
        bridgeModule([{ mod: 'constructor', name: 'freeze', params: [], results: [I32] }])
    );
    const member = memberImports(freezer, null, {}, 0);
    assert.notEqual(member['constructor']['freeze'], Object.freeze);
}

// ---------------------------------------------------------------------------
// A name every object inherits is still unlinked, in a namespace the host
// provides or one it does not
// ---------------------------------------------------------------------------
{
    const inherited = ['rive_rt_v1', 'acme.none'].map((mod) => ({
        mod,
        name: 'hasOwnProperty',
        exportName: 'from ' + mod,
        params: [],
        results: [I32],
    }));
    const wasm = bridgeModule(inherited);
    const module = new WebAssembly.Module(wasm);
    const trap = /unlinked/;

    const asked = [];
    const lane = instantiateLane({
        module,
        log: () => {},
        shared: () => ({}),
        unlinked: (mod, name) => {
            asked.push(`${mod}.${name}`);
            return () => {
                throw new Error('unlinked');
            };
        },
    });
    assert.equal(lane.error, undefined);
    assert.deepEqual(
        asked,
        inherited.map(({ mod, name }) => `${mod}.${name}`)
    );
    const member = memberImports(module, null, {}, 0);
    for (const { mod, name, exportName } of inherited) {
        assert.throws(() => lane.exports[exportName](), trap);
        assert.throws(() => member[mod][name](), /called the host/);
    }

    const runner = installRiveScripting({});
    const mock = createMockHost();
    runner.attach(mock.host);
    runner.register(1, wasm, 0);
    assert.equal(runner.start(1), null);
    for (const { mod, name, exportName } of inherited) {
        const at = mock.allocString(exportName);
        assert.equal(runner.call(1, at, 0, 0, 0, 1024, 256), kTrapped);
        assert.ok(mock.strings.get(1024).includes(name), mod);
    }
}

// ---------------------------------------------------------------------------
// A module picks its export names: only ones a flag could have reach librive,
// one at a time
// ---------------------------------------------------------------------------
{
    const announced = [];
    let top = 0;
    let peak = 0;
    const runner = installRiveScripting({});
    const mock = createMockHost({
        stackSave: () => top,
        stackAlloc: (size) => {
            top += size;
            peak = Math.max(peak, top);
            return 256;
        },
        stackRestore: (mark) => {
            top = mark;
        },
        exports: {
            _rive_web_vm_module_export: (vm, ptr) => {
                announced.push(mock.strings.get(ptr));
            },
        },
    });
    runner.attach(mock.host);
    const body = [0x00, 0x41, 0x00, 0x0b];
    const flags = ['__riveUtf16Strings', '__riveFuelCheck', '__riveFuelShift'];
    const wasm = bridgeModule(
        [],
        [...flags, '__rive' + 'a'.repeat(100000), 'plain'].map((name) => ({
            name,
            params: [],
            results: [I32],
            body,
        }))
    );
    runner.register(1, wasm, 0);
    assert.equal(runner.start(1), null);
    assert.deepEqual(announced, flags);
    assert.equal(
        peak,
        Math.max(...flags.map((name) => name.length * 3 + 1)),
        'one name on the stack at a time'
    );
}

// ---------------------------------------------------------------------------
// A C++ extension's function called with the wrong type traps the module. Any
// other throw, or one with the call under way, faults the host
// ---------------------------------------------------------------------------
{
    const I64 = 0x7e;
    // (env: i32, value: i32) -> i32, as an adapter.
    const adapterOf = (body) =>
        new WebAssembly.Instance(
            new WebAssembly.Module(
                new Uint8Array(
                    moduleOf(
                        section(1, vector([[0x60, 2, I32, I32, 1, I32]])),
                        section(3, vector([[0]])),
                        section(7, vector([[...named('f'), 0, 0]])),
                        section(10, vector([[body.length, ...body]]))
                    )
                )
            )
        ).exports.f;
    const returning = adapterOf([0x00, 0x20, 0x01, 0x0b]);
    const trapping = adapterOf([0x00, 0x00, 0x0b]);
    const kRows = 2048;
    const kOut = 2032;
    const kHostFault = 3;
    const cases = [
        { adapter: returning, param: I64, inCall: 0, outcome: kTrapped, trap: /BigInt/ },
        { adapter: returning, param: I64, inCall: 1, outcome: kHostFault, trap: /BigInt/ },
        { adapter: trapping, param: I32, inCall: 0, outcome: kHostFault, trap: /unreachable/ },
    ];
    for (const { adapter, param, inCall, outcome, trap } of cases) {
        const runner = installRiveScripting({});
        const mock = createMockHost({
            stackAlloc: (size) => (size === 8 ? kOut : 256),
            tableFunction: () => adapter,
            exports: {
                _rive_web_ffi_natives: (namePtr, lane, out) => {
                    const words = new Uint32Array(mock.heap);
                    words[out >>> 2] = kRows;
                    words[(out >>> 2) + 1] = lane ? 0 : 1;
                    words[kRows >>> 2] = fieldPtr;
                    return 1;
                },
                _rive_web_ffi_in_call: () => inCall,
            },
        });
        const fieldPtr = mock.allocString('f');
        runner.attach(mock.host);
        const wasm = bridgeModule(
            [
                { mod: 'ffi:acme.native', name: 'f', params: [param], results: [I32] },
                { mod: 'rive_ffi_v1', name: 'take', params: [I32, I32, I32], results: [I32] },
            ],
            [
                {
                    name: 'callIt',
                    params: [],
                    results: [I32],
                    body: [0x00, param === I64 ? 0x42 : 0x41, 0x01, 0x10, 0x00, 0x0b],
                },
            ]
        );
        runner.register(1, wasm, runner['createGrantSet'](['acme.native']));
        assert.equal(runner.start(1), null);
        const trapPtr = 1024;
        assert.equal(
            runner.call(1, mock.allocString('callIt'), 0, 0, 0, trapPtr, 256),
            outcome
        );
        assert.match(mock.strings.get(trapPtr), trap);
        if (outcome === kTrapped) {
            // The call that never ran left no result, so librive is not asked.
            const asked = mock.hostCalls.length;
            mock.f64.fill(0, 8, 11);
            assert.equal(runner.call(1, mock.allocString('take'), 3, 64, 0, trapPtr, 256), kOk);
            assert.equal(mock.f64[0], 0);
            assert.equal(mock.hostCalls.length, asked);
        }
    }
}

console.log('ffi runner ok');
