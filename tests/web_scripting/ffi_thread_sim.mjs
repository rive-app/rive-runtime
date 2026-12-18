// A page's runner and one of its pool threads' runners, without librive or
// threads: what librive's FFI store and worker call bridge do between them
// (browser_scripting_vm.cpp), and the messages the two threads exchange,
// cloned as postMessage clones them and delivered on later tasks.
//
// The thread's runner is installRiveScripting(threadModule); bridge(host)
// gives the librive exports for the host either runner attaches to.
// onWorkerSettle(lane, token, status, bytes) is what librive does as the
// page settles a worker's call: wake the worker.
export function simulateThread({ importModule, onWorkerSettle }) {
    const store = new Map();
    // A worker's calls running on the page: call id -> { lane, token }.
    const calls = new Map();
    // What the page settled each call with, until the worker takes it.
    const held = new Map();
    const dropped = [];
    let nextCall = 1;

    const bridge = (host) => ({
        '_rive_web_ffi_store_put': (key, ptr) => {
            store.set(key >>> 0, host.utf8(ptr));
        },
        '_rive_web_ffi_store_drop': (key) => {
            store.delete(key >>> 0);
        },
        '_rive_web_ffi_store_get': (key) => {
            const text = store.get(key >>> 0);
            if (text === undefined) {
                return 0;
            }
            const capacity = text.length * 3 + 1;
            const ptr = host.malloc(capacity);
            host.writeUtf8(text, ptr, capacity);
            return ptr;
        },
        '_rive_web_ffi_worker_call_begin': (lane, token) => {
            const id = nextCall++;
            calls.set(id, { lane, token });
            return id;
        },
        '_rive_web_ffi_worker_call_settle': (callId, status, ptr, size) => {
            const call = calls.get(callId >>> 0);
            if (call === undefined) {
                return;
            }
            calls.delete(callId >>> 0);
            const bytes = host.heapU8().slice(ptr, ptr + size);
            held.set(call.lane + ':' + call.token, bytes);
            onWorkerSettle(call.lane, call.token, status, bytes);
        },
        '_rive_web_ffi_worker_call_drop': (callId) => {
            calls.delete(callId >>> 0);
            dropped.push(callId >>> 0);
        },
        '_rive_web_ffi_worker_call_live': (callId) => (calls.has(callId >>> 0) ? 1 : 0),
        '_rive_web_ffi_worker_take': (lane, token, out, cap) => {
            const key = lane + ':' + token;
            const bytes = held.get(key);
            if (bytes === undefined) {
                return 0;
            }
            if (out === 0 || bytes.byteLength > cap) {
                return bytes.byteLength;
            }
            host.heapU8().set(bytes, out);
            held.delete(key);
            return bytes.byteLength;
        },
    });

    let threadListener = null;
    const pageListeners = [];
    const posted = [];
    // The page's handle on the thread.
    const worker = {
        addEventListener: (type, listener) => {
            if (type === 'message') {
                pageListeners.push(listener);
            }
        },
        postMessage: (message) => {
            const data = structuredClone(message);
            setTimeout(() => threadListener?.(data), 0);
        },
    };
    const threadModule = {
        'riveScriptingThread': {
            'post': (message) => {
                // Throws, as postMessage does, for what it cannot clone.
                const data = structuredClone(message);
                posted.push(data);
                setTimeout(() => {
                    for (const listener of pageListeners) {
                        listener({ data });
                    }
                }, 0);
            },
            'listen': (listener) => {
                threadListener = listener;
            },
        },
        'riveScriptingImport': importModule,
    };
    return { worker, threadModule, bridge, store, calls, held, dropped, posted };
}

// Resolves once ready() holds, letting timers run between checks.
export async function until(ready, what, tries = 200) {
    for (let i = 0; i < tries; i++) {
        if (ready()) {
            return;
        }
        await new Promise((resolve) => setTimeout(resolve, 0));
    }
    throw new Error('timed out waiting for ' + what);
}
