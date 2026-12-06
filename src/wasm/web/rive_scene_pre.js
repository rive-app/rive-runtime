// Hand written. Builds that run a decoded file in a Worker of its own link
// this with --pre-js and rive_scene_extern.js with --extern-post-js. The
// Worker has its own instance of this module, so ending it takes everything
// the file held. What the two say crosses two shared rings, since a page's
// thread cannot wait for a message but can read a ring.
Module["riveScene"] = (() => {
  // A ring is three words, [read, written, closed], then its bytes. The
  // counts only grow, modulo 2^32, and the bytes are a power of two.
  const READ = 0;
  const WRITTEN = 1;
  const CLOSED = 2;
  const HEADER = 12;
  // Megabytes, so a fetched body or a frame crosses in a few writes.
  const RING_BYTES = 1 << 22;
  // A waiter looks again this often, in milliseconds: an end that closes
  // between its look and its sleep wakes nobody.
  const LOOK_AGAIN = 100;

  const ringOver = (buffer) => ({
    words: new Int32Array(buffer, 0, 3),
    bytes: new Uint8Array(buffer, HEADER),
  });
  const heap = (ptr, size) => new Uint8Array(wasmMemory.buffer, ptr, size);
  const held = (ring) =>
    (Atomics.load(ring.words, WRITTEN) - Atomics.load(ring.words, READ)) >>> 0;

  function close(ring) {
    Atomics.store(ring.words, CLOSED, 1);
    Atomics.notify(ring.words, WRITTEN);
    Atomics.notify(ring.words, READ);
  }

  // A page's thread may not sleep, so there it spins.
  let sleeps = true;
  function waitWhile(ring, word, value, ms) {
    if (sleeps) {
      try {
        Atomics.wait(ring.words, word, value, ms);
        return;
      } catch {
        sleeps = false;
      }
    }
    const until = performance.now() + ms;
    while (
      Atomics.load(ring.words, word) === value &&
      !Atomics.load(ring.words, CLOSED) &&
      performance.now() < until
    ) {}
  }

  // Moves count bytes between the ring, from the count at, and the module's
  // memory.
  function copy(ring, at, ptr, count, intoRing) {
    const { bytes } = ring;
    const start = at & (bytes.length - 1);
    const first = Math.min(count, bytes.length - start);
    const mine = heap(ptr, count);
    if (intoRing) {
      bytes.set(mine.subarray(0, first), start);
      bytes.set(mine.subarray(first), 0);
    } else {
      mine.set(bytes.subarray(start, start + first), 0);
      mine.set(bytes.subarray(0, count - first), first);
    }
  }

  // What fits: how many bytes, -1 once the ring is closed.
  function writeSome(ring, ptr, size) {
    if (Atomics.load(ring.words, CLOSED)) {
      return -1;
    }
    const count = Math.min(size, ring.bytes.length - held(ring));
    if (count > 0) {
      const written = Atomics.load(ring.words, WRITTEN);
      copy(ring, written, ptr, count, true);
      Atomics.store(ring.words, WRITTEN, (written + count) | 0);
      Atomics.notify(ring.words, WRITTEN);
    }
    return count;
  }

  // What is there: how many bytes, 0 once the ring is closed and empty, -1
  // for none yet.
  function readSome(ring, ptr, room) {
    // Looked at first: its writer closes it after its last bytes.
    const closed = Atomics.load(ring.words, CLOSED);
    const there = held(ring);
    if (there > ring.bytes.length) {
      // More than it holds is no count its writer made.
      close(ring);
      return 0;
    }
    const count = Math.min(room, there);
    if (count === 0) {
      return closed ? 0 : -1;
    }
    const at = Atomics.load(ring.words, READ);
    copy(ring, at, ptr, count, false);
    Atomics.store(ring.words, READ, (at + count) | 0);
    Atomics.notify(ring.words, READ);
    return count;
  }

  // An end has the ring it reads, the ring it writes and what it reads
  // before the ring: 0 is this instance's host, when it is a child, made
  // from what start posted its Worker.
  const children = new Map();
  let lastChild = 0;
  let host = null;
  // What crosses to the Worker's script keeps its names through a minifier.
  const asChild = (started) => {
    const pending = [started["head"], started["file"]];
    // The queue's alone, so each is let go once read.
    started["head"] = started["file"] = null;
    return {
      incoming: ringOver(started["toChild"]),
      outgoing: ringOver(started["toHost"]),
      pending,
    };
  };
  const end = (id) =>
    id === 0
      ? (host ??= asChild(Module["riveSceneStarted"]))
      : children.get(id);

  // Never waits: how many bytes, 0 once the other end is gone, -1 for none
  // yet.
  function read(id, ptr, room) {
    const { incoming, pending } = end(id);
    while (pending.length > 0 && pending[0].length === 0) {
      pending.shift();
    }
    if (pending.length > 0) {
      const count = Math.min(room, pending[0].length);
      heap(ptr, count).set(pending[0].subarray(0, count));
      pending[0] = pending[0].subarray(count);
      return count;
    }
    return readSome(incoming, ptr, room);
  }

  // With wait every byte goes, or -1 once the ring is closed.
  function write(id, ptr, size, wait) {
    const { outgoing, worker } = end(id);
    let sent = 0;
    for (;;) {
      const read = Atomics.load(outgoing.words, READ);
      const wrote = writeSome(outgoing, ptr + sent, size - sent);
      if (wrote < 0) {
        return -1;
      }
      if (wrote > 0) {
        // A child is in its event loop between steps, where only a message
        // reaches it.
        worker?.postMessage(0);
      }
      sent += wrote;
      if (sent === size || !wait) {
        return sent;
      }
      waitWhile(outgoing, READ, read, LOOK_AGAIN);
    }
  }

  function awaitReadable(id, ms) {
    const { incoming, pending } = end(id);
    const written = Atomics.load(incoming.words, WRITTEN);
    if (pending.length === 0 && held(incoming) === 0) {
      waitWhile(incoming, WRITTEN, written, ms);
    }
  }

  // One URL for a script given as its source, however many children start.
  let sourceUrl = null;

  // Starts a child that reads the bytes at head and at file first: its id, 0
  // when no Worker could be made.
  function start(headPtr, headSize, filePtr, fileSize) {
    // The module's own script, as its threads are started from: a URL, or
    // its source where a bundle has none.
    const script = Module["mainScriptUrlOrBlob"];
    let worker = null;
    // No throw may cross the module's own frames, nor leave a Worker behind.
    try {
      worker = new Worker(
        script === undefined
          ? new URL(_scriptName)
          : typeof script === "string"
            ? script
            : (sourceUrl ??= URL.createObjectURL(script)),
        {
          ...(Module["riveSceneModuleWorker"] ? { "type": "module" } : {}),
          // How a node worker is told what it hosts, then a Web Worker.
          "workerData": "rive-scene-child",
          "name": "rive-scene-child",
        }
      );
      const toChild = new SharedArrayBuffer(HEADER + RING_BYTES);
      const toHost = new SharedArrayBuffer(HEADER + RING_BYTES);
      const id = ++lastChild;
      const child = {
        worker,
        incoming: ringOver(toHost),
        outgoing: ringOver(toChild),
        pending: [],
        // What ends the audio output the page runs for it.
        endAudio: null,
      };
      const gone = () => {
        close(child.incoming);
        quiet(child);
      };
      // Besides its rings, a child asks its page for what a Worker lacks.
      const hear = (data) => {
        try {
          const audio = data?.["riveAudio"];
          // Not for one already ended: nothing would end its node.
          if (audio && children.get(id) === child) {
            // It asks again only once it dropped the output it had.
            quiet(child);
            child.endAudio = Module["riveScripting"]["audioForChild"](audio, id);
          }
        } catch {
          // Unanswered, the child goes on without it.
        }
      };
      if (worker["on"]) {
        worker["on"]("error", gone);
        worker["on"]("exit", gone);
        worker["on"]("message", hear);
      } else {
        worker.onerror = gone;
        worker.onmessage = (event) => hear(event.data);
      }
      // Copies, for the child's own instance to keep.
      const head = heap(headPtr, headSize).slice();
      const file = heap(filePtr, fileSize).slice();
      worker.postMessage(
        {
          "wasmModule": wasmModule,
          "toChild": toChild,
          "toHost": toHost,
          "head": head,
          "file": file,
          "script": script,
        },
        [head.buffer, file.buffer]
      );
      children.set(id, child);
      return id;
    } catch {
      worker?.terminate();
      return 0;
    }
  }

  // Its sound goes with it: a worklet would mix on over a heap nothing runs.
  function quiet(child) {
    child.endAudio?.();
    child.endAudio = null;
  }

  // Ends a child, whatever it is doing.
  function stop(id) {
    const child = children.get(id);
    if (child) {
      children.delete(id);
      close(child.incoming);
      close(child.outgoing);
      // A throw would cross the module's frames, and keep the Worker.
      try {
        quiet(child);
      } catch {}
      child.worker.terminate();
    }
  }

  return { start, stop, read, write, awaitReadable };
})();
