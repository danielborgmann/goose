// error: a callback parameter is a scalar, not u8[:]
// An extern taking a callback (tools/extern_callbacks.md): C passes scalars.
extern fn each<F: fn(u8[:])>(n: i64);
fn main() { each(3) { s => print(s); }; }
