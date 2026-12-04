// Manual check in real browsers, not part of test.sh: rive_native's build for
// the web runs a host riv whose script decodes a game into a Worker of its
// own. From packages/rive_native/native:
//   ./build.sh wasm release --scripting_vm=both
//
//   node browser_lane_rive_native.mjs <native/out/release/wasm_both>
//                                     <host.riv> [--browser <name>]
//
// The host is fixture/lane_host.riv. --browser is chrome, the default, or
// firefox or webkit (see browser_page.mjs).
import { runPage } from './browser_page.mjs';

const [outDir, hostPath, ...rest] = process.argv.slice(2);
const browserName = rest[rest.indexOf('--browser') + 1 || -1] ?? 'chrome';

const page = `<!doctype html><script src="rive_native.js"></script><script type="module">
// This build takes no print hook, so what its scripts log is on the console.
const lines = [];
for (const level of ['log', 'error']) {
    const write = console[level];
    console[level] = (...said) => {
        lines.push(said.join(' '));
        write.apply(console, said);
    };
}
const say = (line) => console.info('PAGE ' + line);
try {
    const native = await RiveNative();
    const bytes = new Uint8Array(await (await fetch('host.riv')).arrayBuffer());
    const buffer = native._allocateBuffer(bytes.length);
    native.heapViewU8(buffer, bytes.length).set(bytes);
    // A file that records its drawing, which a file on a lane is spliced into.
    const session = native._riveMakeDeferredSession(0);
    const file = native.loadRiveFile(buffer, bytes.length, session, null, 0);
    await native.riveScripting.prepare();
    native._riveFileStartScripts(file);
    const artboard = native._riveFileArtboardDefault(file, true);
    const machine = native._riveArtboardStateMachineDefault(artboard);
    const said = (text) => lines.some((line) => line.includes(text));
    const began = Date.now();
    while (!said('lane stopped') && !said('lane failed') && Date.now() - began < 20000) {
        native._stateMachineInstanceAdvanceAndApply(machine, 1 / 60);
        await new Promise((done) => setTimeout(done, 8));
    }
    const missing = [
        'lane isolation process',
        'lane score 1',
        'lane stoppable yes',
        'lane stopped yes',
    ].filter((want) => !said(want));
    if (missing.length > 0) {
        lines.forEach(say);
    }
    say(missing.length === 0 ? 'web lane ok' : 'FAIL missing ' + JSON.stringify(missing));
} catch (error) {
    say('FAIL ' + (error.stack ?? error));
}
say('DONE');
</script>`;

const { finished, lines } = await runPage({
    page,
    sources: { 'host.riv': hostPath },
    outDir,
    browserName,
});
if (!finished || !lines.includes('web lane ok')) {
    console.error(`FAIL: ${browserName} ${finished ? 'finished' : 'did not finish'}`);
    console.error(lines.join('\n'));
    process.exit(1);
}
console.log(`rive_native lane ok in ${browserName}`);
