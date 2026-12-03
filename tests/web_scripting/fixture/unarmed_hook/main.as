import { Layout, Context } from "rive/host";

let spin: f64 = 0;

// The collector runs it with none of the std's hooks armed, so only the
// budget its own first check starts ends it.
function runaway(): void {
    while (spin >= 0) {
        spin += 1;
    }
}

export class Main extends Layout {
    override init(context: Context): bool {
        __setPreCollect(runaway);
        return true;
    }
}
