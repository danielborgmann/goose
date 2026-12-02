// An extern taking a callback (FastGoose, tools/extern_callbacks.md): C may
// call the callback only while its extern call runs. Called after that, the
// callback's environment is gone, and the program stops.
extern fn keep<F: fn(i64) -> i64>(i: i64) -> i64;
extern fn call_kept(i: i64) -> i64;

fn twice(k: i64) -> i64 {
    keep(1) { i => i * k }
}

fn main() {
    print(twice(2));
    print(call_kept(5));
}
