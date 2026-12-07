// Runs a baked riv on a browser page, where script audio processors render
// in real time on the page's audio worklet (rive_audio_worklet.mjs), and
// checks the page's console for lines.
//   node browser_audio.mjs <harness out dir> <file.riv> [--browser <name>]
//                          [--no-isolation] [--runner-context]
//                          [--carried-worklet] [--record] [--playing]
//                          [--refusal] [--gaps] [--press <line>]
//                          [--settle <ms>] [--quantum <frames>]
//                          [--offline <blocks>] [--hash <blocks>]
//                          [--hard-blocks <n>] [--job-threads <n>]
//                          [--parallel-parts <n>] [--expect <line>]...
// --browser is chrome, the default, run from the binary CHROME names or else
// the macOS install, or firefox or webkit, run through playwright-core: npm
// ci here, then npx playwright-core install firefox webkit. --no-isolation
// serves the page without cross origin isolation, which a build with
// threads refuses at once. --runner-context hands the runner no
// AudioContext, so it makes its own, and firefox and webkit click only once
// the page logs a warning. --carried-worklet names no worklet and serves none
// of its files, so the runner starts the one the build carries. --offline renders that many blocks through each
// processor on the page, as run.mjs's --audio does, and --hash logs a hash of
// the first that many blocks the worklet renders, as harness_audio does.
// --hard-blocks sets the audio hard limit, --job-threads the job pool's
// threads and --parallel-parts a parallel call's parts, as run.mjs's do.
// --record has the host record its drawing, as a file in a Worker needs, and
// --playing says the host plays, which a tools build's audio engine waits for.
// --refusal logs why the page refuses real time audio, once it does. --gaps
// leaves silent blocks out of the hash, and --press presses the artboard's
// corner once a line with that text shows. --settle runs the page that long
// past its lines, then logs "page refusal" and why audio is refused, or none.
// --quantum asks the page's context for blocks of that many frames.
import { dirname, join, resolve } from 'path';
import { fileURLToPath } from 'url';
import { runPage } from './browser_page.mjs';

const [outDir, rivPath, ...rest] = process.argv.slice(2);
const valueOf = (flag) => rest.find((arg, i) => rest[i - 1] === flag);
const expected = rest.filter((arg, i) => rest[i - 1] === '--expect');
const browserName = valueOf('--browser') ?? 'chrome';
const isolated = !rest.includes('--no-isolation');
const runnerContext = rest.includes('--runner-context');
const carriedWorklet = rest.includes('--carried-worklet');
const record = rest.includes('--record');
const playing = rest.includes('--playing');
const refusal = rest.includes('--refusal');
const gaps = rest.includes('--gaps');
const press = valueOf('--press');
const settleMs = Number(valueOf('--settle') ?? 0);
const quantum = valueOf('--quantum');
const offline = Number(valueOf('--offline') ?? 0);
const hash = Number(valueOf('--hash') ?? 0);
const hardBlocks = valueOf('--hard-blocks');
const jobThreads = valueOf('--job-threads');
const parallelParts = valueOf('--parallel-parts');
const here = dirname(fileURLToPath(import.meta.url));
const webDir = resolve(here, '../../src/wasm/web');
const sources = {
    'file.riv': rivPath,
    'worklet_tap.mjs': join(here, 'worklet_tap.mjs'),
};
for (const name of carriedWorklet ? [] : [
    'rive_audio_worklet.mjs',
    'rive_lane_imports.mjs',
    'rive_shared_layout.mjs',
    'rive_shared_lane.mjs',
    'rive_lane.mjs',
]) {
    sources[name] = join(webDir, name);
}

