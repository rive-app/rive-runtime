// The JS half of the browser scripting lane. Script modules run on the
// browser's own wasm engine; librive reaches them through the EM_JS calls in
// browser_scripting_vm.cpp, which forward to the runner installed here.
//
// Loading a file is two steps. File::import makes each script VM and
// registers its module bytes here, without instantiating. The host then
// awaits prepare(), which compiles and instantiates every registered module
// asynchronously, and only then asks librive to start the file's scripts.
// A host that skips prepare() still works where the browser allows
// synchronous compilation on the calling thread: start() instantiates inline.
//
// Hosts link rive_scripting_pre.js, generated from this file, into their
// emscripten build with --pre-js. It installs the runner by itself, so a
// host only does:
//   ... import a file ...
//   await Module.riveScripting.prepare();
//   ... start the file's scripts ...
import {
    createRiveModuleImports,
    bindRiveHostCalls,
    unlinkedImport,
} from './rive_module_imports.mjs';
import {
    kFrameMinorExport,
    kLaneEntryPrefixes,
    kLaneResetExport,
    kLaneSections,
    kLaneStates,
    kLiftedStartExport,
    kProcessorEventLog,
    kProcessorInitMs,
    kProcessorNode,
    kWorkerWakeExport,
    laneImportError,
    laneImportRefusal,
} from './rive_lane_imports.mjs';
import {
    kHoldBlocks,
    kHoldEnded,
    kHoldEnding,
    kPageRingAhead,
    kPageRingRead,
    kPageRingWritten,
    kHoldStarting,
    kHoldWords,
} from './rive_shared_layout.mjs';
import { createSharedLaneImports, releaseSharedLane } from './rive_shared_lane.mjs';
import { createParallel } from './rive_parallel.mjs';
import {
    enterLane,
    errorText,
    instantiateLane,
    monotonicNow,
    ownNames,
    startLane,
    startProcessorLane,
} from './rive_lane.mjs';

// WasmScriptingVM::CallOutcome, then the browser's own host fault.
const kOk = 0;
const kMissing = 1;
const kTrapped = 2;
const kHostFault = 3;

// One function returning v128.const zero, then one returning the relaxed
// swizzle of two: the smallest modules each SIMD flavor needs.
const kV128Zero = [0xfd, 0x0c, ...new Array(16).fill(0)];
const kSimdProbe = probeModule([...kV128Zero]);
const kRelaxedSimdProbe = probeModule([
    ...kV128Zero,
    ...kV128Zero,
    0xfd,
    0x80,
    0x02,
]);

function probeModule(body) {
    const code = [0, ...body, 0x0b];
    return new Uint8Array([
        0x00, 0x61, 0x73, 0x6d, 1, 0, 0, 0,
        // One type, () -> v128, and one function of it.
        1, 5, 1, 0x60, 0, 1, 0x7b,
        3, 2, 1, 0,
        10, code.length + 2, 1, code.length, ...code,
    ]);
}

// Index immediates of the 0xfc ops by sub-opcode: none for the saturating
// truncations, then memory.init through table.fill.
const kBulkIndices = [0, 0, 0, 0, 0, 0, 0, 0, 2, 1, 2, 1, 2, 1, 2, 1, 1, 1];
// The ops past the variable accesses that take one LEB.
const kOneLebOps = [0x0c, 0x0d, 0x10, 0x12, 0x3f, 0x40, 0x41, 0x42, 0xd0, 0xd2];

// The SIMD a module's types and code need: 2 for relaxed, 1 for plain, 0 for
// none, or -1 when they hold what this walk does not read.
function simdNeeded(bytes) {
    let needed = 0;
    let at = 8;
    const need = (flavor) => {
        needed = Math.max(needed, flavor);
    };
    const next = () => {
        const [value, end] = readLeb(bytes, at);
        at = end;
        return value;
    };
    const memarg = () => {
        if (next() & 0x40) {
            next();
        }
        next();
    };
    // False for a reference type with a heap type, which takes more bytes.
    const valueType = () => {
        const type = bytes[at++];
        if (type === 0x7b) {
            need(1);
        }
        return type !== 0x63 && type !== 0x64;
    };
    const instruction = () => {
        const op = bytes[at++];
        if (op === 0xfd) {
            const sub = next();
            need(sub >= 0x100 && sub <= 0x113 ? 2 : 1);
            if (sub <= 0x0b || sub === 0x5c || sub === 0x5d) {
                memarg();
            } else if (sub === 0x0c || sub === 0x0d) {
                at += 16;
            } else if (sub >= 0x15 && sub <= 0x22) {
                at += 1;
            } else if (sub >= 0x54 && sub <= 0x5b) {
                memarg();
                at += 1;
            }
        } else if (op === 0xfc) {
            const sub = next();
            if (sub >= kBulkIndices.length) {
                return false;
            }
            for (let i = 0; i < kBulkIndices[sub]; i++) {
                next();
            }
        } else if (op === 0xfe) {
            // atomic.fence takes a byte, the other atomics a memarg.
            if (next() === 3) {
                at += 1;
            } else {
                memarg();
            }
        } else if (op >= 0x28 && op <= 0x3e) {
            memarg();
        } else if (op >= 0x02 && op <= 0x04) {
            // A block type: one byte, or a type index.
            if (bytes[at] === 0x7b) {
                need(1);
            }
            next();
        } else if (op === 0x0e) {
            for (let labels = next(); labels >= 0 && at < bytes.length; labels--) {
                next();
            }
        } else if (op === 0x1c) {
            for (let types = next(); types > 0 && at < bytes.length; types--) {
                if (!valueType()) {
                    return false;
                }
            }
        } else if (op === 0x11 || op === 0x13) {
            next();
            next();
        } else if (op === 0x43 || op === 0x44) {
            at += op === 0x43 ? 4 : 8;
        } else if ((op >= 0x20 && op <= 0x26) || kOneLebOps.includes(op)) {
            next();
        } else if (!(op <= 0x01 || op === 0x05 || op === 0x0b || op === 0x0f ||
                op === 0x1a || op === 0x1b || op === 0xd1 ||
                (op >= 0x45 && op <= 0xc4))) {
            return false;
        }
        return true;
    };
    while (at < bytes.length) {
        const id = bytes[at];
        const [size, body] = readLeb(bytes, at + 1);
        at = body;
        if (id === 1) {
            for (let types = next(); types > 0 && at < bytes.length; types--) {
                // Function types only: params, then results.
                if (bytes[at++] !== 0x60) {
                    return -1;
                }
                for (let list = 0; list < 2; list++) {
                    for (let n = next(); n > 0 && at < bytes.length; n--) {
                        if (!valueType()) {
                            return -1;
                        }
                    }
                }
            }
        } else if (id === 10) {
            for (let bodies = next(); bodies > 0 && at < bytes.length; bodies--) {
                const end = Math.min(next() + at, bytes.length);
                for (let locals = next(); locals > 0 && at < end; locals--) {
                    next();
                    if (!valueType()) {
                        return -1;
                    }
                }
                while (at < end) {
                    if (!instruction()) {
                        return -1;
                    }
                }
            }
        }
        at = body + size;
    }
    return needed;
}

function readLeb(bytes, at) {
    let value = 0;
    let shift = 0;
    let byte;
    do {
        byte = bytes[at++];
        value |= (byte & 0x7f) << shift;
        shift += 7;
    } while (byte & 0x80);
    return [value >>> 0, at];
}

function leb(value) {
    const out = [];
    do {
        const byte = value & 0x7f;
        value >>>= 7;
        out.push(value ? byte | 0x80 : byte);
    } while (value);
    return out;
}

// Each section of a module: its id, where it starts, its body and its end.
function sectionsOf(bytes) {
    const sections = [];
    for (let at = 8; at < bytes.length; ) {
        const [size, body] = readLeb(bytes, at + 1);
        sections.push({ id: bytes[at], at, body, end: body + size });
        at = body + size;
    }
    return sections;
}

const kLaneSectionNames = kLaneSections.map(([name]) =>
    Array.from(name, (c) => c.charCodeAt(0))
);

// The lane modules a script module carries in its custom sections.
function laneModulesOf(bytes) {
    const lanes = [];
    for (const section of sectionsOf(bytes)) {
        if (section.id !== 0) {
            continue;
        }
        const [length, name] = readLeb(bytes, section.body);
        const named = (wanted) =>
            wanted.length === length && wanted.every((c, i) => bytes[name + i] === c);
        if (kLaneSectionNames.some(named)) {
            lanes.push(bytes.subarray(name + length, section.end));
        }
    }
    return lanes;
}

// rasc runs every script's top level in the module's start function, and a
// top level can pass memory to the host. The module's memory is an export,
// which the page cannot reach until start has returned. So the start section
// is dropped and its function exported, for the runner to call once the
// instance and its memory exist. Modules without one come back untouched.
// Lane modules are cached by these bytes, so they must match wasm_lane.cpp's.
function liftStart(bytes) {
    const all = sectionsOf(bytes);
    const start = all.find((section) => section.id === 8);
    const sections = all.filter((section) => section !== start);
    if (start === undefined || !sections.some((section) => section.id === 7)) {
        return bytes;
    }
    const startFunction = readLeb(bytes, start.body)[0];
    const parts = [bytes.subarray(0, 8)];
    for (const section of sections) {
        let body = bytes.subarray(section.body, section.end);
        if (section.id === 7) {
            const [count, first] = readLeb(bytes, section.body);
            const name = Array.from(kLiftedStartExport, (c) => c.charCodeAt(0));
            body = Uint8Array.from([
                ...leb(count + 1),
                ...bytes.subarray(first, section.end),
                ...leb(name.length),
                ...name,
                0,
                ...leb(startFunction),
            ]);
        }
        parts.push(Uint8Array.from([section.id, ...leb(body.length)]), body);
    }
    const out = new Uint8Array(parts.reduce((sum, part) => sum + part.length, 0));
    let at = 0;
    for (const part of parts) {
        out.set(part, at);
        at += part.length;
    }
    return out;
}

// A parallel module declares a shared memory up to wasm32's limit, which a
// browser would set aside whole and which needs cross origin isolation. Its
// memory moves to an import instead, so the runner picks the memory to give
// it: shared up to what the device can set aside, else unshared, where its
// parts run one at a time. Every other module comes back untouched.
const kMemoryImport = ['rive_parallel_v1', 'memory'];
const kSharedTryPages = 32768;

// What a file in a Worker and its page share of its ask for an output: these
// words, then the text of a refusal.
export const kRemoteAnswered = 0;
const kRemoteRate = 1;
const kRemoteState = 2;
export const kRemoteRefusal = 3;
export const kRemoteWords = 4;
export const kRemoteTextBytes = 240;

export function importMemory(bytes) {
    const all = sectionsOf(bytes);
    const memory = all.find((section) => section.id === 5);
    const imports = all.find((section) => section.id === 2);
    if (memory === undefined || imports === undefined) {
        return { bytes, memory: null };
    }
    let [count, at] = readLeb(bytes, memory.body);
    const flags = bytes[at++];
    if (count !== 1 || (flags & 2) === 0) {
        return { bytes, memory: null };
    }
    const [initial, afterInitial] = readLeb(bytes, at);
    const declared = flags & 1 ? readLeb(bytes, afterInitial)[0] : 65536;
    const shared =
        typeof SharedArrayBuffer === 'function' &&
        globalThis.crossOriginIsolated !== false;
    let maximum = declared;
    let created = null;
    if (shared) {
        // Halving down to what the module needs, as a 32-bit browser or one
        // short of address space refuses a large reservation.
        maximum = Math.min(declared, kSharedTryPages);
        for (;;) {
            try {
                // Quoted, as closure renames a key its externs lack.
                created = new WebAssembly.Memory({
                    'initial': initial,
                    'maximum': maximum,
                    'shared': shared,
                });
                break;
            } catch (error) {
                if (!(error instanceof RangeError) || maximum <= initial) {
                    throw error;
                }
                maximum = Math.max(initial, maximum >>> 1);
            }
        }
    } else {
        created = new WebAssembly.Memory({ initial, maximum });
    }
    const name = (text) => [...leb(text.length), ...Array.from(text, (c) => c.charCodeAt(0))];
    const entry = [
        ...name(kMemoryImport[0]),
        ...name(kMemoryImport[1]),
        2,
        shared ? 3 : 1,
        ...leb(initial),
        ...leb(maximum),
    ];
    const [importCount, first] = readLeb(bytes, imports.body);
    const parts = [bytes.subarray(0, 8)];
    for (const section of all) {
        if (section === memory) {
            continue;
        }
        let body = bytes.subarray(section.body, section.end);
        if (section === imports) {
            body = Uint8Array.from([
                ...leb(importCount + 1),
                ...bytes.subarray(first, section.end),
                ...entry,
            ]);
        }
        parts.push(Uint8Array.from([section.id, ...leb(body.length)]), body);
    }
    const out = new Uint8Array(parts.reduce((sum, part) => sum + part.length, 0));
    let offset = 0;
    for (const part of parts) {
        out.set(part, offset);
        offset += part.length;
    }
    return { bytes: out, memory: created };
}

// A member of a parallel module shares the memory the page's instance already
// filled, so its data segments are made passive, which instantiating leaves
// alone. Its start is already lifted out.
export function passiveData(bytes) {
    const all = sectionsOf(bytes);
    const data = all.find((section) => section.id === 11);
    if (data === undefined) {
        return bytes;
    }
    let [count, at] = readLeb(bytes, data.body);
    const body = [Uint8Array.from(leb(count))];
    for (let i = 0; i < count; i++) {
        let flags;
        [flags, at] = readLeb(bytes, at);
        if (flags === 2) {
            at = readLeb(bytes, at)[1];
        }
        // The offset is one constant instruction and end.
        if (flags !== 1) {
            for (let op = bytes[at++]; op !== 0x0b; op = bytes[at++]) {
                at = readLeb(bytes, at)[1];
            }
        }
        const [length, first] = readLeb(bytes, at);
        body.push(Uint8Array.from([1, ...leb(length)]), bytes.subarray(first, first + length));
        at = first + length;
    }
    const parts = [bytes.subarray(0, 8)];
    for (const section of all) {
        const sectionBody =
            section === data ? concatBytes(body) : bytes.subarray(section.body, section.end);
        parts.push(Uint8Array.from([section.id, ...leb(sectionBody.length)]), sectionBody);
    }
    return concatBytes(parts);
}

function concatBytes(parts) {
    const out = new Uint8Array(parts.reduce((sum, part) => sum + part.length, 0));
    let at = 0;
    for (const part of parts) {
        out.set(part, at);
        at += part.length;
    }
    return out;
}

// Args by index: spreading a subarray of the heap cost more than the call.
function callExport(fn, args, at, argc) {
    switch (argc) {
        case 0:
            return fn();
        case 1:
            return fn(args[at]);
        case 2:
            return fn(args[at], args[at + 1]);
        case 3:
            return fn(args[at], args[at + 1], args[at + 2]);
        case 4:
            return fn(args[at], args[at + 1], args[at + 2], args[at + 3]);
        case 5:
            return fn(args[at], args[at + 1], args[at + 2], args[at + 3],
                args[at + 4]);
        case 6:
            return fn(args[at], args[at + 1], args[at + 2], args[at + 3],
                args[at + 4], args[at + 5]);
        case 7:
            return fn(args[at], args[at + 1], args[at + 2], args[at + 3],
                args[at + 4], args[at + 5], args[at + 6]);
        case 8:
            return fn(args[at], args[at + 1], args[at + 2], args[at + 3],
                args[at + 4], args[at + 5], args[at + 6], args[at + 7]);
        default:
            return fn(...args.subarray(at, at + argc));
    }
}

