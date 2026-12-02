// error: a return cannot leave a callback that C calls
// An extern taking a callback (tools/extern_callbacks.md): C called the block,
// so a return in it cannot unwind through C to the function around the call.
extern fn each<F: fn(i64)>(n: i64);
fn f() -> i64 {
    each(3) { i => if i == 1 { return 7; } };
    0
}
fn main() { print(f()); }