// The page: load the harness, name the worklet, import the file, then run
// frames while the worklet renders, until every expected line shows.
const page = `<!doctype html><meta charset="utf-8"><button>Start audio</button>
<script type="module">
import createHarness from './web_scripting_page.mjs';
const lines = [];
const print = (text) => { lines.push(text); console.log('PAGE ' + text); };
console.warn = (text) => print('warning: ' + text);
// At harness_audio's rate, and started by a click as a page's audio is.
const context = ${runnerContext}
    ? undefined
    : new AudioContext({ sampleRate: 48000, renderSizeHint: ${quantum ?? "'default'"} });
document.querySelector('button').onclick = () => context?.resume();
const Module = await createHarness({
    print,
    printErr: print,
    // The harness is an ES module, so a file's Worker is a module Worker.
    riveSceneModuleWorker: true,
}).catch((error) => {
    // A build with threads refuses a page that cannot share memory.
    print('harness refused: ' + error.message);
    console.log('PAGE DONE');
    return new Promise(() => {});
});
const hardBlocks = ${JSON.stringify(hardBlocks)};
if (hardBlocks !== undefined) {
    Module._harness_audio_hard_blocks(Number(hardBlocks));
}
const jobThreads = ${JSON.stringify(jobThreads)};
if (jobThreads !== undefined) {
    Module._harness_job_threads(Number(jobThreads));
}
Module.riveScripting.parallelParts = ${JSON.stringify(parallelParts)};
if (!${carriedWorklet}) {
    Module.riveScripting.audioWorkletUrl = 'rive_audio_worklet.mjs';
}
Module.riveScripting.audioContext = context;
const hash = ${hash};
if (hash > 0) {
    await context.audioWorklet.addModule('worklet_tap.mjs');
    const tap = new AudioWorkletNode(context, 'rive-tap', {
        outputChannelCount: [2],
        channelCount: 2,
        channelCountMode: 'explicit',
        processorOptions: { blocks: hash, gaps: ${gaps} },
    });
    tap.connect(context.destination);
    tap.port.onmessage = ({ data }) => {
        const [left, right] = data.sums.map((sum) => sum.toFixed(2));
        const hex = data.hash.toString(16).padStart(8, '0');
        print(\`worklet rendered \${hash} blocks sums \${left} \${right} hash \${hex}\`);
    };
    // Every node the runner makes feeds the tap as well.
    const Node = AudioWorkletNode;
    globalThis.AudioWorkletNode = class extends Node {
        constructor(...args) {
            super(...args);
            this.connect(tap);
        }
    };
}
// The nodes the runner made, and those it took out of the mix again.
const nodes = { made: 0, ended: 0 };
globalThis.AudioWorkletNode = class extends AudioWorkletNode {
    constructor(...args) {
        super(...args);
        nodes.made++;
    }
    disconnect(...args) {
        nodes.ended++;
        return super.disconnect(...args);
    }
};
const riv = new Uint8Array(await (await fetch('file.riv')).arrayBuffer());
const ptr = Module._malloc(riv.length);
Module.HEAPU8.set(riv, ptr);
if (${record}) {
    Module._harness_record();
}
Module._harness_import(ptr, riv.length);
Module._free(ptr);
if (${playing}) {
    Module._harness_playing();
}
const offline = ${offline};
if (offline > 0) {
    Module._harness_render_audio_offline();
}
await Module.riveScripting.prepare();
Module._harness_run(1);
const frame = async () => {
    await new Promise((done) => setTimeout(done, 10));
    Module._harness_frames(1);
};
if (offline > 0) {
    // A processor still in its init counts as pending.
    for (let turn = 0; turn < 1000 && Module._harness_pending(); turn++) {
        await frame();
    }
    Module._harness_audio(offline);
}
// Lines starting "page " print after this loop, so waiting on them runs all 1000 turns.
const expected = ${JSON.stringify(expected.filter((want) => !want.startsWith('page ')))};
let refused = null;
let press = ${JSON.stringify(press ?? null)};
for (let turn = 0; turn < 1000; turn++) {
    if (expected.every((want) => lines.some((line) => line.includes(want)))) {
        break;
    }
    await frame();
    if (press !== null && lines.some((line) => line.includes(press))) {
        press = null;
        Module._harness_press();
    }
    if (${refusal} && refused === null) {
        refused = Module.riveScripting.audioRefusal();
        if (refused !== null) {
            print('audio refusal ' + refused);
        }
    }
}
for (const until = performance.now() + ${settleMs}; performance.now() < until; ) {
    await frame();
}
if (${settleMs} > 0) {
    print('page refusal ' + (Module.riveScripting.audioRefusal() ?? 'none'));
}
print('page audio ' + JSON.stringify(Module.riveScripting.audioState()));
print('page nodes made ' + nodes.made + ' ended ' + nodes.ended);
print('page parallel ' + JSON.stringify(Module.riveScripting.parallelState()));
Module._harness_release();
console.log('PAGE DONE');
</script>`;

// Chrome plays without a gesture; playwright clicks the page's button as a
// user would, only after the runner's context began without one.
const { finished, lines } = await runPage({
    page,
    sources,
    outDir,
    browserName,
    isolated,
    chromeFlags: ['--autoplay-policy=no-user-gesture-required'],
    opened: async (tab, logged) => {
        if (runnerContext) {
            await logged('warning: ');
        }
        await tab.click('button');
    },
});

const missing = expected.filter((want) => !lines.some((line) => line.includes(want)));
// A thread past the pool starts only once the page yields.
const exhausted = lines.some((line) => line.includes('thread pool is exhausted'));
if (!finished || missing.length > 0 || exhausted) {
    const how = !finished ? 'did not finish' : exhausted ? 'ran out of pool threads' : 'finished';
    console.error(`FAIL: ${browserName} ${how}, missing log lines: ${JSON.stringify(missing)}`);
    console.error(lines.join('\n'));
    process.exit(1);
}
console.log(`browser audio ok in ${browserName}: ${lines.length} log lines`);
for (const line of lines) {
    console.log('  | ' + line);
}
