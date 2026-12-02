// An inlined guard whose condition folds to a constant, with a long-distance
// return in the branch not taken: both branches must be optimized, or the
// one left names a parameter whose constant was propagated away.
fn deep_fail(x: i64) -> i64 {
    guard x >= 0 else { return -1 from outer_op; }
    x * 2
}
fn outer_op(x: i64) -> i64 {
    let v = deep_fail(x);
    v + 1
}
fn main() {
    print(outer_op(5));
    print(outer_op(0 - 5));
}
