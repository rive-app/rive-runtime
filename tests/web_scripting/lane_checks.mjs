// What lane_test.mjs under node and browser_lane.mjs in a page both check of a
// riv run in a Worker of its own, through the harness built with threads.
//
// The game is tests/unit_tests/assets/threaded_game.riv: it counts presses
// into its view model's score, and spins for its stall number's milliseconds
// in each advance. The host is fixture/lane_host.riv, whose script decodes
// that game onto a lane and logs what it sees of it.
const kLoading = 0;
const kReady = 1;
const kStopped = 2;
const kFailed = 3;

// Runs the checks with the harness's printed lines in lines: what failed.
export async function laneChecks(Module, game, host, lines) {
    const failures = [];
    const check = (what, passed) => {
        if (!passed) {
            failures.push(what);
        }
    };
    const sleep = (ms) => new Promise((done) => setTimeout(done, ms));
    // Short enough that every wait failing still ends inside a test's guard.
    const until = async (what, done, seconds = 10) => {
        const began = Date.now();
        while (!done()) {
            if (Date.now() - began > seconds * 1000) {
                failures.push(`timed out waiting until ${what}`);
                return;
            }
            await sleep(2);
        }
    };
    const within = (bytes, call) => {
        const ptr = Module._malloc(bytes.length);
        Module.HEAPU8.set(bytes, ptr);
        const answer = call(ptr);
        Module._free(ptr);
        return answer;
    };
    const said = (text) => lines.some((line) => line.includes(text));
    const open = (bytes, limitMs) =>
        within(bytes, (ptr) => Module._harness_lane_open(ptr, bytes.length, limitMs));
    const set = (name, value) =>
        within(new TextEncoder().encode(name + '\0'), (text) =>
            Module._harness_lane_set(text, value));
    // One frame of the host's, and what the harness printed of it.
    const frame = (waitMs) => {
        Module._harness_lane_frame(waitMs);
        const said = /current (\d) more \d drew (\d+) bytes score (-?[\d.]+)/.exec(lines.at(-1));
        return { current: said[1] === '1', drew: Number(said[2]), score: Number(said[3]) };
    };

    // It loads in its Worker while the host goes on.
    check('a Worker was made', open(game, 10000) === 1);
    check('it loads in its own time', Module._harness_lane_state() === kLoading);
    await until('the game loaded', () => Module._harness_lane_state() !== kLoading);
    check('it is ready', Module._harness_lane_state() === kReady);

    // A draw waits for the picture its advance asked for, and gets it.
    let last = frame(2000);
    check('the first frame is the one asked for', last.current && last.drew > 0);
    for (let i = 0; i < 3; i++) {
        last = frame(2000);
    }
    check('each frame is the one asked for', last.current);
    check('nobody pressed yet', last.score === 0);

    // It hears the pointer, and its view model shows in its host's mirror.
    Module._harness_lane_press();
    last = frame(2000);
    check('the press counted', last.score === 1);

    // A draw that does not wait still draws what the game last finished.
    last = frame(0);
    check('a frame is drawn without waiting', last.drew > 0);
    await sleep(20);
    frame(2000);

    // Stuck past its limit, it is ended and what it last drew stays.
    Module._harness_lane_close();
    check('a second Worker was made', open(game, 300) === 1);
    await until('the second game loaded', () => Module._harness_lane_state() !== kLoading);
    frame(2000);
    set('stall', 600000);
    const began = Date.now();
    await until('the stuck game is stopped', () => {
        frame(1);
        return Module._harness_lane_state() === kStopped;
    });
    check('it was stopped near its limit', Date.now() - began < 5000);
    last = frame(1);
    check('what it last drew stays', last.drew > 0);
    Module._harness_lane_close();

    // Bytes that are no file fail in the Worker, which then goes.
    check('a third Worker was made', open(new Uint8Array([1, 2, 3, 4]), 10000) === 1);
    await until('the bad file failed', () => Module._harness_lane_state() !== kLoading);
    check('it failed', Module._harness_lane_state() === kFailed);
    Module._harness_lane_close();

    // A script asks for the same through decodeFile, and its game's fetch is
    // answered by the page's network.
    Module._harness_net();
    Module._harness_record();
    check('the host imported', within(host, (ptr) => Module._harness_import(ptr, host.length)) === 1);
    await Module.riveScripting.prepare();
    Module._harness_run(0);
    await until('the host stopped its game', () => {
        Module._harness_frames(1);
        return said('lane stopped');
    });
    for (const want of [
        'lane isolation process',
        'lane score 1',
        'lane fetched 200 https://lane.example/echo',
        'lane stoppable yes',
        'lane stopped yes',
    ]) {
        check(`the host logged "${want}"`, said(want));
    }
    Module._harness_release();
    return failures;
}
