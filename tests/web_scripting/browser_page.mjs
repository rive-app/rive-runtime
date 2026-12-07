// What browser_lane.mjs, browser_lane_rive_native.mjs and browser_audio.mjs
// share: one page served beside the files it asks for, opened in a real
// browser, and the lines it logged.
//
// The browser is chrome, run from the binary CHROME names or else the macOS
// install, or firefox or webkit, run through playwright-core: npm ci here,
// then npx playwright-core install firefox webkit.
import { spawn } from 'node:child_process';
import { mkdtempSync, readFileSync, rmSync } from 'node:fs';
import { createServer } from 'node:http';
import { tmpdir } from 'node:os';
import { basename, extname, join, resolve } from 'node:path';

// Serves page at index.html, each name in sources from its path and any other
// from outDir. Returns its 'PAGE <line>' lines and whether 'PAGE DONE' came.
export async function runPage({
    page,
    sources,
    outDir,
    browserName,
    isolated = true,
    chromeFlags = [],
    // Runs on a playwright tab once it loaded, with what waits for a line.
    opened = async () => {},
}) {
    const chrome =
        process.env.CHROME ??
        '/Applications/Google Chrome.app/Contents/MacOS/Google Chrome';
    const types = {
        '.html': 'text/html',
        '.js': 'text/javascript',
        '.mjs': 'text/javascript',
        '.wasm': 'application/wasm',
        '.riv': 'application/octet-stream',
    };
    const server = createServer((request, response) => {
        const name = basename(new URL(request.url, 'http://x').pathname) || 'index.html';
        let body;
        try {
            body =
                name === 'index.html'
                    ? page
                    : readFileSync(sources[name] ?? join(resolve(outDir), name));
        } catch {
            response.writeHead(404).end();
            return;
        }
        const headers = { 'Content-Type': types[extname(name)] ?? 'application/octet-stream' };
        // Shared memory, so pthreads, the rings and the worklet, needs cross
        // origin isolation, in a Worker's own response too.
        if (isolated) {
            headers['Cross-Origin-Opener-Policy'] = 'same-origin';
            headers['Cross-Origin-Embedder-Policy'] = 'require-corp';
        }
        response.writeHead(200, headers);
        response.end(body);
    });
    await new Promise((done) => server.listen(0, '127.0.0.1', done));
    const url = `http://127.0.0.1:${server.address().port}/index.html`;

    const lines = [];
    let settle;
    // True once the page is done, false if the browser goes first.
    const done = new Promise((resolve) => {
        settle = resolve;
        setTimeout(() => settle(false), 90000).unref();
    });
    // Settles once the page logged a line that starts so, or is done.
    const waits = [];
    const logged = (start) =>
        lines.some((line) => line.startsWith(start))
            ? Promise.resolve()
            : Promise.race([done, new Promise((resolve) => waits.push({ start, resolve }))]);
    // One console message from the page: its own lines, and any error.
    const take = (text, error = false) => {
        if (!text.startsWith('PAGE ')) {
            if (error) {
                lines.push(text);
            }
            return;
        }
        const line = text.slice(5);
        if (line === 'DONE') {
            settle(true);
        }
        for (const wait of waits) {
            if (line.startsWith(wait.start)) {
                wait.resolve();
            }
        }
        lines.push(line);
    };

    // Chrome's own binary, with its console on stderr. Returns how to close it.
    function openChrome() {
        const profile = mkdtempSync(join(tmpdir(), 'rive-lane-chrome-'));
        const browser = spawn(chrome, [
            '--headless=new',
            ...chromeFlags,
            '--enable-logging=stderr',
            '--v=0',
            '--no-first-run',
            `--user-data-dir=${profile}`,
            url,
        ]);
        const exited = new Promise((resolve) => browser.on('exit', resolve));
        browser.on('close', () => settle(false));
        let pending = '';
        browser.stderr.on('data', (chunk) => {
            pending += chunk.toString();
            const parts = pending.split('\n');
            pending = parts.pop();
            for (const part of parts) {
                if (part.includes('CONSOLE')) {
                    // A message of several lines closes its quote on its last.
                    const open = part.indexOf('"');
                    const close = part.lastIndexOf('"');
                    take(part.slice(open + 1, close > open ? close : undefined), part.includes('rror'));
                }
            }
        });
        return async () => {
            browser.kill();
            await exited;
            // Chrome's helpers can still write the profile after it exits; a
            // leftover temporary folder is harmless.
            try {
                rmSync(profile, { recursive: true, force: true, maxRetries: 5 });
            } catch {}
        };
    }

    async function openPlaywright() {
        const engines = await import('playwright-core');
        const engine = { firefox: engines.firefox, webkit: engines.webkit }[browserName];
        if (engine === undefined) {
            throw new Error(`no browser ${browserName}`);
        }
        const browser = await engine.launch();
        browser.on('disconnected', () => settle(false));
        const tab = await browser.newPage();
        tab.on('console', (message) => take(message.text(), message.type() === 'error'));
        tab.on('pageerror', (error) => lines.push(`page error: ${error.message}`));
        await tab.goto(url);
        await opened(tab, logged);
        return () => browser.close();
    }

    let close = async () => {};
    try {
        close = browserName === 'chrome' ? openChrome() : await openPlaywright();
    } catch (error) {
        lines.push(String(error.message ?? error));
        settle(false);
    }
    const finished = await done;
    await close();
    server.close();
    return { finished, lines };
}
