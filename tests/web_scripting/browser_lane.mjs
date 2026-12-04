// Runs lane_checks.mjs in a real browser's page, on the web_scripting_page
// build with threads: a riv in a Worker of its own, spliced into a host that
// records on the page's thread.
//
//   node browser_lane.mjs <harness out dir> <game.riv> <host.riv>
//                         [--browser <name>]
//
// --browser is chrome, the default, or firefox or webkit (see browser_page.mjs).
import { dirname, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { runPage } from './browser_page.mjs';

const [outDir, gamePath, hostPath, ...rest] = process.argv.slice(2);
const browserName = rest[rest.indexOf('--browser') + 1 || -1] ?? 'chrome';
const here = dirname(fileURLToPath(import.meta.url));
const sources = {
    'game.riv': gamePath,
    'host.riv': hostPath,
    'lane_checks.mjs': join(here, 'lane_checks.mjs'),
};

const page = `<!doctype html><script type="module">
const say = (line) => console.log('PAGE ' + line);
try {
    const { default: createHarness } = await import('./web_scripting_page.mjs');
    const { laneChecks } = await import('./lane_checks.mjs');
    const lines = [];
    const Module = await createHarness({
        print: (text) => lines.push(text),
        printErr: (text) => lines.push(text),
        // The harness is an ES module, so its Workers are module Workers.
        riveSceneModuleWorker: true,
    });
    const riv = async (name) => new Uint8Array(await (await fetch(name)).arrayBuffer());
    const failures = await laneChecks(Module, await riv('game.riv'), await riv('host.riv'), lines);
    if (failures.length > 0) {
        lines.forEach(say);
    }
    say(failures.length === 0 ? 'web lane ok' : 'FAIL ' + JSON.stringify(failures));
} catch (error) {
    say('FAIL ' + (error.stack ?? error));
}
say('DONE');
</script>`;

const { finished, lines } = await runPage({ page, sources, outDir, browserName });

if (!finished || !lines.includes('web lane ok')) {
    console.error(`FAIL: ${browserName} ${finished ? 'finished' : 'did not finish'}`);
    console.error(lines.join('\n'));
    process.exit(1);
}
console.log(`browser lane ok in ${browserName}`);
