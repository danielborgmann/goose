// error: cannot call scan: it shrinks xs while xs is still used
// An extern taking a callback (tools/extern_callbacks.md): C reads a view of
// an array the callback may shrink, so the view is refused at the call (§5.2).
extern fn scan<F: fn(i64)>(xs: const i64[:]);

fn main() {
    var xs: i64[>..] = [1, 2, 3];
    scan(xs[..]) { i => xs.pop(); };
}
