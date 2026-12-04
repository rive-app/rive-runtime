// Runs a riv in a Worker of its own through the harness built with threads,
// as a page that can share memory does, and checks what its host sees of it.
//
//   node lane_test.mjs <harness.mjs> <game.riv> <host.riv> [--verbose]
import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { pathToFileURL } from 'node:url';
import { laneChecks } from './lane_checks.mjs';

const [harnessPath, gamePath, hostPath] = process.argv.slice(2);
const lines = [];
const createHarness = (await import(pathToFileURL(resolve(harnessPath)))).default;
const Module = await createHarness({
    print: (text) => lines.push(text),
    printErr: (text) => lines.push(text),
    // The harness is an ES module, so its Workers are module Workers.
    riveSceneModuleWorker: true,
});
const failures = await laneChecks(
    Module,
    readFileSync(gamePath),
    readFileSync(hostPath),
    lines,
);
if (failures.length > 0) {
    console.error(`FAIL: ${JSON.stringify(failures)}`);
    console.error(lines.join('\n'));
    process.exit(1);
}
console.log(`web lane ok: ${lines.length} log lines`);
if (process.argv.includes('--verbose')) {
    console.log(lines.join('\n'));
}
// The harness's thread pool would keep node running.
process.exit(0);
