// Hand written. Builds that run a decoded file in a Worker of its own link
// this with --extern-post-js, beside rive_scene_pre.js, and with
// --extern-pre-js a file of their own that defines riveSceneFactory, which
// returns their module's factory. When this script is loaded as such a
// Worker, it makes the Worker's own instance of the module from what the
// page posts it first, and steps the file there each time the page posts
// again, until the page ends it. Between steps the Worker is in its event
// loop, where the threads its file asks for start. Anywhere else this does
// nothing.
(() => {
  // An older node has no such lookup, and no lanes: importing still works.
  const node = globalThis.process?.versions?.node
    ? process.getBuiltinModule?.("worker_threads")
    : null;
  // A page can be given the name too, so only a Worker counts.
  const hosts = node
    ? node.workerData === "rive-scene-child"
    : typeof WorkerGlobalScope !== "undefined" &&
      self.name === "rive-scene-child";
  if (!hosts) {
    return;
  }
  // What the page posted first, and the instance made from it.
  let started = null;
  let instance = null;
  const finish = (code) => {
    // What tells the page it is gone, where nothing else would: the ring's
    // closed word, then a wake for whoever waits on what it wrote.
    const words = new Int32Array(started["toHost"], 0, 3);
    Atomics.store(words, 2, 1);
    Atomics.notify(words, 1);
    node ? process.exit(code) : self.close();
  };
  const step = () => {
    let code = 1;
    try {
      code = instance["_rive_scene_child_step"]();
    } finally {
      if (code >= 0) {
        finish(code);
      }
    }
  };
  const hear = (message) => {
    if (started !== null) {
      // The page wrote more. Before the instance is made there is nothing
      // to do: its first step reads all of it.
      if (instance !== null) {
        step();
      }
      return;
    }
    started = message;
    riveSceneFactory()({
      "riveSceneStarted": started,
      // The file's own threads start as it asks for them, between steps. One
      // is its audio engine's, which must run from when it is made.
      "rivePoolThreads": 3,
      // How its instance asks its page for what a Worker lacks.
      "riveScenePage": {
        "post": (message, transfer) =>
          node
            ? node.parentPort.postMessage(message, transfer)
            : self.postMessage(message, transfer),
      },
      // What the page starts its threads from, where its script has no URL.
      ...(started["script"] ? { "mainScriptUrlOrBlob": started["script"] } : {}),
      // The page compiled it already.
      "instantiateWasm": (imports, done) =>
        done(
          new WebAssembly.Instance(started["wasmModule"], imports),
          started["wasmModule"]
        ),
    }).then(
      (made) => {
        instance = made;
        step();
      },
      () => finish(1)
    );
  };
  if (node) {
    node.parentPort.on("message", hear);
  } else {
    self.onmessage = (event) => hear(event.data);
  }
})();
