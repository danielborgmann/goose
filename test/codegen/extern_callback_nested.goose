// An extern taking a callback (FastGoose, tools/extern_callbacks.md): a callback
// that calls back into the same extern, through C, as a recursive cycle (§7.8).
extern fn each_sum<F: fn(i64, f64) -> i64>(n: i64) -> i64;

recursive fn depth(log: u8[][>..]&, d: i64) -> i64 {
    if d == 0 { return 1; }
    let r = each_sum(2) { i, x =>
        log.push(str("depth ", d, " i ", i));
        depth(log, d - 1)
    };
    log.push(str("done ", d));
    r
}

fn main() {
    var log: u8[][>..] = [];
    print(depth(log, 3));
    for s in log { print(s); }
}