export function installRiveScripting(Module) {
    // Primitives over the librive heap and exports, handed over by librive
    // itself on first use because only code inside it can see them.
    let host = null;
    // A pool thread's own clock starts late, so lanes read the page's, as
    // native lanes share one steady clock.
    let laneNow = monotonicNow;
    const vms = new Map();
    // JS FFI extensions and per-file grant sets. A grant set is
    // { refCount, vmRefs, grants: Map(name -> config) }, reference counted
    // as natively: the host holds one reference from createGrantSet and a
    // file (librive's File::import) retains its own. A VM registered with it
    // holds it too (vmRefs), only so the lanes it starts find it, as native
    // lanes share their VM's snapshot: a VM registered once refCount is gone
    // is granted nothing.
    //
    // Every thread runs its own copy of this runner. The page's registers
    // extensions and owns the grant sets; it mirrors both into librive's
    // shared heap (rive_web_ffi_store_*), where a pool thread reads a lane's
    // grants as the lane starts and finds the module each extension loads
    // from on threads (its moduleUrl), since JS objects cannot cross.
    const ffiExtensions = new Map();
    const ffiGrantSets = new Map();
    let nextFfiGrantSetId = 1;
    let nextFfiTypeId = 1;
    // As natively, registration closes when the first script VM starts:
    // every VM and lane links the same set of extensions.
    let ffiRegistrationClosed = false;
    const kFfiJsBit = 0x800000;
    const kFfiSlotMask = 0x7fffff;
    const kFfiMaxSlotIndex = 0x7ffffe;
    const kFfiRetiredLimit = 65536;
    // The store key of the extension descriptors; grant sets use their id.
    const kFfiStoreExtensions = 0;
    // How long prepare() waits for idle pool threads to load extensions.
    const kFfiPreloadTimeoutMs = 3000;
    // Grant snapshots a pool thread read from the store, by grant set id.
    const kFfiThreadSnapshotCache = 64;

    // Objects extensions minted that a handle or an async call still holds,
    // shared by every VM on this thread as natively: an object minted twice
    // is one pin, destroyed once after its last holder. Objects (and
    // symbols) by identity; other primitives by (type id, value), so equal
    // numbers from different resource types never meet.
    const ffiLiveObjects = new Map();
    const ffiLivePrimitives = new Map();

    const ffiIsIdentityKey = (value) =>
        (typeof value === 'object' && value !== null) ||
        typeof value === 'function' ||
        typeof value === 'symbol';

    // A field's name without its declaration digest.
    const ffiBaseName = (field) => {
        const at = field.indexOf('@');
        return at < 0 ? field : field.slice(0, at);
    };

    // UTF-16LE helpers without TextDecoder/TextEncoder or BigInt.
    function ffiDecodeUtf16Le(buffer, ptr, byteLength) {
        if (byteLength === 0) {
            return '';
        }
        const count = byteLength >>> 1;
        let units;
        if ((ptr & 1) === 0) {
            units = new Uint16Array(buffer, ptr, count);
        } else {
            const view = new DataView(buffer, ptr, byteLength);
            units = new Uint16Array(count);
            for (let i = 0; i < count; i++) {
                units[i] = view.getUint16(i * 2, true);
            }
        }
        let out = '';
        for (let i = 0; i < units.length; i += 4096) {
            out += String.fromCharCode.apply(null, units.subarray(i, i + 4096));
        }
        return out;
    }

    function ffiEncodeUtf16Le(text) {
        const len = text.length;
        const out = new Uint8Array(len * 2);
        for (let i = 0; i < len; i++) {
            const code = text.charCodeAt(i);
            out[i * 2] = code & 0xff;
            out[i * 2 + 1] = code >>> 8;
        }
        return out;
    }

    function ffiWriteUtf16Le(buffer, outPtr, text) {
        const len = text.length;
        if (len === 0) {
            return;
        }
        if ((outPtr & 1) === 0) {
            const dst = new Uint16Array(buffer, outPtr, len);
            for (let i = 0; i < len; i++) {
                dst[i] = text.charCodeAt(i);
            }
        } else {
            const dst = new Uint8Array(buffer, outPtr, len * 2);
            for (let i = 0; i < len; i++) {
                const code = text.charCodeAt(i);
                dst[i * 2] = code & 0xff;
                dst[i * 2 + 1] = code >>> 8;
            }
        }
    }

    // A rejection's settle status and its UTF-16 message, as natively.
    function ffiRejection(error) {
        const bytes = ffiEncodeUtf16Le(errorText(error));
        return { status: -(bytes.byteLength + 1), bytes };
    }

    // An extension's destroy never unwinds into the script that released
    // its object, nor into the frame collector that reaped it.
    function ffiDestroy(pin) {
        if (typeof pin.destroy !== 'function') {
            return;
        }
        try {
            pin.destroy(pin.obj);
        } catch (error) {
            console.error(
                "rive: runtime extension '" + pin.extName + "': " + pin.resName +
                    '.destroy threw: ' + errorText(error)
            );
        }
    }

    function ffiAcquirePin(obj, typeId, destroy, extName, resName, fnName) {
        let byType = null;
        let pin;
        if (ffiIsIdentityKey(obj)) {
            pin = ffiLiveObjects.get(obj);
        } else {
            byType = ffiLivePrimitives.get(typeId);
            pin = byType?.get(obj);
        }
        if (pin !== undefined) {
            if (pin.typeId !== typeId) {
                throw new Error(
                    fnName + ': extension returned a live resource under a different type'
                );
            }
            pin.refs++;
            return pin;
        }
        pin = { obj, typeId, destroy, extName, resName, refs: 1 };
        if (byType === null && !ffiIsIdentityKey(obj)) {
            byType = new Map();
            ffiLivePrimitives.set(typeId, byType);
        }
        (byType ?? ffiLiveObjects).set(obj, pin);
        return pin;
    }

    function ffiUnrefPin(pin) {
        if (pin.refs <= 0 || --pin.refs > 0) {
            return;
        }
        if (ffiIsIdentityKey(pin.obj)) {
            if (ffiLiveObjects.get(pin.obj) === pin) {
                ffiLiveObjects.delete(pin.obj);
            }
        } else {
            const byType = ffiLivePrimitives.get(pin.typeId);
            if (byType?.get(pin.obj) === pin) {
                byType.delete(pin.obj);
                if (byType.size === 0) {
                    ffiLivePrimitives.delete(pin.typeId);
                }
            }
        }
        ffiDestroy(pin);
    }

    // A VM's handles: each slot holds one reference to a pin.
    function ffiCreateResourceTable(retiredLimit = kFfiRetiredLimit) {
        const slots = [];
        const freeSlots = [];
        const retiredSlots = [];

        function invalidHandle(fnName) {
            throw new Error(fnName + ': invalid or stale resource handle');
        }

        function resolveSlot(handle, typeId, nullable, fnName) {
            handle >>>= 0;
            if (handle === 0) {
                if (nullable) {
                    return null;
                }
                invalidHandle(fnName);
            }
            if ((handle & kFfiJsBit) === 0 || (handle & 0x80000000) !== 0) {
                invalidHandle(fnName);
            }
            const rawIdx = handle & kFfiSlotMask;
            if (rawIdx === 0) {
                invalidHandle(fnName);
            }
            const slotIndex = rawIdx - 1;
            if (slotIndex >= slots.length) {
                invalidHandle(fnName);
            }
            const slot = slots[slotIndex];
            const gen = (handle >>> 24) & 0x7f;
            if (slot.pin === null || slot.gen !== gen || slot.typeId !== typeId) {
                invalidHandle(fnName);
            }
            return slot;
        }

        const handleOf = (slot, slotIndex) =>
            ((((slot.gen & 0x7f) << 24) | kFfiJsBit | (slotIndex + 1)) >>> 0);

        function releaseHandle(handle) {
            handle >>>= 0;
            if (handle === 0 || (handle & kFfiJsBit) === 0 || (handle & 0x80000000) !== 0) {
                return;
            }
            const rawIdx = handle & kFfiSlotMask;
            if (rawIdx === 0 || rawIdx - 1 >= slots.length) {
                return;
            }
            const slotIndex = rawIdx - 1;
            const slot = slots[slotIndex];
            const gen = (handle >>> 24) & 0x7f;
            if (slot.pin === null || slot.gen !== gen) {
                return;
            }
            const pin = slot.pin;
            slot.pin = null;
            slot.typeId = 0;
            const nextGen = (slot.gen + 1) & 0x7f;
            slot.gen = nextGen;
            if (nextGen === 0) {
                retiredSlots.push(slotIndex);
                if (retiredSlots.length > retiredLimit) {
                    freeSlots.push(retiredSlots.shift());
                }
            } else {
                freeSlots.push(slotIndex);
            }
            ffiUnrefPin(pin);
        }

        return {
            mint(obj, typeId, destroy, nullable, fnName, extName, resName) {
                if (obj === null || obj === undefined) {
                    if (nullable) {
                        return 0;
                    }
                    throw new Error(fnName + ': expected non-null resource');
                }
                // A type mismatch traps before any slot moves.
                const pin = ffiAcquirePin(obj, typeId, destroy, extName, resName, fnName);
                let slotIndex;
                if (freeSlots.length > 0) {
                    slotIndex = freeSlots.pop();
                } else if (slots.length <= kFfiMaxSlotIndex) {
                    slotIndex = slots.length;
                    slots.push({ pin: null, typeId: 0, gen: 0 });
                } else if (retiredSlots.length > 0) {
                    slotIndex = retiredSlots.shift();
                } else {
                    ffiUnrefPin(pin);
                    throw new Error(fnName + ': resource handle table exhausted');
                }
                const slot = slots[slotIndex];
                slot.pin = pin;
                slot.typeId = typeId;
                return handleOf(slot, slotIndex);
            },
            resolve(handle, typeId, nullable, fnName) {
                const slot = resolveSlot(handle, typeId, nullable, fnName);
                return slot === null ? null : slot.pin.obj;
            },
            // An async call's own reference, which outlives the handle.
            pinAsync(handle, typeId, fnName) {
                const pin = resolveSlot(handle, typeId, false, fnName).pin;
                pin.refs++;
                return pin;
            },
            unpinAsync(pin) {
                if (pin !== null) {
                    ffiUnrefPin(pin);
                }
            },
            release(handle) {
                releaseHandle(handle);
            },
            teardown() {
                for (let i = 0; i < slots.length; i++) {
                    if (slots[i].pin !== null) {
                        releaseHandle(handleOf(slots[i], i));
                    }
                }
            },
        };
    }

    // --- grants and the store pool threads read ------------------------------

    // Mirrors a value into librive's shared heap under key, where every
    // thread's runner can read it; a no-op without threads.
    function ffiStorePut(key, value) {
        const put = host?.exports?.['_rive_web_ffi_store_put'];
        if (typeof put !== 'function') {
            return;
        }
        const text = JSON.stringify(value);
        const capacity = text.length * 3 + 1;
        const ptr = host.malloc(capacity);
        if (!ptr) {
            return;
        }
        try {
            host.writeUtf8(text, ptr, capacity);
            put(key >>> 0, ptr);
        } finally {
            host.free(ptr);
        }
    }

    function ffiStoreDrop(key) {
        const drop = host?.exports?.['_rive_web_ffi_store_drop'];
        if (typeof drop === 'function') {
            drop(key >>> 0);
        }
    }

    function ffiStoreGet(key) {
        const get = host?.exports?.['_rive_web_ffi_store_get'];
        if (typeof get !== 'function') {
            return null;
        }
        const ptr = get(key >>> 0);
        if (!ptr) {
            return null;
        }
        try {
            return JSON.parse(host.utf8(ptr));
        } catch {
            return null;
        } finally {
            host.free(ptr);
        }
    }

    // Drops a host or file reference (refCount) or a VM's (vmRefs); the set
    // goes, here and in the store, with the last of both.
    function ffiReleaseGrantRef(id, kind) {
        id >>>= 0;
        const set = ffiGrantSets.get(id);
        if (set === undefined || set[kind] <= 0) {
            return;
        }
        set[kind]--;
        if (set.refCount <= 0 && set.vmRefs <= 0) {
            ffiGrantSets.delete(id);
            ffiStoreDrop(id);
        }
    }

    // How a pool thread loads each extension: only those with a moduleUrl.
    function ffiDescriptors() {
        const out = [];
        for (const record of ffiExtensions.values()) {
            if (record.moduleUrl !== null) {
                out.push({
                    'n': record.name,
                    'u': record.moduleUrl,
                    'e': record.exportName,
                    'a': record.moduleArgs,
                });
            }
        }
        return out;
    }

    // The page's whole registry and grant sets, once librive is attached.
    function ffiSyncStore() {
        if (isWorkerThread || host === null) {
            return;
        }
        ffiStorePut(kFfiStoreExtensions, ffiDescriptors());
        for (const [id, set] of ffiGrantSets) {
            ffiStorePut(id, { 'g': [...set.grants] });
        }
    }

    // A pool thread's copy of grant set id, read once from the store.
    const ffiThreadSnapshots = new Map();
    function ffiThreadGrants(id) {
        let cached = ffiThreadSnapshots.get(id);
        if (cached === undefined) {
            const stored = ffiStoreGet(id);
            if (stored === null) {
                return new Map();
            }
            cached = new Map();
            const pairs = Array.isArray(stored['g']) ? stored['g'] : [];
            for (const pair of pairs) {
                if (Array.isArray(pair) && typeof pair[0] === 'string') {
                    cached.set(pair[0], typeof pair[1] === 'string' ? pair[1] : '');
                }
            }
            if (ffiThreadSnapshots.size >= kFfiThreadSnapshotCache) {
                ffiThreadSnapshots.clear();
            }
            ffiThreadSnapshots.set(id, cached);
        }
        return new Map(cached);
    }

    // What a VM or lane may call: its grant set's names and configs, copied
    // when it registers or starts, so releasing the set afterwards changes
    // nothing for it. A lane also finds a set only its VM still holds; a
    // pool thread reads the page's set from the store.
    function ffiSnapshotGrants(grants, lane) {
        const id = grants >>> 0;
        let grantConfigs;
        const set = id !== 0 ? ffiGrantSets.get(id) : undefined;
        if (set !== undefined && (set.refCount > 0 || lane)) {
            grantConfigs = new Map(set.grants);
        } else if (id !== 0 && isWorkerThread) {
            grantConfigs = ffiThreadGrants(id);
        } else {
            grantConfigs = new Map();
        }
        return { grantedNames: new Set(grantConfigs.keys()), grantConfigs };
    }

    // kind: 'vm', 'job' or 'worker'.
    function ffiCreateState(grants, kind) {
        const id = grants >>> 0;
        return {
            grants: id,
            kind,
            ...ffiSnapshotGrants(id, kind !== 'vm'),
            resources: kind === 'vm' ? ffiCreateResourceTable() : null,
            inCallDepth: 0,
            parallelRunning: false,
            lastResult: null,
            // The last call was a C++ extension's: librive holds take(0).
            nativeResult: false,
            settledResults: new Map(),
            activeWaits: new Map(),
            nextStandaloneToken: 1,
            // Extensions this VM or lane linked, and the functions it linked.
            linked: new Set(),
            mainFields: new Map(),
            laneFields: new Map(),
            ended: false,
            // A worker's calls running on the page: wait token -> call id.
            workerCalls: new Map(),
        };
    }

    // --- extensions --------------------------------------------------------

    // Why ext is not a valid extension, or null.
    function ffiRefusal(ext) {
        if (!ext || typeof ext !== 'object') {
            return 'an extension is an object';
        }
        const name = ext['name'];
        if (typeof name !== 'string' || name.length === 0) {
            return 'an extension needs a name';
        }
        if (ext['abiVersion'] !== undefined && ext['abiVersion'] !== 1) {
            return 'unsupported abiVersion';
        }
        for (const key of ['createMainImports', 'createLaneImports', 'callAsync', 'encodeAsync']) {
            if (ext[key] !== undefined && typeof ext[key] !== 'function') {
                return key + ' must be a function';
            }
        }
        if (ext['resources'] !== undefined && !Array.isArray(ext['resources'])) {
            return 'resources must be an array';
        }
        if (ext['moduleUrl'] !== undefined && typeof ext['moduleUrl'] !== 'string') {
            return 'moduleUrl must be a string';
        }
        if (ext['exportName'] !== undefined && typeof ext['exportName'] !== 'string') {
            return 'exportName must be a string';
        }
        if (ext['moduleArgs'] !== undefined && !Array.isArray(ext['moduleArgs'])) {
            return 'moduleArgs must be an array';
        }
        return null;
    }

    function ffiRecord(ext) {
        const name = ext['name'];
        const resources = (ext['resources'] ?? []).map((desc) => ({
            name: typeof desc?.['name'] === 'string' ? desc['name'] : '',
            destroy: typeof desc?.['destroy'] === 'function' ? desc['destroy'] : null,
        }));
        const typeIdBase = nextFfiTypeId;
        nextFfiTypeId += Math.max(1, resources.length);
        let moduleUrl = typeof ext['moduleUrl'] === 'string' ? ext['moduleUrl'] : null;
        if (moduleUrl !== null && !isWorkerThread) {
            // Threads resolve nothing against the page's location.
            try {
                moduleUrl = new URL(moduleUrl, globalThis.location?.href).href;
            } catch {}
        }
        let moduleArgs = [];
        if (Array.isArray(ext['moduleArgs'])) {
            try {
                moduleArgs = JSON.parse(JSON.stringify(ext['moduleArgs']));
            } catch {}
        }
        return {
            ext,
            name,
            resources,
            typeIdBase,
            moduleUrl,
            exportName: typeof ext['exportName'] === 'string' ? ext['exportName'] : 'default',
            moduleArgs,
            laneAsyncFields:
                ext['laneAsyncFields'] != null ? new Set(ext['laneAsyncFields']) : null,
        };
    }

    // --- pool threads ------------------------------------------------------

    // Test and embedder seam: { post(message), listen(onMessage) } makes this
    // runner a pool thread's, talking to its page through them.
    const threadHooks = Module['riveScriptingThread'] ?? null;
    const nodeThreads = globalThis.process?.getBuiltinModule?.('worker_threads');
    const isWorkerThread =
        threadHooks !== null ||
        nodeThreads?.isMainThread === false ||
        globalThis.WorkerGlobalScope !== undefined;
    // A pool thread's messages to its page, which handles them as it idles;
    // null where there is no channel. The page never answers through one: a
    // pool thread running C++ takes no messages.
    const postToPage =
        threadHooks !== null
            ? (message) => threadHooks['post'](message)
            : nodeThreads?.isMainThread === false
              ? (message) => nodeThreads.parentPort.postMessage(message)
              : globalThis.WorkerGlobalScope !== undefined &&
                  typeof globalThis.postMessage === 'function'
                ? (message) => globalThis.postMessage(message)
                : null;
    const importModule = Module['riveScriptingImport'] ?? ((url) => import(url));

    // A pool thread's loads by extension name: { state, error }.
    const ffiThreadLoads = new Map();
    // Bumped as a load lands, so a job instance linked before it is dropped.
    let ffiThreadGeneration = 0;
    const ffiThreadWarned = new Set();

    // Starts loading every described extension this thread has not, and
    // reports each outcome to the page. Instances linked before a load
    // lands keep its functions unlinked.
    function ffiThreadLoad(descriptors) {
        if (!Array.isArray(descriptors)) {
            return;
        }
        for (const desc of descriptors) {
            const name = desc?.['n'];
            const url = desc?.['u'];
            if (
                typeof name !== 'string' ||
                typeof url !== 'string' ||
                ffiExtensions.has(name) ||
                ffiThreadLoads.has(name)
            ) {
                continue;
            }
            const load = { state: 'loading', error: null };
            ffiThreadLoads.set(name, load);
            const exportName = typeof desc['e'] === 'string' ? desc['e'] : 'default';
            const args = Array.isArray(desc['a']) ? desc['a'] : [];
            let loading;
            try {
                loading = Promise.resolve(importModule(url));
            } catch (error) {
                loading = Promise.reject(error);
            }
            loading
                .then((module) => {
                    const made = module?.[exportName];
                    return typeof made === 'function' ? made(...args) : made;
                })
                .then((ext) => {
                    const refusal = ffiRefusal(ext);
                    if (refusal !== null) {
                        throw new Error(refusal);
                    }
                    if (ext['name'] !== name) {
                        throw new Error("the module made extension '" + ext['name'] + "'");
                    }
                    if (!ffiExtensions.has(name)) {
                        ffiExtensions.set(name, ffiRecord(ext));
                        ffiThreadGeneration++;
                    }
                    load.state = 'loaded';
                })
                .catch((error) => {
                    load.state = 'failed';
                    load.error = errorText(error);
                })
                .then(() => {
                    try {
                        postToPage?.({
                            'riveFfiExtensionLoaded': {
                                'name': name,
                                'ok': load.state === 'loaded',
                                'error': load.error ?? '',
                            },
                        });
                    } catch {}
                });
        }
    }

    // Before a lane links on a pool thread: loads what the page registered
    // since, and says once why a granted extension stays unlinked here.
    function ffiThreadEnsure(grantedNames) {
        let missing = false;
        for (const name of grantedNames) {
            if (
                !ffiExtensions.has(name) &&
                !ffiThreadLoads.has(name) &&
                ffiNativeExtension(name) === null
            ) {
                missing = true;
                break;
            }
        }
        if (missing) {
            ffiThreadLoad(ffiStoreGet(kFfiStoreExtensions));
        }
        for (const name of grantedNames) {
            if (
                ffiExtensions.has(name) ||
                ffiThreadWarned.has(name) ||
                ffiNativeExtension(name) !== null
            ) {
                continue;
            }
            const load = ffiThreadLoads.get(name);
            if (load?.state === 'loading') {
                // Warned if it never lands; the page's prepare() waits for
                // idle threads, so this is a thread that was busy.
                continue;
            }
            ffiThreadWarned.add(name);
            console.warn(
                "rive: runtime extension '" + name + "' is not loaded on this worker " +
                    'thread (' +
                    (load === undefined
                        ? 'it has no moduleUrl to load it from'
                        : 'loading its moduleUrl failed: ' + load.error) +
                    '), so its lane functions stay unlinked here'
            );
        }
    }

    // The page side: listens to its pool threads for their worker lanes'
    // async calls, which run here, and their extension loads.
    // Every thread's worker, on a pthread build.
    let allThreads = () => [];
    let ffiWatchingNewThreads = false;
    const ffiWatchedWorkers = new WeakSet();
    // Promises prepare() awaits: an idle thread loading an extension.
    const ffiPreloads = new Map();
    // Per worker, the extension names it was asked to load.
    const ffiPreloadsAsked = new WeakMap();
    // Page side: calls from pool thread workers, by call id.
    const ffiPageWorkerCalls = new Map();

    function ffiWatchWorker(worker) {
        if (!worker || ffiWatchedWorkers.has(worker)) {
            return;
        }
        ffiWatchedWorkers.add(worker);
        const onMessage = (raw) => {
            const data = raw?.data !== undefined ? raw.data : raw;
            if (data === null || typeof data !== 'object') {
                return;
            }
            const call = data['riveFfiWorkerCall'];
            if (call !== undefined) {
                ffiPageWorkerCall(call);
                return;
            }
            const cancel = data['riveFfiWorkerCancel'];
            if (cancel !== undefined) {
                for (const callId of Array.isArray(cancel) ? cancel : []) {
                    ffiPageWorkerCalls.get(callId >>> 0)?.abort();
                }
                return;
            }
            const loaded = data['riveFfiExtensionLoaded'];
            if (loaded !== undefined) {
                const key = loaded['name'];
                ffiPreloads.get(worker)?.get(key)?.();
                if (loaded['ok'] !== true) {
                    console.warn(
                        "rive: a worker thread could not load runtime extension '" + key +
                            "': " + loaded['error']
                    );
                }
            }
        };
        if (typeof worker.addEventListener === 'function') {
            worker.addEventListener('message', onMessage);
        } else if (typeof worker.on === 'function') {
            worker.on('message', onMessage);
        }
    }

    // Asks idle pool threads to load what they have not been asked to, so
    // their lanes link it; a thread already running C++ loads at its next
    // lane instead.
    function ffiPreloadThreads() {
        const descriptors = ffiDescriptors();
        if (isWorkerThread || descriptors.length === 0) {
            return;
        }
        for (const worker of threads()) {
            ffiWatchWorker(worker);
            let asked = ffiPreloadsAsked.get(worker);
            if (asked === undefined) {
                asked = new Set();
                ffiPreloadsAsked.set(worker, asked);
            }
            const fresh = descriptors.filter((desc) => !asked.has(desc['n']));
            if (fresh.length === 0) {
                continue;
            }
            let waiting = ffiPreloads.get(worker);
            if (waiting === undefined) {
                waiting = new Map();
                ffiPreloads.set(worker, waiting);
            }
            for (const desc of fresh) {
                asked.add(desc['n']);
                let done;
                const settled = new Promise((resolve) => (done = resolve));
                const timer = setTimeout(done, kFfiPreloadTimeoutMs);
                timer?.unref?.();
                const entry = () => {
                    clearTimeout(timer);
                    waiting.delete(desc['n']);
                    done();
                };
                entry.settled = settled;
                waiting.set(desc['n'], entry);
                settled.then(() => waiting.delete(desc['n']));
            }
            try {
                worker.postMessage({ 'riveFfiExtensions': fresh });
            } catch {
                for (const desc of fresh) {
                    waiting.get(desc['n'])?.();
                }
            }
        }
    }

    function ffiPreloadsSettled() {
        const pending = [];
        for (const waiting of ffiPreloads.values()) {
            for (const entry of waiting.values()) {
                pending.push(entry.settled);
            }
        }
        return Promise.all(pending);
    }

    // Settles a pool thread worker's call in librive, which wakes the
    // worker with status and keeps bytes for its take(). Safe on a call
    // whose worker ended: librive drops it.
    function ffiSettleWorkerCall(callId, status, bytes) {
        const settle = host?.exports?.['_rive_web_ffi_worker_call_settle'];
        if (typeof settle !== 'function') {
            return;
        }
        const size = bytes?.byteLength ?? 0;
        let ptr = 0;
        if (size > 0) {
            ptr = host.malloc(size);
            if (!ptr) {
                const failed = ffiRejection('out of memory delivering an async result');
                return ffiSettleWorkerCall(callId, failed.status, null);
            }
            host.heapU8().set(
                bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes),
                ptr
            );
        }
        try {
            settle(callId >>> 0, status, ptr, size);
        } finally {
            if (ptr) {
                host.free(ptr);
            }
        }
    }

    // A worker lane's async call from a pool thread, run here as natively on
    // the VM's thread. Every path settles the call exactly once.
    function ffiPageWorkerCall(call) {
        const callId = call?.['callId'] >>> 0;
        if (!callId) {
            return;
        }
        const extName = String(call['ext']);
        const field = String(call['field']);
        const fnName = extName + '.' + ffiBaseName(field);
        let done = false;
        const finish = (status, bytes) => {
            if (done) {
                return;
            }
            done = true;
            ffiPageWorkerCalls.delete(callId);
            try {
                ffiSettleWorkerCall(callId, status, bytes);
            } catch (error) {
                console.error('rive: could not settle ' + fnName + ': ' + errorText(error));
            }
        };
        const reject = (error) => {
            const failed = ffiRejection(error);
            finish(failed.status, failed.bytes);
        };
        const record = ffiExtensions.get(extName);
        const set = ffiGrantSets.get(call['grants'] >>> 0);
        if (record === undefined || set === undefined || !set.grants.has(extName)) {
            reject(fnName + ': extension is not granted to this file');
            return;
        }
        if (record.laneAsyncFields !== null && !record.laneAsyncFields.has(field)) {
            reject(fnName + ': not an async lane function');
            return;
        }
        const ext = record.ext;
        if (typeof ext['callAsync'] !== 'function' || typeof ext['encodeAsync'] !== 'function') {
            reject(
                fnName + ': the extension has no callAsync and encodeAsync, so its ' +
                    'async lane functions cannot run for a worker thread'
            );
            return;
        }
        const live = host?.exports?.['_rive_web_ffi_worker_call_live'];
        const cancel = ffiCancellation(
            () => typeof live === 'function' && live(callId) === 0
        );
        ffiPageWorkerCalls.set(callId, cancel);
        let running;
        try {
            running = Promise.resolve(
                ext['callAsync'](field, Array.isArray(call['args']) ? call['args'] : [], cancel.ctx)
            );
        } catch (error) {
            running = Promise.reject(error);
        }
        running
            .then((value) => {
                if (cancel.cancelled()) {
                    finish(0, null);
                    return;
                }
                const encoded = ext['encodeAsync'](field, value);
                finish(encoded['status'], encoded['bytes'] ?? null);
            })
            .catch(reject);
    }

    // What an async implementation gets last: { signal, isCancelled() }.
    // gone() says the caller went away without abort() being called.
    function ffiCancellation(gone = () => false) {
        const controller =
            typeof AbortController === 'function' ? new AbortController() : null;
        let aborted = false;
        const cancelled = () => {
            if (!aborted && gone()) {
                abort();
            }
            return aborted;
        };
        const abort = () => {
            if (aborted) {
                return;
            }
            aborted = true;
            try {
                controller?.abort();
            } catch {}
        };
        return {
            abort,
            cancelled,
            ctx: { 'signal': controller?.signal ?? null, 'isCancelled': cancelled },
        };
    }

    // --- calls ---------------------------------------------------------------

    function ffiBuildRuntime(options) {
        const {
            getMemory,
            ffiState,
            extRecord,
            checkAlive,
            isParallel,
            mintWait,
            settleWait,
            startWorkerAsyncImpl,
            onEnter,
            onLeave,
        } = options;

        const trap = (fnName, msg) => {
            throw new Error(fnName + ': ' + msg);
        };
        const mem = () => {
            const m = getMemory();
            if (m === null || m === undefined) {
                throw new Error('script module memory is not ready');
            }
            return m;
        };

        return {
            // The config the calling file's grant gave this extension ('' for
            // none), from the VM's or lane's snapshot.
            'grantConfig': () => ffiState.grantConfigs?.get(extRecord.name) ?? '',
            'enter': (fnName) => {
                if (!checkAlive()) {
                    trap(fnName, 'script VM was released');
                }
                if (isParallel()) {
                    trap(fnName, 'cannot call FFI during a parallel call');
                }
                // As natively: entering any FFI call drops a result an
                // earlier call left for take(0).
                ffiState.lastResult = null;
                ffiState.nativeResult = false;
                ffiState.inCallDepth++;
                onEnter?.();
            },
            'leave': () => {
                if (ffiState.inCallDepth > 0) {
                    ffiState.inCallDepth--;
                    onLeave?.();
                }
            },
            'memory': mem,
            'trap': trap,
            'readString': (ptr, nullable, fnName) => {
                ptr >>>= 0;
                if (ptr === 0) {
                    if (nullable) {
                        return null;
                    }
                    trap(fnName, 'expected non-null string');
                }
                const buffer = mem().buffer;
                const limit = buffer.byteLength;
                if (ptr < 4 || ptr > limit) {
                    trap(fnName, 'out of bounds memory access');
                }
                const rtSize = new DataView(buffer).getUint32(ptr - 4, true);
                if ((rtSize & 1) !== 0) {
                    trap(fnName, 'invalid UTF-16 string byte length');
                }
                if (ptr + rtSize > limit) {
                    trap(fnName, 'out of bounds memory access');
                }
                return ffiDecodeUtf16Le(buffer, ptr, rtSize);
            },
            'readManagedBytes': (ptr, align, elemSize, nullable, fnName) => {
                ptr >>>= 0;
                align >>>= 0;
                elemSize >>>= 0;
                if (ptr === 0) {
                    if (nullable) {
                        return null;
                    }
                    trap(fnName, 'expected non-null buffer');
                }
                const buffer = mem().buffer;
                const limit = buffer.byteLength;
                if (ptr < 4 || ptr > limit) {
                    trap(fnName, 'out of bounds memory access');
                }
                if (align > 1 && ptr % align !== 0) {
                    trap(fnName, 'unaligned pointer');
                }
                const rtSize = new DataView(buffer).getUint32(ptr - 4, true);
                if (elemSize === 0 || rtSize % elemSize !== 0) {
                    trap(fnName, 'invalid buffer byte length');
                }
                if (ptr + rtSize > limit) {
                    trap(fnName, 'out of bounds memory access');
                }
                return { 'buffer': buffer, 'byteOffset': ptr, 'byteLength': rtSize };
            },
            'readTypedArray': (viewPtr, align, elemSize, nullable, fnName) => {
                viewPtr >>>= 0;
                align >>>= 0;
                elemSize >>>= 0;
                if (viewPtr === 0) {
                    if (nullable) {
                        return null;
                    }
                    trap(fnName, 'expected non-null typed array');
                }
                const buffer = mem().buffer;
                const limit = buffer.byteLength;
                if (viewPtr < 4 || (viewPtr & 3) !== 0 || viewPtr + 12 > limit) {
                    trap(fnName, 'out of bounds typed array view');
                }
                const view = new DataView(buffer);
                const rtSize = view.getUint32(viewPtr - 4, true);
                if (rtSize !== 12) {
                    trap(fnName, 'invalid typed array view header');
                }
                const backingPtr = view.getUint32(viewPtr, true);
                const dataStart = view.getUint32(viewPtr + 4, true);
                const byteLength = view.getUint32(viewPtr + 8, true);
                if (align > 1 && dataStart % align !== 0) {
                    trap(fnName, 'unaligned typed array data');
                }
                if (elemSize === 0 || byteLength % elemSize !== 0) {
                    trap(fnName, 'invalid typed array byte length');
                }
                if (dataStart + byteLength > limit) {
                    trap(fnName, 'out of bounds memory access');
                }
                if (backingPtr !== 0) {
                    if (backingPtr < 4 || backingPtr > limit) {
                        trap(fnName, 'out of bounds backing buffer');
                    }
                    const backingLen = view.getUint32(backingPtr - 4, true);
                    if (backingPtr + backingLen > limit) {
                        trap(fnName, 'out of bounds backing buffer');
                    }
                    if (
                        dataStart < backingPtr ||
                        dataStart + byteLength > backingPtr + backingLen
                    ) {
                        trap(fnName, 'typed array view outside backing buffer');
                    }
                }
                return { 'buffer': buffer, 'byteOffset': dataStart, 'byteLength': byteLength };
            },
            'readStruct': (ptr, size, align, fnName) => {
                ptr >>>= 0;
                size >>>= 0;
                align >>>= 0;
                if (ptr === 0) {
                    trap(fnName, 'null struct pointer');
                }
                if (align > 1 && ptr % align !== 0) {
                    trap(fnName, 'unaligned struct pointer');
                }
                const buffer = mem().buffer;
                if (ptr + size > buffer.byteLength) {
                    trap(fnName, 'out of bounds memory access');
                }
                return { 'view': new DataView(buffer), 'offset': ptr };
            },
            'writeString': (outPtr, outCap, value, nullable, fnName) => {
                outPtr >>>= 0;
                // RIVE_FFI_OUT_NO_STASH: an `*Into` caller's own buffer; an
                // oversized result only reports its length.
                const noStash = (outCap & 0x80000000) !== 0;
                outCap = (outCap & 0x7fffffff) >>> 0;
                ffiState.lastResult = null;
                if (value === null || value === undefined) {
                    if (nullable) {
                        return 0xffffffff;
                    }
                    trap(fnName, 'expected non-null string result');
                }
                if (typeof value !== 'string') {
                    trap(fnName, 'expected string result');
                }
                const byteLen = value.length * 2;
                if (byteLen >= 0xffffffff) {
                    trap(fnName, 'string result too large');
                }
                if (byteLen === 0) {
                    return 0;
                }
                if (byteLen <= outCap) {
                    const buffer = mem().buffer;
                    if (outPtr === 0 || outPtr + byteLen > buffer.byteLength) {
                        trap(fnName, 'out of bounds memory access');
                    }
                    ffiWriteUtf16Le(buffer, outPtr, value);
                } else if (!noStash) {
                    ffiState.lastResult = ffiEncodeUtf16Le(value);
                }
                return byteLen;
            },
            'writeBytes': (outPtr, outCap, value, nullable, fnName) => {
                outPtr >>>= 0;
                // RIVE_FFI_OUT_NO_STASH: an `*Into` caller's own buffer; an
                // oversized result only reports its length.
                const noStash = (outCap & 0x80000000) !== 0;
                outCap = (outCap & 0x7fffffff) >>> 0;
                ffiState.lastResult = null;
                if (value === null || value === undefined) {
                    if (nullable) {
                        return 0xffffffff;
                    }
                    trap(fnName, 'expected non-null bytes result');
                }
                let src;
                if (value instanceof Uint8Array) {
                    src = value;
                } else if (ArrayBuffer.isView(value)) {
                    src = new Uint8Array(value.buffer, value.byteOffset, value.byteLength);
                } else if (value instanceof ArrayBuffer) {
                    src = new Uint8Array(value);
                } else {
                    trap(fnName, 'expected Uint8Array, ArrayBuffer, or ArrayBufferView result');
                }
                const byteLen = src.byteLength;
                if (byteLen >= 0xffffffff) {
                    trap(fnName, 'bytes result too large');
                }
                if (byteLen === 0) {
                    return 0;
                }
                if (byteLen <= outCap) {
                    const buffer = mem().buffer;
                    if (outPtr === 0 || outPtr + byteLen > buffer.byteLength) {
                        trap(fnName, 'out of bounds memory access');
                    }
                    new Uint8Array(buffer, outPtr, byteLen).set(src);
                } else if (!noStash) {
                    ffiState.lastResult = src.slice();
                }
                return byteLen;
            },
            'resolveResource': (handle, typeIndex, nullable, fnName) => {
                if (ffiState.resources === null) {
                    trap(fnName, 'resources are only available on the main lane');
                }
                if (
                    typeIndex < 0 ||
                    typeIndex >= extRecord.resources.length
                ) {
                    trap(fnName, 'unknown resource type index');
                }
                return ffiState.resources.resolve(
                    handle,
                    extRecord.typeIdBase + typeIndex,
                    nullable,
                    fnName
                );
            },
            'mintResource': (obj, typeIndex, nullable, fnName) => {
                if (ffiState.resources === null) {
                    trap(fnName, 'resources are only available on the main lane');
                }
                const res = extRecord.resources[typeIndex];
                if (res === undefined) {
                    trap(fnName, 'unknown resource type index');
                }
                return ffiState.resources.mint(
                    obj,
                    extRecord.typeIdBase + typeIndex,
                    res.destroy,
                    nullable,
                    fnName,
                    extRecord.name,
                    res.name
                );
            },
            // runFn gets { signal, isCancelled() } and may return a promise.
            'startAsync': (resourceHandle, resourceTypeIndex, fnName, runFn, encodeResult) => {
                if (!checkAlive()) {
                    trap(fnName, 'script VM was released');
                }
                if (isParallel()) {
                    trap(fnName, 'cannot call FFI during a parallel call');
                }
                if (ffiState.kind !== 'vm') {
                    trap(fnName, 'main-lane async FFI calls are only available on the script VM');
                }
                resourceHandle >>>= 0;
                let pin = null;
                if (resourceHandle !== 0) {
                    if (
                        resourceTypeIndex < 0 ||
                        resourceTypeIndex >= extRecord.resources.length
                    ) {
                        trap(fnName, 'unknown resource type index');
                    }
                    pin = ffiState.resources.pinAsync(
                        resourceHandle,
                        extRecord.typeIdBase + resourceTypeIndex,
                        fnName
                    );
                }
                const token = mintWait() >>> 0;
                if (token === 0) {
                    ffiState.resources.unpinAsync(pin);
                    return 0;
                }
                const cancel = ffiCancellation();
                const wait = {
                    abort: cancel.abort,
                    // Drops the call's pin, once: when it settles, or when the
                    // VM goes though it never does.
                    unpin: () => {
                        if (pin !== null) {
                            const held = pin;
                            pin = null;
                            ffiState.resources.unpinAsync(held);
                        }
                    },
                };
                ffiState.activeWaits.set(token, wait);
                const settle = (status, bytes) => {
                    if (cancel.cancelled() || !checkAlive() || ffiState.activeWaits.get(token) !== wait) {
                        return;
                    }
                    if (bytes !== null && bytes !== undefined && bytes.byteLength > 0) {
                        ffiState.settledResults.set(
                            token,
                            bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes)
                        );
                    }
                    settleWait(token, status);
                };
                let running;
                try {
                    running = Promise.resolve(runFn(cancel.ctx));
                } catch (error) {
                    running = Promise.reject(error);
                }
                running
                    .then((value) => {
                        if (cancel.cancelled() || !checkAlive()) {
                            return;
                        }
                        const encoded = encodeResult(value);
                        settle(encoded['status'], encoded['bytes'] ?? null);
                    })
                    .catch((error) => {
                        const failed = ffiRejection(error);
                        settle(failed.status, failed.bytes);
                    })
                    .catch((error) => {
                        console.error('rive: could not settle ' + fnName + ': ' + errorText(error));
                    })
                    .finally(wait.unpin);
                return token;
            },
            'startWorkerAsync': (extName, field, copiedArgs, encodeResult, fnName) => {
                if (startWorkerAsyncImpl === null) {
                    trap(fnName, 'worker async FFI call requires a worker lane');
                }
                return startWorkerAsyncImpl(extName, field, copiedArgs, encodeResult, fnName);
            },
        };
    }

    // has(): a module name, its ffi: or ffi-lane: prefix stripped as
    // natively, and a field name, both UTF-16.
    function ffiReadQueryName(buffer, ptr, byteLength, what) {
        ptr >>>= 0;
        byteLength >>>= 0;
        if (byteLength === 0) {
            return '';
        }
        if ((byteLength & 1) !== 0) {
            throw new Error(
                'rive_ffi_v1.has: the ' + what + ' name has an odd UTF-16 byte length (' +
                    byteLength + ')'
            );
        }
        if (ptr + byteLength > buffer.byteLength) {
            throw new Error('rive_ffi_v1.has: out of bounds memory access');
        }
        return ffiDecodeUtf16Le(buffer, ptr, byteLength);
    }

    function ffiTakeFromState(ffiState, getMemory, token, outPtr, outCap, fallbackTake) {
        token >>>= 0;
        outPtr >>>= 0;
        outCap >>>= 0;
        // As natively: a buffer smaller than the result copies nothing and
        // keeps it, so the guest can retry with a larger one; a result that
        // fits is copied and dropped. Either way the result's size returns.
        const copyOut = (src) => {
            const n = src.byteLength;
            if (n > outCap) {
                return false;
            }
            if (n > 0) {
                const buffer = getMemory().buffer;
                if (outPtr + n > buffer.byteLength) {
                    throw new Error('out of bounds memory access');
                }
                new Uint8Array(buffer, outPtr, n).set(src);
            }
            return true;
        };
        if (token === 0 && ffiState.lastResult !== null) {
            const src = ffiState.lastResult;
            if (copyOut(src)) {
                ffiState.lastResult = null;
            }
            return src.byteLength;
        }
        if (token !== 0 && ffiState.settledResults.has(token)) {
            const src = ffiState.settledResults.get(token);
            if (copyOut(src)) {
                ffiState.settledResults.delete(token);
            }
            return src.byteLength;
        }
        return typeof fallbackTake === 'function' ? fallbackTake(token, outPtr, outCap) : 0;
    }

    // Answers only from what this VM or lane linked, so an extension it
    // never linked is not there for it.
    function ffiHasInState(ffiState, getMemory, modPtr, modLen, fieldPtr, fieldLen, laneOnly) {
        const buffer = getMemory().buffer;
        let modName = ffiReadQueryName(buffer, modPtr, modLen, 'module');
        const fieldName = ffiReadQueryName(buffer, fieldPtr, fieldLen, 'field');
        if (modName.length > 4 && modName.startsWith('ffi:')) {
            // A lane reaches no main functions.
            if (laneOnly) {
                return 0;
            }
            modName = modName.slice(4);
        } else if (modName.length > 9 && modName.startsWith('ffi-lane:')) {
            modName = modName.slice(9);
        }
        if (modName.length === 0 || !ffiState.grantedNames.has(modName)) {
            return 0;
        }
        const linkedMain = ffiState.mainFields.get(modName);
        const linkedLane = ffiState.laneFields.get(modName);
        if (fieldName.length === 0) {
            // A lane reaches only an extension's lane functions.
            return laneOnly
                ? linkedLane !== undefined && linkedLane.size > 0 ? 1 : 0
                : ffiState.linked.has(modName) ? 1 : 0;
        }
        if (!laneOnly && linkedMain?.has(fieldName)) {
            return 1;
        }
        return linkedLane?.has(fieldName) ? 1 : 0;
    }

    // An unlinked import that says why: an extension the file was not
    // granted traps as natively; one granted but not loaded on this thread
    // says so.
    function ffiUnlinkedImport(ffiState) {
        return (module, name) => {
            const isMain = module.length > 4 && module.startsWith('ffi:');
            const isLane = module.length > 9 && module.startsWith('ffi-lane:');
            if (!isMain && !isLane) {
                return unlinkedImport(module, name);
            }
            const extName = module.slice(isMain ? 4 : 9);
            const fnName = extName + '.' + ffiBaseName(name);
            const native = ffiNativeExtension(extName) !== null;
            const known =
                native || ffiExtensions.has(extName) || ffiThreadLoads.has(extName);
            if (known && !ffiState.grantedNames.has(extName)) {
                return () => {
                    throw new Error(fnName + ': extension is not granted to this file');
                };
            }
            if (!native && ffiState.grantedNames.has(extName) && !ffiExtensions.has(extName)) {
                return () => {
                    throw new Error(
                        'failed to call unlinked import function ' + module + '.' + name +
                            " (runtime extension '" + extName + "' is not loaded on this thread)"
                    );
                };
            }
            return unlinkedImport(module, name);
        };
    }

    // --- C++ extensions ----------------------------------------------------
    //
    // An extension linked into librive takes its caller first: the VM on the
    // main lane, kFfiLaneEnv in a lane. It is linked ahead of a JS namesake.
    const kFfiLaneEnv = 1;
    // The scope of the C++ extension call running on this thread.
    let nativeCall = null;
    // How many copies of module memory librive holds for this thread's calls.
    let nativeStaged = 0;

    // librive's rule for a name, checked here as a module picks what it imports.
    const kFfiNativeName = /^[A-Za-z0-9._-]{1,256}$/;
    // By name. Kept, as registration closed before any read.
    const ffiNatives = new Map();
    function ffiNativeExtension(name) {
        let found = ffiNatives.get(name);
        if (found !== undefined) {
            return found;
        }
        if (host === null || !kFfiNativeName.test(name)) {
            return null;
        }
        found = null;
        const rowsOf = host?.exports?.['_rive_web_ffi_natives'];
        if (typeof rowsOf === 'function' && typeof host.tableFunction === 'function') {
            const mark = host.stackSave();
            try {
                const out = host.stackAlloc(8);
                const namePtr = host.stackAlloc(name.length + 1);
                host.writeUtf8(name, namePtr, name.length + 1);
                const read = (lane) => {
                    const fns = new Map();
                    if (!rowsOf(namePtr, lane, out)) {
                        return null;
                    }
                    const words = new Uint32Array(host.heapU8().buffer);
                    // Each row: name, function, signature.
                    const first = words[out >>> 2] >>> 2;
                    const count = words[(out >>> 2) + 1];
                    for (let i = 0; i < count; i++) {
                        fns.set(
                            host.utf8(words[first + i * 3]),
                            host.tableFunction(words[first + i * 3 + 1])
                        );
                    }
                    return fns;
                };
                const main = read(0);
                if (main !== null) {
                    found = { main, lane: read(1) };
                }
            } finally {
                host.stackRestore(mark);
            }
        }
        if (found !== null) {
            ffiNatives.set(name, found);
        }
        return found;
    }

    // One module's imports of a C++ extension. scope.enter throws where the
    // module may not call, and scope.fault takes a throw out of the function.
    function ffiNativeImports(extName, fns, scope) {
        const imports = {};
        for (const [field, fn] of fns) {
            const fnName = extName + '.' + ffiBaseName(field);
            imports[field] = (...args) => {
                scope.enter(fnName);
                const outer = nativeCall;
                const staged = nativeStaged;
                nativeCall = scope;
                let result;
                try {
                    result = fn(scope.env, ...args);
                } catch (error) {
                    scope.trap = null;
                    scope.fault(error);
                    throw error;
                } finally {
                    nativeCall = outer;
                    if (nativeStaged !== staged) {
                        nativeStaged = staged;
                        host.exports['_rive_web_ffi_unstage'](staged);
                    }
                }
                if (scope.trap !== null) {
                    const trap = scope.trap;
                    scope.trap = null;
                    throw new Error(trap);
                }
                scope.leave();
                return result;
            };
        }
        return imports;
    }

    // Links librive's extName, if it has one. A lane gets only ffi-lane:.
    function ffiLinkNative(imports, extName, ffiState, scope, lane) {
        const native = ffiNativeExtension(extName);
        if (native === null) {
            return false;
        }
        ffiState.linked.add(extName);
        const link = (prefix, fns, fields) =>
            ffiLink(imports, prefix, extName, () => ffiNativeImports(extName, fns, scope), null, fields);
        if (!lane) {
            link('ffi:', native.main, ffiState.mainFields);
        }
        link('ffi-lane:', native.lane, ffiState.laneFields);
        return true;
    }

    // The calling module's bytes, or null for a range outside its memory.
    function ffiNativeRange(appAddr, size) {
        try {
            const buffer = nativeCall?.getMemory().buffer;
            return buffer !== undefined && appAddr + size <= buffer.byteLength
                ? new Uint8Array(buffer, appAddr, size)
                : null;
        } catch {
            // A module still starting has no memory to hand over.
            return null;
        }
    }

    // Links extName's imports from factory into imports under prefix,
    // recording what it linked in fields.
    function ffiLink(imports, prefix, extName, factory, rt, fields) {
        let made;
        try {
            made = factory(rt);
        } catch (error) {
            console.error(
                "rive: runtime extension '" + extName + "' failed to make its imports: " +
                    errorText(error)
            );
            return;
        }
        if (made && typeof made === 'object') {
            imports[prefix + extName] = made;
            fields.set(extName, new Set(Object.keys(made)));
        }
    }

    // Bridge traffic, tallied only while a page measures it.
    const counters = {
        on: false,
        hostCalls: 0,
        bytesStaged: 0,
        bytesCopiedOut: 0,
        bytesRead: 0,
        bytesWritten: 0,
    };

    // What the generated imports need from librive, for calls under ctx,
    // binding only that namespace when only names one.
    function librive(ctx, only = null) {
        // The editor's ops, where the build has them.
        const tools = Module['riveScriptingTools'];
        return {
            tools,
            calls: bindRiveHostCalls(host.hostCall, ctx, only, tools),
            heapU8: host.heapU8,
            stackSave: host.stackSave,
            stackAlloc: host.stackAlloc,
            stackRestore: host.stackRestore,
            malloc: host.malloc,
            free: host.free,
            counters,
        };
    }

    // Tests stand in for an engine without SIMD with their own validator,
    // and run offline processors on the natives a worklet uses.
    const validate =
        Module['riveScriptingValidate'] ??
        ((bytes) => WebAssembly.validate(bytes));
    const laneTwin = Module['riveScriptingLaneTwin'] === true;
    let features = null;
    // Why this engine refuses a module or a lane module it carries, when a
    // SIMD flavor it lacks is the reason; null otherwise.
    function missingSimd(bytes) {
        features ??= {
            simd: validate(kSimdProbe),
            relaxed: validate(kRelaxedSimdProbe),
        };
        const modules = [bytes, ...laneModulesOf(bytes)];
        if (
            (features.simd && features.relaxed) ||
            modules.every((module) => validate(module))
        ) {
            return null;
        }
        const needed = Math.max(...modules.map(simdNeeded));
        if (!features.simd && needed > 0) {
            return "this browser lacks WebAssembly SIMD, so this file's scripts " +
                'are off; bake with wasmSimd: off to support it';
        }
        if (!features.relaxed && needed === 2) {
            return "this browser lacks WebAssembly relaxed SIMD, so this file's " +
                'scripts are off; bake with wasmSimd: on to support it';
        }
        return null;
    }

    // The module's bytes once its memory is the runner's to give.
    function withMemory(entry) {
        const { bytes, memory } = importMemory(entry.bytes);
        entry.parallelMemory = memory;
        return bytes;
    }

    const sharedMemory = (entry) =>
        typeof SharedArrayBuffer === 'function' &&
        entry.parallelMemory?.buffer instanceof SharedArrayBuffer;

    // The bytes a team thread instantiates a member from, or null where a
    // call never gets more than one part.
    function memberBytes(entry, lifted) {
        return sharedMemory(entry) && teamWorkerOf !== null ? passiveData(lifted) : null;
    }

    // Members on the team once the page's own instance has started.
    function adoptMembers(entry, bytes) {
        if (bytes !== null && entry.instance !== null) {
            entry.parallel = parallel.setUp(entry, bytes, entry.parallelSize());
        }
    }

    function importsFor(entry, module) {
        const imports = createRiveModuleImports(
            librive(entry.ctx),
            () => {
                if (entry.memory === null) {
                    // Only a start function liftStart could not move.
                    throw new Error(
                        'script passed memory to the host while its module ' +
                            'was still starting'
                    );
                }
                return entry.memory;
            }
        );
        if (entry.parallelMemory !== null) {
            const space = (imports[kMemoryImport[0]] ??= {});
            space[kMemoryImport[1]] = entry.parallelMemory;
            // Calls share the memory with a team of threads only where it is
            // shared; elsewhere a call gets one part. Where librive allows
            // more, the page picks how many.
            const size = space['size'];
            const shared = sharedMemory(entry);
            space['size'] = () =>
                shared && size() > 1 ? parallel.parts(runner['parallelParts']) : 1;
            const rt = imports['rive_rt_v1'];
            const budget = rt['budget_exceeded'];
            // A budget the page's own part already reported is not reported
            // again for a member that ran out at the same time.
            rt['budget_exceeded'] = (ms) => {
                entry.budgeted = true;
                return budget(ms);
            };
            const report = {
                thrown: (at, length) => rt['error'](at, length),
                budget: (ms) => (entry.budgeted ? undefined : budget(ms)),
            };
            space['run'] = (control) => {
                entry.budgeted = false;
                entry.ffi.parallelRunning = true;
                try {
                    return parallel.run(entry, entry.parallel, control >>> 0, report);
                } finally {
                    entry.ffi.parallelRunning = false;
                }
            };
            space['waiting'] = parallel.waiting;
            entry.parallelSize = space['size'];
        }
        const getEntryMemory = () => {
            if (entry.memory === null) {
                throw new Error(
                    'script passed memory to the host while its module ' +
                        'was still starting'
                );
            }
            return entry.memory;
        };
        // The first VM to link closes registration, as natively.
        ffiRegistrationClosed = true;
        const nativeFfi = imports['rive_ffi_v1'];
        // librive's guard mirrors the in-call depth, so a frame boundary or a
        // module call it makes during a JS extension's call refuses as natively.
        const cEnter = host?.exports?.['_rive_web_ffi_enter'];
        const cLeave = host?.exports?.['_rive_web_ffi_leave'];
        const onEnter =
            typeof cEnter === 'function'
                ? () => {
                      if (entry.ctx.vm !== 0) cEnter(entry.ctx.vm);
                  }
                : null;
        const onLeave =
            typeof cLeave === 'function'
                ? () => {
                      if (entry.ctx.vm !== 0) cLeave(entry.ctx.vm);
                  }
                : null;
        const mintWait = host?.exports?.['_rive_web_ffi_mint_wait'];
        const settleWait = host?.exports?.['_rive_web_ffi_settle_wait'];
        const nativeScope = {
            env: entry.ctx.vm,
            getMemory: getEntryMemory,
            trap: null,
            enter: (fnName) => {
                if (entry.ctx.vm === 0) {
                    throw new Error(fnName + ': script VM was released');
                }
                if (entry.ffi.parallelRunning) {
                    throw new Error(
                        fnName + ': FFI calls are not allowed during a parallel call'
                    );
                }
                entry.ffi.lastResult = null;
                entry.ffi.nativeResult = true;
            },
            // The engine refusing an argument's type before the function ran
            // is the module's own and left librive whole.
            fault: (error) => {
                entry.ffi.nativeResult = false;
                if (
                    !(error instanceof TypeError) ||
                    host.exports['_rive_web_ffi_in_call']?.(entry.ctx.vm) !== 0
                ) {
                    entry.ctx.hostFault = true;
                }
            },
            // What librive raised on the VM itself, as after a core op.
            leave: () => {
                if (entry.ctx.raised !== null) {
                    const raised = entry.ctx.raised;
                    entry.ctx.raised = null;
                    throw new Error(raised);
                }
            },
        };
        for (const extName of entry.ffi.grantedNames) {
            if (ffiLinkNative(imports, extName, entry.ffi, nativeScope, false)) {
                continue;
            }
            const extRecord = ffiExtensions.get(extName);
            if (extRecord === undefined) {
                continue;
            }
            entry.ffi.linked.add(extName);
            const rt = ffiBuildRuntime({
                getMemory: getEntryMemory,
                ffiState: entry.ffi,
                extRecord,
                checkAlive: () => entry.ctx.vm !== 0,
                isParallel: () => entry.ffi.parallelRunning,
                mintWait: () =>
                    typeof mintWait === 'function' && entry.ctx.vm !== 0
                        ? mintWait(entry.ctx.vm)
                        : 0,
                settleWait: (token, status) => {
                    if (typeof settleWait === 'function' && entry.ctx.vm !== 0) {
                        settleWait(entry.ctx.vm, token, status);
                    }
                },
                startWorkerAsyncImpl: null,
                onEnter,
                onLeave,
            });
            const ext = extRecord.ext;
            if (typeof ext['createMainImports'] === 'function') {
                ffiLink(imports, 'ffi:', extName, ext['createMainImports'], rt, entry.ffi.mainFields);
            }
            if (typeof ext['createLaneImports'] === 'function') {
                ffiLink(imports, 'ffi-lane:', extName, ext['createLaneImports'], rt, entry.ffi.laneFields);
            }
        }
        imports['rive_ffi_v1'] = {
            'has': (modPtr, modLen, fieldPtr, fieldLen) =>
                ffiHasInState(
                    entry.ffi,
                    getEntryMemory,
                    modPtr,
                    modLen,
                    fieldPtr,
                    fieldLen,
                    false
                ),
            'take': (token, outPtr, outCap) =>
                ffiTakeFromState(
                    entry.ffi,
                    getEntryMemory,
                    token,
                    outPtr,
                    outCap,
                    // take(0) is librive's only after a C++ extension call.
                    nativeFfi
                        ? (t, p, c) =>
                              t !== 0 || entry.ffi.nativeResult ? nativeFfi['take'](t, p, c) : 0
                        : null
                ),
            'release': (handle) => {
                handle >>>= 0;
                if ((handle & kFfiJsBit) !== 0) {
                    entry.ffi.resources.release(handle);
                    return;
                }
                if (nativeFfi && typeof nativeFfi['release'] === 'function') {
                    nativeFfi['release'](handle);
                }
            },
        };
        const linked = ownNames(imports);
        // The browser refuses a module with an import nothing provides.
        const unlinked = ffiUnlinkedImport(entry.ffi);
        for (const wanted of WebAssembly.Module.imports(module)) {
            if (wanted['kind'] === 'function') {
                const space = (linked[wanted['module']] ??= Object.create(null));
                space[wanted['name']] ??= unlinked(wanted['module'], wanted['name']);
            }
        }
        return linked;
    }

    // A module picks its export names and they go on librive's stack. No flag
    // librive knows is this long.
    const kFlagExportLimit = 64;

    // Before its lanes compile and a start liftStart left in place runs, as
    // top levels already pass strings and a refused module must do neither.
    function announceExports(entry, module) {
        for (const { name } of WebAssembly.Module.exports(module)) {
            if (!name.startsWith('__rive') || name.length > kFlagExportLimit) {
                continue;
            }
            const mark = host.stackSave();
            const capacity = name.length * 3 + 1;
            const ptr = host.stackAlloc(capacity);
            host.writeUtf8(name, ptr, capacity);
            host.exports['_rive_web_vm_module_export'](entry.ctx.vm, ptr);
            host.stackRestore(mark);
        }
        const refusal =
            host.exports['_rive_web_vm_start_refusal'](entry.ctx.vm);
        if (refusal !== 0) {
            throw new Error(host.utf8(refusal));
        }
    }

    function adopt(entry, instance) {
        entry.memory = instance.exports['memory'];
        entry.bytes = null;
        // State of the call in progress, which a trap unwinds without
        // restoring; a global the module cannot write is not state.
        entry.callState = Object.keys(instance.exports)
            .filter((name) => name.startsWith('__riveCall'))
            .map((name) => instance.exports[name])
            .filter((global) => {
                if (!(global instanceof WebAssembly.Global)) {
                    return false;
                }
                try {
                    global.value = global.value;
                    return true;
                } catch {
                    return false;
                }
            });
        // One stack for nested calls, so hot paths allocate nothing.
        entry.callSaved = [];
        // A metered module's own fuel bounds its top level, as it does its
        // calls.
        const fuelMs = host.exports['_rive_web_vm_start_fuel'](entry.ctx.vm);
        const arm = instance.exports['__riveFuelArm'];
        const end = instance.exports['__riveFuelEnd'];
        const fueled = fuelMs > 0 && arm !== undefined && end !== undefined;
        const booting = host.exports['_rive_web_vm_booting'];
        booting(entry.ctx.vm);
        const mark = host.stackSave();
        // A wait in the top level moves a metered module's fuel on with a call.
        entry.instance = instance;
        try {
            if (fueled) arm(fuelMs);
            instance.exports[kLiftedStartExport]?.();
            if (fueled) end();
        } catch (error) {
            entry.instance = null;
            // A host fault skips the epilogues of the librive frames it unwinds.
            host.stackRestore(mark);
            entry.ctx.raised = null;
            throw error;
        } finally {
            booting(0);
        }
    }

    async function prepareEntry(entry) {
        try {
            const lifted = liftStart(withMemory(entry));
            const module = await WebAssembly.compile(lifted);
            const members = memberBytes(entry, lifted);
            if (entry.ctx.vm === 0) {
                return;
            }
            announceExports(entry, module);
            const lanes = prepareLanes(module);
            buildAudioEarly(module);
            const instance = await WebAssembly.instantiate(
                module,
                importsFor(entry, module)
            );
            await lanes;
            // Released while instantiating.
            if (entry.ctx.vm === 0) {
                return;
            }
            adopt(entry, instance);
            adoptMembers(entry, members);
            if (entry.parallel !== null) {
                await parallel.ready(entry.parallel);
            }
        } catch (error) {
            entry.error = errorText(error);
        }
    }

    // Lanes run the lane modules a script module carries, on whichever thread
    // runs them, reaching only their own natives, shared memory and the console.

    // Compiled lane modules, oldest first, matched by id or by their lifted
    // bytes, which librive hands over; a dropped one only costs a recompile.
    const laneModules = [];
    const kLaneModuleCache = 8;
    // The page's idle pthread workers, on a pthread build.
    let threads = () => [];
    // A team thread's worker by thread, on a pthread build.
    let teamWorkerOf = null;
    const parallel = createParallel({
        can: () => teamWorkerOf !== null,
        start() {
            const thread = host.exports['_rive_web_parallel_team_thread']();
            return thread === 0 ? null : (teamWorkerOf(thread) ?? null);
        },
    });

    function sameBytes(a, b) {
        if (a.length !== b.length) {
            return false;
        }
        for (let i = 0; i < a.length; i++) {
            if (a[i] !== b[i]) {
                return false;
            }
        }
        return true;
    }

    function cacheLane(bytes, module, error) {
        // job is the instance a finished job left on this thread for the next.
        const compiled = { bytes, module, error, ids: new Set(), job: null };
        laneModules.push(compiled);
        if (laneModules.length > kLaneModuleCache) {
            laneModules.shift();
        }
        return compiled;
    }

    const laneCached = (bytes) => laneModules.some((lane) => sameBytes(lane.bytes, bytes));

    // A thread that missed the page's compile compiles its own.
    function shareLane(bytes, module) {
        if (laneCached(bytes)) {
            return;
        }
        cacheLane(bytes, module, null);
        for (const worker of threads()) {
            ffiWatchWorker(worker);
            worker.postMessage({ 'riveLane': { 'bytes': bytes, 'module': module } });
        }
    }

    // What a pool thread takes from its page while it idles.
    const takeLane = (data) => {
        if (parallel.message(data)) {
            return;
        }
        const extensions = data?.['riveFfiExtensions'];
        if (extensions !== undefined) {
            ffiThreadLoad(extensions);
            return;
        }
        const lane = data?.['riveLane'];
        if (lane !== undefined) {
            shareLane(lane['bytes'], lane['module']);
        }
    };
    if (threadHooks !== null) {
        threadHooks['listen']?.(takeLane);
    } else if (nodeThreads?.isMainThread === false) {
        nodeThreads.parentPort.on('message', takeLane);
    } else if (globalThis.WorkerGlobalScope !== undefined) {
        globalThis.addEventListener('message', (event) => takeLane(event.data));
    }

    function checkLaneImports(module, kind) {
        for (const wanted of WebAssembly.Module.imports(module)) {
            if (laneImportRefusal(kind, wanted['module'], wanted['name']) !== null) {
                throw new Error(laneImportError(wanted['module'], wanted['name']));
            }
        }
    }

    // Compiles a main module's lane sections for every thread, off the page's
    // thread unless now. One that fails is left to fail where it first runs.
    function prepareLanes(main, now = false) {
        const compiles = [];
        for (const [name, kind] of kLaneSections) {
            for (const section of WebAssembly.Module.customSections(main, name)) {
                const bytes = liftStart(new Uint8Array(section));
                if (laneCached(bytes)) {
                    continue;
                }
                const share = (module) => {
                    checkLaneImports(module, kind);
                    shareLane(bytes, module);
                };
                if (now) {
                    try {
                        share(new WebAssembly.Module(bytes));
                    } catch (error) {}
                } else {
                    compiles.push(WebAssembly.compile(bytes).then(share).catch(() => {}));
                }
            }
        }
        return Promise.all(compiles);
    }

    function laneModule(id, bytes, kind) {
        let compiled = laneModules.find((lane) => lane.ids.has(id));
        if (compiled === undefined) {
            const lifted = bytes();
            compiled = laneModules.find((lane) => sameBytes(lane.bytes, lifted));
            if (compiled === undefined) {
                compiled = cacheLane(lifted, null, null);
                try {
                    const module = new WebAssembly.Module(lifted);
                    checkLaneImports(module, kind);
                    compiled.module = module;
                } catch (error) {
                    compiled.error = errorText(error);
                }
            }
            compiled.ids.add(id);
            if (compiled.ids.size > kLaneModuleCache) {
                compiled.ids.delete(compiled.ids.values().next().value);
            }
        }
        return compiled;
    }

    // A lane's shared imports: librive's natives, or with twin Atomics on
    // librive's heap reaching owner's objects, as an audio worklet does.
    function sharedImports(twin = false, owner = 0) {
        return (memory, fail) =>
            twin
                ? createSharedLaneImports(
                      () => host.heapU8().buffer,
                      host.exports['_rive_shared_table'](),
                      owner,
                      memory,
                      null,
                      fail
                  )
                : createRiveModuleImports(
                      librive(
                          { vm: 1, raised: null, hostFault: false, counters },
                          'rive_shared_v1'
                      ),
                      memory,
                      'rive_shared_v1'
                  )['rive_shared_v1'];
    }

    // A browser cannot interrupt a lane, so a metered one's fuel checks throw
    // why librive would.
    function laneFuel(lane) {
        const stop = host.laneStop(lane);
        if (stop !== null) {
            throw stop;
        }
    }

    // Copies what librive holds for a lane's take() into the lane's memory:
    // take(out, capacity) copies a result that fits and reports its size.
    function ffiTakeFromLibrive(take, getMemory, outPtr, outCap) {
        // Without a buffer librive reports the size and keeps the result.
        const size = take(0, 0) >>> 0;
        if (size === 0 || size > outCap) {
            return size;
        }
        const buffer = getMemory().buffer;
        if (outPtr + size > buffer.byteLength) {
            throw new Error('out of bounds memory access');
        }
        const ptr = host.malloc(size);
        if (!ptr) {
            throw new Error('rive_ffi_v1.take: out of memory');
        }
        try {
            take(ptr, size);
            new Uint8Array(buffer, outPtr, size).set(host.heapU8().subarray(ptr, ptr + size));
        } finally {
            host.free(ptr);
        }
        return size;
    }

    // A worker lane's take() of a result its page delivered through librive,
    // copied from librive's heap into the lane's memory.
    function ffiWorkerTake(lane, getMemory, token, outPtr, outCap) {
        const take = host?.exports?.['_rive_web_ffi_worker_take'];
        return typeof take === 'function'
            ? ffiTakeFromLibrive(
                  (out, capacity) => take(lane, token, out, capacity),
                  getMemory,
                  outPtr,
                  outCap
              )
            : 0;
    }

    // A lane's take(0) of the result its last C++ extension call left.
    function ffiLaneTake(getMemory, outPtr, outCap) {
        const take = host?.exports?.['_rive_web_ffi_lane_take'];
        return typeof take === 'function'
            ? ffiTakeFromLibrive(take, getMemory, outPtr, outCap)
            : 0;
    }

    // A lane's FFI imports: what each granted extension loaded on this
    // thread makes for lanes, and has() and take() over what it linked.
    function createLaneFfiImports(laneFfiState, startWorkerAsyncImpl, lane) {
        return (getMemory) => {
            const extra = {};
            if (isWorkerThread) {
                ffiThreadEnsure(laneFfiState.grantedNames);
            }
            const nativeScope = {
                env: kFfiLaneEnv,
                getMemory,
                trap: null,
                enter: (fnName) => {
                    if (laneFfiState.ended) {
                        throw new Error(fnName + ': script VM was released');
                    }
                    laneFfiState.lastResult = null;
                    laneFfiState.nativeResult = true;
                },
                fault: () => {
                    laneFfiState.nativeResult = false;
                },
                leave: () => {},
            };
            for (const extName of laneFfiState.grantedNames) {
                if (ffiLinkNative(extra, extName, laneFfiState, nativeScope, true)) {
                    continue;
                }
                const extRecord = ffiExtensions.get(extName);
                if (extRecord === undefined) {
                    continue;
                }
                laneFfiState.linked.add(extName);
                const factory = extRecord.ext['createLaneImports'];
                if (typeof factory !== 'function') {
                    continue;
                }
                const rt = ffiBuildRuntime({
                    getMemory,
                    ffiState: laneFfiState,
                    extRecord,
                    checkAlive: () => !laneFfiState.ended,
                    isParallel: () => false,
                    mintWait: () => 0,
                    settleWait: () => {},
                    startWorkerAsyncImpl,
                    onEnter: null,
                    onLeave: null,
                });
                ffiLink(extra, 'ffi-lane:', extName, factory, rt, laneFfiState.laneFields);
            }
            extra['rive_ffi_v1'] = {
                'has': (modPtr, modLen, fieldPtr, fieldLen) =>
                    ffiHasInState(
                        laneFfiState,
                        getMemory,
                        modPtr,
                        modLen,
                        fieldPtr,
                        fieldLen,
                        true
                    ),
                'take': (token, outPtr, outCap) =>
                    ffiTakeFromState(
                        laneFfiState,
                        getMemory,
                        token,
                        outPtr,
                        outCap,
                        (t, p, c) => {
                            if (t === 0) {
                                return laneFfiState.nativeResult
                                    ? ffiLaneTake(getMemory, p, c)
                                    : 0;
                            }
                            return laneFfiState.kind === 'worker'
                                ? ffiWorkerTake(lane, getMemory, t, p, c)
                                : 0;
                        }
                    ),
            };
            return extra;
        };
    }

    // The instance a job left idle on this thread, or a new one, whose imports
    // reach whichever job it runs. One linked before an extension loaded on
    // this thread is not reused.
    function jobInstance(compiled, grants) {
        const idle = compiled.job;
        if (
            idle !== null &&
            idle.ffiGrants === grants &&
            idle.ffiGeneration === ffiThreadGeneration
        ) {
            compiled.job = null;
            idle.timers.clear();
            idle.ffiState.lastResult = null;
            idle.ffiState.nativeResult = false;
            idle.ffiState.settledResults.clear();
            return idle;
        }
        const ffiState = ffiCreateState(grants, 'job');
        const job = {
            lane: 0,
            cancelled: null,
            reuseMaxPages: 0,
            timers: new Map(),
            reset: false,
            ffiGrants: grants,
            ffiGeneration: ffiThreadGeneration,
            ffiState,
        };
        return Object.assign(
            job,
            instantiateLane({
                module: compiled.module,
                natives: 'rive_job_v1',
                own: () => ({
                    'cancelled': () => job.cancelled(),
                    'reuse_pages': () => job.reuseMaxPages,
                }),
                extraImports: createLaneFfiImports(ffiState, null, 0),
                unlinked: ffiUnlinkedImport(ffiState),
                shared: sharedImports(),
                log: (line) => host.laneLog(job.lane, line),
                timers: job.timers,
                now: laneNow,
                fuel: () => laneFuel(job.lane),
            })
        );
    }

    // A stop reaches a running job through its cancelled() and its fuel
    // checks. The output views the job's memory.
    function runJob(lane, id, bytes, entry, input, cancelled, reuseMaxPages, ffiGrants = 0) {
        const compiled = laneModule(id, bytes, 'job');
        if (compiled.error !== null) {
            return { ok: false, error: compiled.error };
        }
        const job = jobInstance(compiled, ffiGrants >>> 0);
        if (job.error !== undefined) {
            return { ok: false, error: job.error };
        }
        job.lane = lane;
        job.cancelled = cancelled;
        job.reuseMaxPages = reuseMaxPages;
        const entered = enterLane(
            job,
            { prefix: kLaneEntryPrefixes['job'], entry, input },
            job.reset
        );
        if (entered.error !== undefined) {
            return { ok: false, error: entered.error };
        }
        try {
            const buffer = job.memory.buffer;
            const words = new Uint32Array(buffer, entered.result >>> 0, 2);
            const output =
                words[1] === 0 ? new Uint8Array(0) : new Uint8Array(buffer, words[0], words[1]);
            // Only a job that returned, unstopped, with small memory leaves its
            // instance; the next resets it once this output is copied out.
            if (
                job.exports[kLaneResetExport] !== undefined &&
                buffer.byteLength <= reuseMaxPages * 65536 &&
                !cancelled()
            ) {
                job.reset = true;
                compiled.job = job;
            }
            return { ok: true, output };
        } catch (error) {
            return { ok: false, error: job.failure(error) };
        }
    }

    // Workers keep their instance between wakes, on the thread that started
    // them; librive steps each one and owns its waits.
    const workers = new Map();
    let nextWorker = 1;

    // A worker's natives call back into librive through natives; lane is
    // its WasmLane, which librive's worker call bridge takes.
    function workerStart(lane, id, bytes, entry, input, natives, ffiGrants = 0) {
        const compiled = laneModule(id, bytes, 'worker');
        if (compiled.error !== null) {
            return { ok: false, error: compiled.error };
        }
        const ffiState = ffiCreateState(ffiGrants, 'worker');
        // Calls running on this thread, aborted when the worker ends.
        const inlineCalls = new Set();
        ffiState.inlineCalls = inlineCalls;
        let workerId = 0;
        // librive's wait tokens; a host without them (tests) wakes directly.
        const hasNativeWaits =
            typeof natives?.ffiMintWait === 'function' &&
            typeof natives?.ffiSettleWait === 'function';
        const mintWorkerWait = () =>
            hasNativeWaits
                ? natives.ffiMintWait() >>> 0
                : (ffiState.nextStandaloneToken++) >>> 0;
        // Settles a wait this thread holds the result of.
        const settleHere = (token, status, bytes) => {
            if (ffiState.ended) {
                return;
            }
            if (bytes !== null && bytes !== undefined && bytes.byteLength > 0) {
                ffiState.settledResults.set(
                    token,
                    bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes)
                );
            }
            if (hasNativeWaits) {
                natives.ffiSettleWait(token, status);
            } else if (workerId !== 0 && workers.has(workerId)) {
                workerWake(workerId, token, status);
            }
        };
        const startWorkerAsyncImpl = (extName, field, copiedArgs, encodeResult, fnName) => {
            if (ffiState.ended) {
                throw new Error(fnName + ': worker has ended');
            }
            if (!ffiState.grantedNames.has(extName)) {
                throw new Error(fnName + ': extension is not granted to this file');
            }
            const token = mintWorkerWait();
            if (token === 0) {
                return 0;
            }
            if (isWorkerThread) {
                return startOnPage(token, extName, field, copiedArgs, fnName);
            }
            // On the page's thread the call runs here, as on the VM's.
            const extRecord = ffiExtensions.get(extName);
            const cancel = ffiCancellation();
            inlineCalls.add(cancel);
            let running;
            try {
                let raw;
                if (typeof copiedArgs === 'function') {
                    raw = copiedArgs(cancel.ctx);
                } else if (typeof extRecord?.ext['callAsync'] === 'function') {
                    raw = extRecord.ext['callAsync'](field, copiedArgs, cancel.ctx);
                } else {
                    throw new Error(fnName + ': the extension has no callAsync');
                }
                running = Promise.resolve(raw);
            } catch (error) {
                running = Promise.reject(error);
            }
            running
                .then((value) => {
                    if (cancel.cancelled()) {
                        return;
                    }
                    const encoded = encodeResult(value);
                    settleHere(token, encoded['status'], encoded['bytes'] ?? null);
                })
                .catch((error) => {
                    const failed = ffiRejection(error);
                    settleHere(token, failed.status, failed.bytes);
                })
                .catch((error) => {
                    console.error('rive: could not settle ' + fnName + ': ' + errorText(error));
                })
                .finally(() => inlineCalls.delete(cancel));
            return token;
        };
        // On a pool thread, which takes no messages and runs no promises
        // while librive steps it, the call runs on the page, as natively on
        // the VM's thread. librive holds the worker for the call and wakes it
        // with the page's result; its take() reads the bytes from librive.
        const startOnPage = (token, extName, field, copiedArgs, fnName) => {
            const failHere = (message) => {
                const failed = ffiRejection(fnName + ': ' + message);
                settleHere(token, failed.status, failed.bytes);
                return token;
            };
            const begin = host?.exports?.['_rive_web_ffi_worker_call_begin'];
            if (typeof begin !== 'function' || postToPage === null) {
                return failHere('this thread has no way to reach the page thread');
            }
            if (typeof copiedArgs === 'function') {
                return failHere('a worker thread cannot send a function to the page thread');
            }
            const callId = begin(lane, token) >>> 0;
            if (callId === 0) {
                return failHere('worker has ended');
            }
            ffiState.workerCalls.set(token, callId);
            try {
                postToPage({
                    'riveFfiWorkerCall': {
                        'callId': callId,
                        'ext': extName,
                        'field': field,
                        'args': copiedArgs,
                        'grants': ffiState.grants,
                    },
                });
            } catch (error) {
                // Arguments the page cannot receive.
                ffiState.workerCalls.delete(token);
                const failed = ffiRejection(fnName + ': ' + errorText(error));
                ffiSettleWorkerCall(callId, failed.status, failed.bytes);
            }
            return token;
        };
        const started = startLane({
            module: compiled.module,
            natives: 'rive_worker_v1',
            // A view of the worker's memory, which librive copies once.
            own: (memory) => ({
                'finished': (ok, at, length) =>
                    natives.finished(
                        ok,
                        new Uint8Array(memory().buffer, at >>> 0, length >>> 0)
                    ),
                'wait': natives.wait,
                'stopping': natives.stopping,
            }),
            extraImports: createLaneFfiImports(ffiState, startWorkerAsyncImpl, lane),
            unlinked: ffiUnlinkedImport(ffiState),
            onThrow: (text) => host.laneFail(lane, text),
            shared: sharedImports(),
            log: (line) => host.laneLog(lane, line),
            now: laneNow,
            fuel: () => laneFuel(lane),
            prefix: kLaneEntryPrefixes['worker'],
            entry,
            input,
            free: true,
        });
        if (started.error !== undefined) {
            ffiEndWorker(ffiState);
            return { ok: false, error: started.error };
        }
        const worker = nextWorker++;
        workerId = worker;
        workers.set(worker, {
            wake: started.exports[kWorkerWakeExport],
            collect: started.exports[kFrameMinorExport],
            ffiState,
        });
        return { ok: true, id: worker };
    }

    // A worker's async calls end with it: those here are aborted, those on
    // the page are dropped from librive (releasing the worker) and the page
    // told, so their signals abort.
    function ffiEndWorker(ffiState) {
        if (ffiState.ended) {
            return;
        }
        ffiState.ended = true;
        ffiState.settledResults.clear();
        ffiState.lastResult = null;
        for (const cancel of ffiState.inlineCalls ?? []) {
            cancel.abort();
        }
        ffiState.inlineCalls?.clear();
        if (ffiState.workerCalls.size > 0) {
            const callIds = [...ffiState.workerCalls.values()];
            ffiState.workerCalls.clear();
            const drop = host?.exports?.['_rive_web_ffi_worker_call_drop'];
            for (const callId of callIds) {
                if (typeof drop === 'function') {
                    drop(callId);
                }
            }
            try {
                postToPage?.({ 'riveFfiWorkerCancel': callIds });
            } catch {}
        }
    }

    // Returns null once the worker took the wake, else the error.
    function workerWake(worker, wait, value) {
        const entry = workers.get(worker);
        try {
            entry.wake(wait, value);
            return null;
        } catch (error) {
            return errorText(error);
        } finally {
            entry?.ffiState?.settledResults.delete(wait >>> 0);
            entry?.ffiState?.workerCalls.delete(wait >>> 0);
        }
    }

    // Back at the host no frame is live, so the frame collector may run.
    // Returns null, or the error that ended the worker.
    function workerCollect(worker) {
        try {
            workers.get(worker)?.collect?.();
            return null;
        } catch (error) {
            return errorText(error);
        }
    }

    function workerEnd(worker) {
        const entry = workers.get(worker);
        if (entry !== undefined) {
            ffiEndWorker(entry.ffiState);
        }
        workers.delete(worker);
    }
    // A processor rendered offline: librive pulls each block.
    const processors = new Map();
    let nextProcessor = 1;

    function processorStart(lane, id, bytes, entry, input, format, sharedOwner) {
        const compiled = laneModule(id, bytes, 'processor');
        if (compiled.error !== null) {
            return { ok: false, error: compiled.error };
        }
        const started = startProcessorLane(
            compiled.module,
            entry,
            input,
            format,
            sharedImports(laneTwin, sharedOwner),
            (line) => host.laneLog(lane, line)
        );
        if (started.error !== undefined) {
            return { ok: false, error: started.error };
        }
        const processor = nextProcessor++;
        processors.set(processor, started.lane);
        return { ok: true, id: processor };
    }

    function processorRender(processor, frames, startFrame, sink) {
        return processors.get(processor).render(frames, startFrame, sink);
    }

    // Processors in real time run on an audio worklet that reaches librive's
    // heap through Atomics; README.md says what the host provides for it.

    // owners: the librive processor and module behind each worklet id.
    // ring and memory: see audioEngineRing and audioEngineRate.
    const audio = { output: null, owners: new Map(), next: 1, ring: null, memory: null };
    // A file without scripts has no host, and its audio engine's heap alone.
    const heapMemory = () => host?.memory() ?? audio.memory;
    const sharedTable = () => host?.exports['_rive_shared_table']() ?? 0;
    // Checks of the worklet's block counter that may see no block before the
    // output ends. A start outlasts init's budget, which ends a metered one.
    const kStallCheckMs = 50;
    const kStallChecks = 2;
    const kStartStallChecks = kProcessorInitMs / kStallCheckMs + 10;
    const kReadyChecks = 40;
    // A stuck browser worklet holds up only its own context, and a slow block
    // that returns fails on its budget, so a stall there must last longer.
    const kBrowserStallChecks = 20;
    // An ended NRDP thread ran on for up to 39 ms on the devices we measured.
    const kEndedThreadMs = 200;
    const kContextClosed = 'script audio context closed';
    const kThreadStalled = 'processor stalled the audio thread';
    // A context the browser lets start does so well within this.
    const kGestureWaitMs = 1000;

    // NRDP's names are quoted so a closure compiled host keeps them.
    const nrdp = () => globalThis['nrdp'];
    const onNrdp = () => nrdp()?.['audio']?.['output'] !== undefined;

    // The worklet a host serves, else the one a threaded build carries, which
    // needs nothing served beside the runtime. NRDP only runs its own bundle.
    let carriedWorklet = null;
    function workletUrl() {
        const given = runner['audioWorkletUrl'];
        if (typeof given === 'string') {
            return given;
        }
        const source = Module['riveAudioWorkletSource'];
        if (onNrdp() || typeof source !== 'string') {
            return null;
        }
        carriedWorklet ??= URL.createObjectURL(
            new Blob([source], { type: 'text/javascript' })
        );
        return carriedWorklet;
    }

    // Null when processors can run in real time, else why not.
    function audioRefusal() {
        if (!onNrdp() && globalThis.crossOriginIsolated !== true) {
            return 'real time audio needs cross origin isolation';
        }
        // The worklet reaches librive's heap through Atomics.
        if (
            typeof SharedArrayBuffer === 'undefined' ||
            !(heapMemory()?.buffer instanceof SharedArrayBuffer)
        ) {
            return 'real time audio needs librive built with threads';
        }
        return scenePage() !== undefined ? remoteRefusal() : outputRefusal();
    }

    // Null when this page can run a real time output, else why not.
    function outputRefusal() {
        if (workletUrl() === null) {
            return 'real time audio needs riveScripting.audioWorkletUrl';
        }
        if (typeof AudioContext === 'undefined') {
            return 'real time audio needs Web Audio';
        }
        const given = runner['audioContext'];
        if (given?.state === 'closed') {
            return 'real time audio cannot start on a closed AudioContext';
        }
        // A stuck worklet holds every later addModule on its context.
        if (contextHolds.get(given)?.stalled) {
            return "real time audio stalled the host's AudioContext; hand riveScripting a new one";
        }
        return null;
    }

    // What both outputs share: messages queue until the worklet can take
    // them, and those that never reach it fail their processors.
    function audioQueue() {
        let queue = [];
        let send = null;
        return {
            post(message) {
                if (send !== null) {
                    send(message);
                } else {
                    queue.push(message);
                }
            },
            open(sender) {
                send = sender;
                for (const message of queue) {
                    send(message);
                }
                queue = [];
            },
            fail(text) {
                for (const message of queue) {
                    audioEvent({ 'id': message['id'], 'kind': 'failed', 'text': text });
                }
                queue = [];
            },
        };
    }

    // Names this instance's heap to a worklet, and with a Worker's id added
    // that Worker's: another instance on the page may mix on the same context.
    const kHeapKey = Math.random().toString(36).slice(2);
    // The worklets run uncompiled, so keys that cross to them are quoted. A
    // node runs this instance's processors, or those of a file in a Worker.
    const ownHeap = (holds) => ({
        'memory': heapMemory(),
        'table': sharedTable(),
        'counter': holds.buffer,
    });
    const workletOptions = (heap, key) => ({
        'numberOfInputs': 0,
        'numberOfOutputs': 1,
        'outputChannelCount': [2],
        'processorOptions': {
            'memory': heap['memory'],
            'table': heap['table'],
            'counter': heap['counter'],
            'heap': key,
        },
    });

    const newHolds = () => new Int32Array(new SharedArrayBuffer(kHoldWords * 4));

    // Frees the lock and lane word a worklet that is surely gone left held.
    const releaseLane = (holds) =>
        releaseSharedLane(() => heapMemory().buffer, sharedTable(), holds);

    function failOwners(text) {
        for (const id of [...audio.owners.keys()]) {
            audioEvent({ 'id': id, 'kind': 'failed', 'text': text });
        }
    }

    // Calls end with why once the worklet stops counting blocks for
    // stallChecks while processors wait on it, or once context closes.
    function watchBlocks(context, holds, readyChecks, stallChecks, end, closed = end) {
        let ready = false;
        let seen = -1;
        let stalled = 0;
        const timer = setInterval(() => {
            if (context.state === 'closed') {
                clearInterval(timer);
                closed(kContextClosed);
                return;
            }
            const now = Atomics.load(holds, kHoldBlocks);
            // A suspended context renders nothing without being stuck. A
            // stall outlives the stop of the processor that caused it.
            const waiting =
                (audio.owners.size > 0 || audio.ring !== null || stalled > 0) &&
                context.state === 'running';
            stalled = now === seen && waiting ? stalled + 1 : 0;
            seen = now;
            const limit = !ready
                ? readyChecks
                : Atomics.load(holds, kHoldStarting) !== 0
                  ? kStartStallChecks
                  : stallChecks;
            if (stalled >= limit) {
                clearInterval(timer);
                end(ready ? kThreadStalled : 'script audio worklet never answered');
            }
        }, kStallCheckMs);
        return {
            ready() {
                ready = true;
                stalled = 0;
            },
            stop: () => clearInterval(timer),
        };
    }

    // An output the host's worklet runs. sent: the modules it has the bytes
    // of, so each crosses once; a worklet that lost them asks again.
    function audioOutputOf(context, queue) {
        return { context, post: queue.post, sent: new Set(), queue, begin: null, stalled: null };
    }

    // An output that failed or was ended: what it still queued fails, and the
    // next start makes a fresh one. Ends the context when it was ours.
    function dropOutput(output, text, close = true) {
        output.queue.fail(text);
        if (audio.output === output) {
            audio.output = null;
        }
        if (close && runner['audioContext'] === undefined) {
            output.context.close?.();
        }
    }

    const noWorklet = (error) =>
        'script audio has no worklet: ' + errorText(error);

    // A browser context's worklet keeps one lane word until the context
    // closes, unless it stalled, as a stalled worklet may yet run.
    const contextHolds = new WeakMap();

    function browserHolds(context) {
        let holds = contextHolds.get(context);
        if (holds === undefined) {
            holds = { words: newHolds(), stalled: false };
            contextHolds.set(context, holds);
            context.addEventListener('statechange', () => {
                if (context.state === 'closed' && !holds.stalled) {
                    releaseLane(holds.words);
                }
            });
        }
        return holds;
    }

    // iOS mutes the default ambient session at the silent switch, which video
    // plays through.
    function playbackSession() {
        const session = globalThis.navigator?.['audioSession'];
        if (session?.['type'] === 'auto') {
            session['type'] = 'playback';
        }
    }

    const gestureWaits = new WeakSet();

    // Browsers start audio only after a gesture, so a context only the runner
    // holds resumes on the page's first one, and warns once while it waits.
    function waitForGesture(context, onGesture = () => context.resume()) {
        if (gestureWaits.has(context)) {
            return;
        }
        gestureWaits.add(context);
        const gestures = ['pointerdown', 'pointerup', 'keydown', 'touchend'];
        const resume = () => onGesture();
        const waiting = setTimeout(
            () => console.warn('script audio waits for a click, tap or key press on the page'),
            kGestureWaitMs
        );
        const started = () => {
            if (context.state === 'running' || context.state === 'closed') {
                gestureWaits.delete(context);
                clearTimeout(waiting);
                context.removeEventListener('statechange', started);
                for (const gesture of gestures) {
                    globalThis.removeEventListener(gesture, resume, { capture: true });
                }
            }
        };
        for (const gesture of gestures) {
            globalThis.addEventListener(gesture, resume, { capture: true });
        }
        context.addEventListener('statechange', started);
        started();
    }

    function ownContext() {
        playbackSession();
        const context = new AudioContext();
        waitForGesture(context);
        return context;
    }

    // Holds an early output suspended; its first start calls what this returns.
    function holdUntilStart(context, started) {
        let held = true;
        // A page that already had a gesture, or allows autoplay, starts it.
        let allowed = false;
        const hold = () => {
            if (held && context.state === 'running') {
                allowed = true;
                context.suspend();
            }
        };
        context.addEventListener('statechange', hold);
        hold();
        return () => {
            held = false;
            context.removeEventListener('statechange', hold);
            playbackSession();
            const activation = globalThis.navigator?.['userActivation'];
            // A frame can play on its parent's gesture, which its own
            // activation leaves out.
            const policy = globalThis.document?.['permissionsPolicy'] ??
                globalThis.document?.['featurePolicy'];
            const framed = (globalThis.top ?? globalThis) !== globalThis &&
                policy?.['allowsFeature']?.('autoplay') !== false;
            // A page that never had a gesture refuses it, and Chrome warns.
            if (allowed || framed || activation?.['hasBeenActive'] !== false) {
                context.resume();
            }
            // Safari resumes only inside the gesture itself.
            if (context.state !== 'running') {
                waitForGesture(context);
            }
            started();
        };
    }

    // Leaves the mix, and tells its thread the page gave up on it.
    function endNode(node) {
        node.port.onmessage = null;
        node.port.postMessage({ 'kind': 'end' });
        node.disconnect();
    }

    function browserOutput(early = false) {
        const context = runner['audioContext'] ?? (early ? new AudioContext() : ownContext());
        const queue = audioQueue();
        const output = audioOutputOf(context, queue);
        const holds = browserHolds(context);
        let node = null;
        let watch = null;
        const closed = (text) => {
            if (audio.output === output) {
                watch?.stop();
                failOwners(text);
                dropOutput(output, text, false);
            }
        };
        // Nothing ends a worklet stuck in a block, so its processors fail and the node
        // leaves the mix in case it returns. Chrome's close would wait on that thread.
        output.stalled = (text) => {
            watch?.stop();
            if (node !== null) {
                endNode(node);
            }
            failOwners(text);
            dropOutput(output, text, false);
        };
        const startWatch = () => {
            watch = watchBlocks(
                context,
                holds.words,
                Infinity,
                kBrowserStallChecks,
                (text) => stallContext(context, text),
                closed
            );
            if (node !== null) {
                watch.ready();
            }
        };
        context.addEventListener('statechange', () => {
            if (context.state === 'closed') {
                closed(kContextClosed);
            }
        });
        context.audioWorklet
            .addModule(workletUrl())
            .then(() => {
                node = new AudioWorkletNode(
                    context,
                    kProcessorNode,
                    workletOptions(ownHeap(holds.words), kHeapKey)
                );
                node.port.onmessage = (event) => audioEvent(event.data);
                node.connect(context.destination);
                watch?.ready();
                queue.open((message) => node.port.postMessage(message));
            })
            .catch((error) => {
                watch?.stop();
                dropOutput(output, noWorklet(error));
            });
        if (early) {
            output.begin = holdUntilStart(context, startWatch);
        } else {
            startWatch();
        }
        return output;
    }

    // A file in a Worker of its own has no AudioContext: its page plays it on
    // a node of the page's over the Worker's heap.
    const kRemoteStates = ['suspended', 'running', 'closed'];
    // How long a Worker waits for its page, which answers between its own
    // tasks, and how long before it asks a page that never answered again.
    const kRemoteAskMs = 2000;
    const kRemoteRetryMs = 10000;
    // A refusal costs no wait, so that page is asked again this soon, then
    // twice as long after each refusal in a row, up to kRemoteRetryMs.
    const kRemoteSeekMs = 1000;
    // How often a ring without an output looks: a little past that, so a
    // refusal that old is asked again.
    const kRingSeekMs = kRemoteSeekMs + kStallCheckMs;
    // What an engine renders ahead of its output, 21 ms at 48 kHz, since its
    // thread wakes when the system lets it.
    const kRingAheadFrames = 1024;
    // A thread told to end marks it within a start's allowance, unless a file
    // stuck it.
    const kEndedMs = kStartStallChecks * kStallCheckMs;

    // What rive_scene_extern.js gives a Worker's instance to reach its page.
    const scenePage = () => Module['riveScenePage'];
    let remote = null;
    let refusedWait = kRemoteSeekMs;
    // Why the last output failed before it was ready, and until when that
    // stands for the page's answer.
    let failed = { text: '', until: 0 };

    function backOff() {
        const wait = refusedWait;
        refusedWait = Math.min(kRemoteRetryMs, wait * 2);
        return wait;
    }

    // The page ends the node it made for request, now or when it answers late.
    function endRemote(request) {
        request.port.postMessage({ 'kind': 'end' });
        request.port.close();
        if (remote === request) {
            remote = null;
        }
    }

    // Asks the page for an output and waits for its answer. A page that
    // refused, or never answered, is asked again, but not at every call.
    function remoteAudio() {
        if (
            remote !== null &&
            (Atomics.load(remote.state, kRemoteAnswered) === 0 ||
                Atomics.load(remote.state, kRemoteRefusal) !== 0) &&
            Date.now() - remote.asked > remote.again
        ) {
            endRemote(remote);
        }
        if (remote === null) {
            const state = new Int32Array(
                new SharedArrayBuffer(kRemoteWords * 4 + kRemoteTextBytes)
            );
            const holds = newHolds();
            const channel = new MessageChannel();
            remote = { state, holds, port: channel.port1, asked: 0, again: kRemoteRetryMs };
            scenePage()['post'](
                {
                    'riveAudio': {
                        ...ownHeap(holds),
                        'state': state.buffer,
                        'port': channel.port2,
                    },
                },
                [channel.port2]
            );
            Atomics.wait(state, kRemoteAnswered, 0, kRemoteAskMs);
            remote.asked = Date.now();
            if (Atomics.load(state, kRemoteRefusal) !== 0) {
                remote.again = backOff();
            }
        }
        return remote;
    }

    function remoteRefusal() {
        if (Date.now() < failed.until) {
            return failed.text;
        }
        const { state } = remoteAudio();
        if (Atomics.load(state, kRemoteAnswered) === 0) {
            return 'real time audio got no answer from its page';
        }
        const length = Atomics.load(state, kRemoteRefusal);
        // A decoder takes no shared bytes.
        return length === 0
            ? null
            : new TextDecoder().decode(
                  new Uint8Array(state.buffer, kRemoteWords * 4, length).slice()
              );
    }

    function remoteOutput() {
        const request = remoteAudio();
        const { state, holds, port } = request;
        // The page's context, as far as this side reads it.
        const context = {
            get state() {
                return kRemoteStates[Atomics.load(state, kRemoteState)];
            },
            get sampleRate() {
                return Atomics.load(state, kRemoteRate);
            },
        };
        const queue = audioQueue();
        const output = audioOutputOf(context, queue);
        let watch = null;
        let ready = false;
        // Its thread is surely gone once its context closed, which one made
        // for the file does a moment after its end: looked for a few times.
        let looks = 4;
        const freeLane = () => {
            if (context.state === 'closed') {
                releaseLane(holds);
            } else if (looks-- > 0) {
                setTimeout(freeLane, kEndedMs);
            }
        };
        // The next start asks the page for a new one, and an engine's ring
        // after seek.
        const end = (text, seek = 0) => {
            watch.stop();
            endRemote(request);
            freeLane();
            // One that never got ready is as good as refused.
            if (!ready) {
                failed = { text, until: Date.now() + backOff() };
            }
            failOwners(text);
            dropOutput(output, text, false);
            seekRingOutput(seek);
        };
        // The page rules on a stall kEndedMs after the end: a file that stuck
        // its thread gets no other output, so its ring asks after that.
        watch = watchBlocks(
            context,
            holds,
            Infinity,
            kBrowserStallChecks,
            (text) => end(text, 2 * kEndedMs),
            end
        );
        port.onmessage = (event) => {
            const kind = event.data['kind'];
            if (kind === 'ready') {
                ready = true;
                refusedWait = kRemoteSeekMs;
                watch.ready();
                queue.open((message) => port.postMessage(message));
            } else if (kind === 'unavailable') {
                end(event.data['text']);
            } else {
                audioEvent(event.data);
            }
        };
        if (audio.ring !== null) {
            postRing(output);
        }
        return output;
    }

    // Tells output of the ring, or that its engine ended. step is the ring's
    // frames to each of the output's, whose rate may not be the engine's.
    function postRing(output) {
        const ring = audio.ring;
        if (ring === null) {
            output.post({ 'kind': 'ring', 'at': 0 });
            return;
        }
        const step = ring['rate'] / output.context.sampleRate;
        const words = ringWords();
        // What an engine or output before this one left unplayed is dropped.
        Atomics.store(words, kPageRingRead, Atomics.load(words, kPageRingWritten));
        // More for an output that takes more; its mixer raises it to a block.
        setRingAhead(words, Math.ceil(kRingAheadFrames * Math.max(1, step)));
        output.post({ ...ring, 'step': step });
    }

    const ringWords = () =>
        new Int32Array(audio.memory.buffer, audio.ring['at'], kPageRingAhead + 1);

    function setRingAhead(words, frames) {
        Atomics.store(words, kPageRingAhead, frames);
        Atomics.notify(words, kPageRingRead);
    }

    // An engine has no start to ask again with, so its ring asks after wait.
    // Until its page gives it an output it plays on to nowhere, as a device.
    let seeking = 0;
    function seekRingOutput(wait) {
        clearTimeout(seeking);
        if (audio.output === null && audio.ring !== null) {
            setRingAhead(ringWords(), 0);
            seeking = setTimeout(startRingOutput, wait);
        }
    }

    function startRingOutput() {
        if (audio.output !== null || audio.ring === null) {
            return;
        }
        if (audioRefusal() === null) {
            audioOutput();
        } else {
            seekRingOutput(kRingSeekMs);
        }
    }

    // What tells each output for a Worker's file on a context that it is lost.
    const childOutputs = new WeakMap();
    // Files that stuck a context of their own, which get no other.
    const stuckChildren = new Set();

    function failChildOutputs(context, text) {
        for (const unavailable of childOutputs.get(context) ?? []) {
            unavailable(text);
        }
    }

    // A file stuck context's audio thread: every output on it ends, and it is
    // refused from then on.
    function stallContext(context, text) {
        browserHolds(context).stalled = true;
        failChildOutputs(context, text);
        if (audio.output?.context === context) {
            audio.output.stalled?.(text);
        }
    }

    // kEndedMs after a Worker's node was told to end: a thread that marked it
    // or never ran is not stuck, and one that runs without marking it is.
    function settleEnded(context, own, holds, child) {
        const idle =
            Atomics.load(holds, kHoldBlocks) === 0 && Atomics.load(holds, kHoldStarting) === 0;
        if (Atomics.load(holds, kHoldEnded) !== 0 || idle) {
            if (own) {
                context.close();
            }
        } else if (context.state === 'running') {
            if (own) {
                stuckChildren.add(child);
            } else {
                stallContext(context, kThreadStalled);
            }
        }
    }

    // Plays the file in Worker child as its instance asked in request, on the
    // host's context or one made for it. Returns what ends the node.
    function audioForChild(request, child) {
        const state = new Int32Array(request['state']);
        const holds = new Int32Array(request['counter']);
        const port = request['port'];
        const answer = (refusal) => {
            if (refusal !== null) {
                const text = new TextEncoder().encode(refusal).subarray(0, kRemoteTextBytes);
                new Uint8Array(state.buffer, kRemoteWords * 4).set(text);
                Atomics.store(state, kRemoteRefusal, text.length);
            }
            Atomics.store(state, kRemoteAnswered, 1);
            Atomics.notify(state, kRemoteAnswered);
        };
        const given = runner['audioContext'];
        let context = null;
        try {
            const refusal = stuckChildren.has(child)
                ? 'real time audio is off for a file that stalled its audio thread'
                : outputRefusal();
            if (refusal !== null) {
                answer(refusal);
                return () => {};
            }
            context = given ?? ownContext();
        } catch (error) {
            answer(noWorklet(error));
            return () => {};
        }
        const tell = () =>
            Atomics.store(state, kRemoteState, kRemoteStates.indexOf(context.state));
        Atomics.store(state, kRemoteRate, context.sampleRate);
        tell();
        context.addEventListener('statechange', tell);
        answer(null);
        const unavailable = (text) => port.postMessage({ 'kind': 'unavailable', 'text': text });
        let outputs = childOutputs.get(context);
        if (outputs === undefined) {
            outputs = new Set();
            childOutputs.set(context, outputs);
        }
        outputs.add(unavailable);
        let node = null;
        let ended = false;
        const end = () => {
            if (ended) {
                return;
            }
            ended = true;
            // Before its Worker ends, which may leave a lock its thread waits on.
            Atomics.store(holds, kHoldEnding, 1);
            outputs.delete(unavailable);
            tell();
            // One made for the file tells it of its close, which frees a lane.
            if (given !== undefined) {
                context.removeEventListener('statechange', tell);
            }
            port.close();
            if (node !== null) {
                endNode(node);
                node = null;
            }
            // Its arguments alone, so the Worker's heap is not kept meanwhile.
            setTimeout(settleEnded, kEndedMs, context, given === undefined, holds, child);
        };
        port.onmessage = (event) => {
            if (event.data['kind'] === 'end') {
                end();
            } else {
                node?.port.postMessage(event.data);
            }
        };
        context.audioWorklet
            .addModule(workletUrl())
            .then(() => {
                if (ended) {
                    return;
                }
                node = new AudioWorkletNode(
                    context,
                    kProcessorNode,
                    workletOptions(request, `${kHeapKey}:${child}`)
                );
                node.port.onmessage = (event) => port.postMessage(event.data);
                node.connect(context.destination);
                port.postMessage({ 'kind': 'ready' });
            })
            .catch((error) => {
                if (!ended) {
                    unavailable(noWorklet(error));
                }
            });
        return end;
    }

    // NRDP's worklet has no addModule: init binds a thread of ours to the
    // context, which runs the bundled script and adds the processor.
    function nrdpOutput() {
        const url = runner['audioWorkletUrl'];
        let context = runner['audioContext'];
        if (context === undefined) {
            // A context made before the output opens never renders.
            nrdp()['audio']['output']['open']();
            context = new AudioContext();
        }
        context['forceStart']?.();
        const queue = audioQueue();
        const output = audioOutputOf(context, queue);
        const holds = newHolds();
        let thread = null;
        let ready = false;
        let ended = false;
        // A processor stuck in a block freezes every context; ending the
        // thread lets sample playback resume.
        const end = (text) => {
            if (ended) {
                return;
            }
            ended = true;
            watch.stop();
            thread?.['terminate']();
            if (ready) {
                // Waits here, where librive cannot meanwhile spin on a lock
                // the ended thread left held.
                for (const until = monotonicNow() + kEndedThreadMs; monotonicNow() < until; ) {}
                releaseLane(holds);
                failOwners(text);
            }
            dropOutput(output, text);
        };
        const watch = watchBlocks(context, holds, kReadyChecks, kStallChecks, end);
        // A throw in a callback NRDP runs would escape the fetch's catch.
        const guard =
            (fn) =>
            (...args) => {
                try {
                    fn(...args);
                } catch (error) {
                    end(noWorklet(error));
                }
            };
        const onReady = guard(() => {
            const node = new AudioWorkletNode(
                context,
                kProcessorNode,
                workletOptions(ownHeap(holds), kHeapKey)
            );
            node.connect(context.destination);
            ready = true;
            watch.ready();
            queue.open((message) => thread['send'](message));
        });
        fetch(url)
            .then((response) => {
                if (!response.ok) {
                    throw new Error(url + ' answered HTTP ' + response.status);
                }
                return response.text();
            })
            .then((source) => {
                if (ended) {
                    return;
                }
                const worklet = context.audioWorklet;
                worklet['active'] = true;
                worklet['init'](
                    guard(() => {
                        if (ended) {
                            return;
                        }
                        thread = nrdp()['thread']['start']({
                            'url': url,
                            'source': source,
                            'audio': context,
                        });
                        thread.addEventListener('raw-message', (message) =>
                            message['kind'] === 'ready' ? onReady() : audioEvent(message)
                        );
                    })
                );
            })
            .catch((error) => end(noWorklet(error)));
        return output;
    }

    function audioOutput() {
        // A host's context handed over after the early build replaces it.
        if (audio.output?.begin && runner['audioContext'] !== undefined) {
            audio.output.context.close();
            audio.output = null;
        }
        audio.output ??=
            scenePage() !== undefined
                ? remoteOutput()
                : onNrdp()
                  ? nrdpOutput()
                  : browserOutput();
        return audio.output;
    }

    // The constructor blocks the page, so build it as the file loads. Touch
    // devices wait for a start, leaving a tablet's audio session alone until a
    // sound plays; so do browsers that would refuse it and warn.
    function buildAudioEarly(module) {
        try {
            if (
                audio.output === null &&
                runner['audioEarly'] !== false &&
                runner['audioContext'] === undefined &&
                !onNrdp() &&
                kLaneSections.some(
                    ([name, kind]) =>
                        kind === 'processor' &&
                        WebAssembly.Module.customSections(module, name).length > 0
                ) &&
                globalThis.matchMedia?.('(hover: hover) and (pointer: fine)').matches === true &&
                globalThis.navigator?.['maxTouchPoints'] === 0 &&
                globalThis.navigator?.['getAutoplayPolicy']?.('audiocontext') !== 'disallowed' &&
                audioRefusal() === null
            ) {
                audio.output = browserOutput(true);
            }
        } catch {
            // That must not fail the file's scripts; the first start tries again.
        }
    }

    // Forgets the oldest modules no processor runs, past the cache's size.
    function forgetModules(output) {
        const running = new Set([...audio.owners.values()].map((o) => o.moduleId));
        for (const moduleId of output.sent) {
            if (output.sent.size <= kLaneModuleCache) {
                return;
            }
            if (!running.has(moduleId)) {
                output.sent.delete(moduleId);
                output.post({ 'kind': 'forget', 'moduleId': moduleId });
            }
        }
    }

    // Bytes rather than the compiled module: a browser's worklet may sit in
    // another agent cluster, where a module cannot cross.
    function postStart(output, owned, withBytes) {
        const compiled = owned.compiled;
        output.sent.add(owned.moduleId);
        output.post({
            ...owned.start,
            'bytes': withBytes ? compiled.bytes : null,
        });
    }

    // owner names the processor to librive when the worklet answers.
    function audioStart(owner, moduleId, bytes, entry, input, format, hardBlocks, sharedOwner) {
        const compiled = laneModule(moduleId, bytes, 'processor');
        if (compiled.error !== null) {
            return { ok: false, error: compiled.error };
        }
        const output = audioOutput();
        output.begin?.();
        output.begin = null;
        const id = audio.next++;
        const owned = {
            owner,
            moduleId,
            compiled,
            start: {
                'kind': 'start',
                'id': id,
                'moduleId': moduleId,
                'entry': entry,
                'input': input,
                'format': {
                    'sampleRate': format.sampleRate,
                    'maxFrames': format.maxFrames,
                    'channels': format.channels,
                },
                'hardBlocks': hardBlocks,
                'sharedOwner': sharedOwner,
            },
        };
        audio.owners.set(id, owned);
        postStart(output, owned, !output.sent.has(moduleId));
        forgetModules(output);
        return { ok: true, id };
    }

    function audioStop(id) {
        audio.owners.delete(id);
        if (audio.output !== null) {
            audio.output.post({ 'kind': 'stop', 'id': id });
            forgetModules(audio.output);
        }
    }

    // The LaneState a processor reached, or a console line.
    const kProcessorEvents = {
        'running': kLaneStates['running'],
        'failed': kLaneStates['failed'],
        'log': kProcessorEventLog,
    };

    function audioEvent(event) {
        const owned = audio.owners.get(event['id']);
        if (owned === undefined) {
            return;
        }
        if (event['kind'] === 'resend') {
            if (audio.output !== null) {
                postStart(audio.output, owned, true);
            }
            return;
        }
        host.processorEvent(owned.owner, kProcessorEvents[event['kind']], event['text'] ?? '');
    }

    function processorEnd(processor) {
        processors.delete(processor);
    }

    const runner = {
        attach(primitives) {
            if (host !== null) {
                return;
            }
            host = primitives;
            // Zero where the engine has no timeOrigin.
            const offset = performance.timeOrigin - host.pageOrigin || 0;
            laneNow = () => performance.now() + offset;
            // What the page registered before librive reached it, for its
            // pool threads.
            ffiSyncStore();
        },

        // workers: the page's idle pool threads; workerOf: a team thread's
        // worker; every: all its pool threads, idle or running; onNew: calls
        // its argument with each pool thread made from now on.
        attachThreads(workers, workerOf, every, onNew) {
            threads = workers;
            teamWorkerOf = workerOf;
            if (typeof every === 'function') {
                allThreads = every;
            }
            if (typeof onNew === 'function' && !ffiWatchingNewThreads) {
                ffiWatchingNewThreads = true;
                onNew((worker) => ffiWatchWorker(worker));
            }
            // A pool thread's worker lanes post their async calls here.
            for (const worker of allThreads()) {
                ffiWatchWorker(worker);
            }
            ffiPreloadThreads();
        },

        // Registers a JS FFI extension, until the first script VM starts.
        // Returns false for an invalid extension, a name already taken, or
        // once registration closed, which it logs.
        registerExtension(ext) {
            if (ffiRefusal(ext) !== null) {
                return false;
            }
            const name = ext['name'];
            if (ffiRegistrationClosed) {
                console.warn(
                    "rive: runtime extension '" + name + "' was not registered: " +
                        'registration closed when the first script VM started; ' +
                        'register runtime extensions before loading a file with scripts'
                );
                return false;
            }
            if (ffiExtensions.has(name)) {
                return false;
            }
            ffiExtensions.set(name, ffiRecord(ext));
            if (host !== null) {
                ffiStorePut(kFfiStoreExtensions, ffiDescriptors());
            }
            ffiPreloadThreads();
            return true;
        },

        // Takes extension names, or { name, config } objects whose config
        // (a string, '' for none) the extension reads during calls with
        // rt.grantConfig(). Returns a set holding one reference for the
        // caller, or 0 (grants nothing) when nothing valid was named.
        createGrantSet(grants) {
            const set = new Map();
            if (grants != null) {
                for (const grant of grants) {
                    const name = typeof grant === 'string' ? grant : grant?.['name'];
                    if (typeof name !== 'string' || name.length === 0 || set.has(name)) {
                        continue;
                    }
                    const config = typeof grant === 'string' ? '' : grant?.['config'];
                    set.set(name, typeof config === 'string' ? config : '');
                }
            }
            if (set.size === 0) {
                return 0;
            }
            let id;
            do {
                id = nextFfiGrantSetId >>> 0;
                nextFfiGrantSetId = (nextFfiGrantSetId + 1) >>> 0;
            } while (id === 0 || ffiGrantSets.has(id));
            ffiGrantSets.set(id, { refCount: 1, vmRefs: 0, grants: set });
            ffiStorePut(id, { 'g': [...set] });
            return id;
        },

        retainGrantSet(id) {
            const set = ffiGrantSets.get(id >>> 0);
            if (set !== undefined && set.refCount > 0) {
                set.refCount++;
            }
        },

        // Drops a reference; the set goes with its last. VMs and lanes that
        // started keep their snapshot.
        releaseGrantSet(id) {
            ffiReleaseGrantRef(id, 'refCount');
        },

        // Deprecated: releaseGrantSet.
        destroyGrantSet(id) {
            runner.releaseGrantSet(id);
        },

        // For librive's own snapshot: a grant set's names and configs.
        ffiGrantList(id) {
            return [...ffiSnapshotGrants(id, false).grantConfigs];
        },

        // Copies the calling module's bytes into librive for a C++
        // extension, or only checks the range when dst is 0.
        ffiNativeRead(appAddr, dst, size, staged) {
            const bytes = ffiNativeRange(appAddr, size);
            if (bytes === null) {
                return 0;
            }
            if (dst !== 0 && size > 0) {
                host.heapU8().set(bytes, dst >>> 0);
                if (counters.on) counters.bytesRead += size;
            }
            if (staged) {
                nativeStaged++;
            }
            return 1;
        },

        ffiNativeWrite(appAddr, src, size) {
            const bytes = ffiNativeRange(appAddr, size);
            if (bytes === null) {
                return 0;
            }
            if (src !== 0 && size > 0) {
                src >>>= 0;
                bytes.set(host.heapU8().subarray(src, src + size));
                if (counters.on) counters.bytesWritten += size;
            }
            return 1;
        },

        // A call's first trap, which its import throws once it returns.
        ffiNativeTrap(text) {
            if (nativeCall !== null) {
                nativeCall.trap ??= text;
            }
        },

        // The script stopped waiting: the call's signal aborts and its
        // result, if it comes, is dropped. Its pin stays until it settles or
        // the VM goes, as the extension may still be using the object.
        ffiCancelWait(vm, token) {
            const entry = vms.get(vm);
            if (!entry) {
                return;
            }
            token >>>= 0;
            const wait = entry.ffi.activeWaits.get(token);
            if (wait !== undefined) {
                entry.ffi.activeWaits.delete(token);
                wait.abort();
            }
            entry.ffi.settledResults.delete(token);
        },

        ffiFinishWake(vm, token) {
            const entry = vms.get(vm);
            if (!entry) {
                return;
            }
            token >>>= 0;
            entry.ffi.settledResults.delete(token);
            entry.ffi.activeWaits.delete(token);
        },

        // The VM holds its grant set, so the lanes it starts find it however
        // long the file keeps its own.
        register(vm, bytes, ffiGrants = 0) {
            const copy = bytes.slice();
            ffiGrants >>>= 0;
            const set = ffiGrantSets.get(ffiGrants);
            if (set !== undefined && set.refCount > 0) {
                set.vmRefs++;
            } else {
                ffiGrants = 0;
            }
            vms.set(vm, {
                ctx: { vm, raised: null, hostFault: false, counters },
                bytes: copy,
                instance: null,
                memory: null,
                parallelMemory: null,
                parallelSize: null,
                parallel: null,
                preparing: null,
                error: missingSimd(copy),
                names: new Map(),
                ffi: ffiCreateState(ffiGrants, 'vm'),
            });
        },

        release(vm) {
            const entry = vms.get(vm);
            if (entry) {
                // A module still instantiating may call imports afterwards.
                entry.ctx.vm = 0;
                vms.delete(vm);
                // Calls that never settle hold their pins no longer than
                // the VM: their signals abort and the pins go now.
                const waits = [...entry.ffi.activeWaits.values()];
                entry.ffi.activeWaits.clear();
                for (const wait of waits) {
                    wait.abort();
                    wait.unpin();
                }
                entry.ffi.settledResults.clear();
                entry.ffi.lastResult = null;
                entry.ffi.resources.teardown();
                ffiReleaseGrantRef(entry.ffi.grants, 'vmRefs');
                if (entry.parallel !== null) {
                    parallel.release(entry.parallel);
                }
            }
        },

        // The team a parallel call runs on, for tests to report.
        parallelState() {
            return parallel.state();
        },

        // Also waits, briefly, for idle pool threads to load extensions, so
        // their first lanes link them.
        prepare() {
            const pending = [];
            for (const entry of vms.values()) {
                if (entry.instance === null && entry.error === null) {
                    entry.preparing ??= prepareEntry(entry);
                    pending.push(entry.preparing);
                }
            }
            return Promise.all([Promise.all(pending), ffiPreloadsSettled()]).then(
                ([prepared]) => prepared
            );
        },

        // Returns null when the VM has an instance, else the error.
        start(vm) {
            const entry = vms.get(vm);
            if (!entry) {
                return 'script module was never registered';
            }
            if (entry.instance === null && entry.error === null) {
                if (entry.preparing !== null) {
                    return 'script module is still being prepared';
                }
                try {
                    const lifted = liftStart(withMemory(entry));
                    const module = new WebAssembly.Module(lifted);
                    announceExports(entry, module);
                    prepareLanes(module, true);
                    buildAudioEarly(module);
                    adopt(
                        entry,
                        new WebAssembly.Instance(module, importsFor(entry, module))
                    );
                    // Members start in the background; calls before they
                    // do get fewer parts.
                    adoptMembers(entry, memberBytes(entry, lifted));
                } catch (error) {
                    entry.error = errorText(error);
                }
            }
            return entry.error;
        },

        preparing(vm) {
            const entry = vms.get(vm);
            return entry?.instance === null &&
                entry.error === null &&
                entry.preparing !== null
                ? 1
                : 0;
        },

        hasExport(vm, namePtr) {
            const entry = vms.get(vm);
            return typeof entry?.instance?.exports[host.utf8(namePtr)] ===
                'function'
                ? 1
                : 0;
        },

        // Args arrive as doubles: a u32 is exact in one and the engine
        // converts each to the export's own parameter type.
        call(vm, namePtr, argc, argv, resultPtr, trapBuffer, trapCapacity) {
            const entry = vms.get(vm);
            if (!entry || entry.instance === null) {
                return kMissing;
            }
            if (entry.ffi.inCallDepth > 0) {
                host.writeUtf8(
                    'cannot re-enter script module during an FFI call',
                    trapBuffer,
                    trapCapacity
                );
                return kTrapped;
            }
            // Export names reach librive's call seam as string literals, so
            // the pointer identifies the name.
            let fn = entry.names.get(namePtr);
            if (fn === undefined) {
                fn = entry.instance.exports[host.utf8(namePtr)] ?? null;
                entry.names.set(namePtr, fn);
            }
            if (typeof fn !== 'function') {
                return kMissing;
            }
            const callState = entry.callState;
            const saved = entry.callSaved;
            const base = saved.length;
            for (let i = 0; i < callState.length; i++) {
                saved.push(callState[i].value);
            }
            try {
                const result = callExport(fn, host.heapF64(), argv >> 3, argc);
                host.heapF64()[resultPtr >> 3] =
                    typeof result === 'number' ? result : 0;
                return kOk;
            } catch (error) {
                entry.ctx.raised = null;
                host.writeUtf8(
                    errorText(error),
                    trapBuffer,
                    trapCapacity
                );
                return entry.ctx.hostFault ? kHostFault : kTrapped;
            } finally {
                for (let i = 0; i < callState.length; i++) {
                    callState[i].value = saved[base + i];
                }
                saved.length = base;
            }
        },

        raise(vm, messagePtr) {
            const entry = vms.get(vm);
            if (entry) {
                entry.ctx.raised = host.utf8(messagePtr);
            }
        },

        read(vm, appAddr, dst, size) {
            const memory = vms.get(vm)?.memory;
            if (!memory || appAddr + size > memory.buffer.byteLength) {
                return 0;
            }
            host.heapU8().set(new Uint8Array(memory.buffer, appAddr, size), dst);
            if (counters.on) counters.bytesRead += size;
            return 1;
        },

        write(vm, appAddr, src, size) {
            const memory = vms.get(vm)?.memory;
            if (!memory || appAddr + size > memory.buffer.byteLength) {
                return 0;
            }
            new Uint8Array(memory.buffer, appAddr, size).set(
                host.heapU8().subarray(src, src + size)
            );
            if (counters.on) counters.bytesWritten += size;
            return 1;
        },

        // Length of the zero terminated string at appAddr, or -1.
        stringLength(vm, appAddr) {
            const memory = vms.get(vm)?.memory;
            if (!memory || appAddr >= memory.buffer.byteLength) {
                return -1;
            }
            const end = new Uint8Array(memory.buffer).indexOf(0, appAddr);
            return end < 0 ? -1 : end - appAddr;
        },

        pages(vm) {
            const memory = vms.get(vm)?.memory;
            // Not >>> 16, which reads a full 4 GiB memory as none.
            return memory ? memory.buffer.byteLength / 65536 : 0;
        },

        // File::frameBoundary for every live VM, for hosts that keep no list
        // of their files. Returns the warnings they raised.
        frameBoundary() {
            const warnings = [];
            for (const [vm, entry] of vms.entries()) {
                if (entry.ffi.inCallDepth > 0) {
                    continue;
                }
                const text = host.exports['_rive_web_vm_frame_boundary'](vm);
                if (text !== 0) {
                    warnings.push(host.utf8(text));
                }
            }
            return warnings;
        },

        // Starts or stops tallying the bridge traffic, from zero.
        countHostCalls(on) {
            counters.on = !!on;
            counters.hostCalls = 0;
            counters.bytesStaged = 0;
            counters.bytesCopiedOut = 0;
            counters.bytesRead = 0;
            counters.bytesWritten = 0;
        },

        // Calls into librive, bytes staged into its heap and copied back, and
        // bytes librive read and wrote through its memory seam.
        hostCallCounts() {
            return {
                'hostCalls': counters.hostCalls,
                'bytesStaged': counters.bytesStaged,
                'bytesCopiedOut': counters.bytesCopiedOut,
                'bytesRead': counters.bytesRead,
                'bytesWritten': counters.bytesWritten,
            };
        },
    };
    runner['runJob'] = runJob;
    runner['workerStart'] = workerStart;
    runner['workerWake'] = workerWake;
    runner['workerCollect'] = workerCollect;
    runner['workerEnd'] = workerEnd;
    runner['processorStart'] = processorStart;
    runner['processorRender'] = processorRender;
    runner['processorEnd'] = processorEnd;
    runner['audioRefusal'] = audioRefusal;
    // Safari starts a context only inside a gesture, so a read there begins it.
    runner['audioSampleRate'] = () => {
        const output = audioOutput();
        const begin = () => {
            output.begin?.();
            output.begin = null;
        };
        if (globalThis.navigator?.['userActivation']?.['isActive'] === true) {
            begin();
        } else if (output.begin) {
            // A click before the start begins it, as it resumed the context before.
            waitForGesture(output.context, () =>
            output.begin ? begin() : output.context.resume()
        );
        }
        return output.context.sampleRate;
    };
    runner['audioStart'] = audioStart;
    runner['audioStop'] = audioStop;
    runner['audioForChild'] = audioForChild;
    // For the audio engine of a file in a Worker of its own: the rate of its
    // page's output, -1 where there is none, 0 where this is no such Worker.
    runner['audioEngineRate'] = (memory) => {
        if (scenePage() === undefined) {
            return 0;
        }
        audio.memory = memory;
        return audioRefusal() === null ? audioOutput().context.sampleRate : -1;
    };
    // The ring in this instance's heap that engine renders into at rate, or
    // at 0 once it ended. An output made later is told of it as it is made.
    runner['audioEngineRing'] = (at, frames, rate) => {
        audio.ring =
            at === 0 ? null : { 'kind': 'ring', 'at': at >>> 0, 'frames': frames, 'rate': rate };
        if (audio.output !== null) {
            postRing(audio.output);
        }
        seekRingOutput(0);
    };
    // For hosts and tests: where the real time output stands.
    runner['audioState'] = () => ({
        'context': audio.output?.context.state ?? 'none',
        'processors': audio.owners.size,
    });
    // The entries hosts call from outside this script.
    runner['prepare'] = runner.prepare;
    runner['frameBoundary'] = runner.frameBoundary;
    runner['countHostCalls'] = runner.countHostCalls;
    runner['hostCallCounts'] = runner.hostCallCounts;
    runner['registerExtension'] = runner.registerExtension;
    runner['registerRuntimeExtension'] = runner.registerExtension;
    runner['createGrantSet'] = runner.createGrantSet;
    runner['retainGrantSet'] = runner.retainGrantSet;
    runner['releaseGrantSet'] = runner.releaseGrantSet;
    runner['destroyGrantSet'] = runner.destroyGrantSet;
    runner['ffiGrantList'] = runner.ffiGrantList;
    runner['ffiNativeRead'] = runner.ffiNativeRead;
    runner['ffiNativeWrite'] = runner.ffiNativeWrite;
    runner['ffiNativeTrap'] = runner.ffiNativeTrap;
    runner['ffiCancelWait'] = runner.ffiCancelWait;
    runner['ffiFinishWake'] = runner.ffiFinishWake;
    Module['riveScripting'] = runner;
    return runner;
}
