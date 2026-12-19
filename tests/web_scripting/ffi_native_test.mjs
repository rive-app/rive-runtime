// Runs the FFI conformance module against the C++ extension linked into the
// harness, stepping it so its threads and lanes run in between.
//   node ffi_native_test.mjs <harness.mjs>
import { readFileSync } from 'fs';
import { dirname, resolve } from 'path';
import { fileURLToPath, pathToFileURL } from 'url';

const conformance = resolve(dirname(fileURLToPath(import.meta.url)), '../ffi_conformance');
const read = (name) => readFileSync(resolve(conformance, name));

function uleb(value) {
    const bytes = [];
    do {
        const byte = value & 0x7f;
        value >>>= 7;
        bytes.push(value !== 0 ? byte | 0x80 : byte);
    } while (value !== 0);
    return bytes;
}

const named = (text) => [...uleb(text.length), ...Buffer.from(text)];
const section = (id, body) => [id, ...uleb(body.length), ...body];
const vector = (items) => [...uleb(items.length), ...items.flat()];
const customSection = (name, payload) => section(0, [...named(name), ...payload]);

// Imports the extension's add as declared and with an i64 for its first i32,
// exporting a call of each and the state a VM starts on.
function mistypedModule() {
    const I32 = 0x7f;
    const I64 = 0x7e;
    const field = /"(add@[0-9a-f]+)"/.exec(read('conformance_binding.as').toString())[1];
    const importOf = (type) => [...named('ffi-lane:test.conformance'), ...named(field), 0, type];
    return Uint8Array.from([
        ...[0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00],
        ...section(
            1,
            vector([
                [0x60, 2, I64, I32, 1, I32],
                [0x60, 2, I32, I32, 1, I32],
                [0x60, 0, 1, I32],
            ])
        ),
        ...section(2, vector([importOf(0), importOf(1)])),
        ...section(3, vector([[2], [2], [2]])),
        ...section(5, vector([[0x00, 1]])),
        ...section(
            7,
            vector([
                [...named('memory'), 2, 0],
                [...named('addWide'), 0, 2],
                [...named('add'), 0, 3],
                [...named('host_newstate'), 0, 4],
            ])
        ),
        ...section(
            10,
            vector([
                [8, 0x00, 0x42, 0x01, 0x41, 0x02, 0x10, 0x00, 0x0b],
                [8, 0x00, 0x41, 0x01, 0x41, 0x02, 0x10, 0x01, 0x0b],
                [4, 0x00, 0x41, 0x01, 0x0b],
            ])
        ),
    ]);
}

const createHarness = (await import(pathToFileURL(resolve(process.argv[2])))).default;
const Module = await createHarness({ print: console.log, printErr: console.error });

// The C++ extension is linked ahead of this one, which has no functions.
Module.riveScripting.registerRuntimeExtension({ name: 'test.conformance' });

const pass = (bytes) => {
    const ptr = Module._malloc(bytes.length);
    Module.HEAPU8.set(bytes, ptr);
    return [ptr, bytes.length];
};
const module = read('conformance.wasm');
const laneModule = Uint8Array.from([
    ...module,
    ...customSection('rive.jobs', read('conformance_job.wasm')),
    ...customSection('rive.workers', read('conformance_worker.wasm')),
]);
Module._harness_ffi_load(...pass(module), ...pass(laneModule), ...pass(mistypedModule()));
while (Module._harness_ffi_step()) {
    await new Promise((settle) => setTimeout(settle, 1));
}
let failures = Module._harness_ffi_failures();
// Asked to keep them all, it only counts them.
if (Module._rive_web_ffi_unstage(-1) !== 0) {
    console.log('ffi native failed: librive kept copies of script memory past their calls');
    failures++;
}
console.log(failures === 0 ? 'ffi native ok' : `ffi native failed ${failures} checks`);
process.exit(failures === 0 ? 0 : 1);
