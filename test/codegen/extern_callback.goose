// An extern taking a callback (FastGoose, tools/extern_callbacks.md): C calls
// the block while the extern runs. The block reaches the caller's locals,
// allocates and grows them, and the caller's own strings stay intact.
extern fn each_sum<F: fn(i64, f64) -> i64>(n: i64) -> i64;
extern fn tick<F: fn()>(n: i64);

struct Vm {
    total: i64,
    log: u8[][>..]
}

fn run(vm: Vm&, n: i64) -> i64 {
    let before = str("before ", n);
    let r = each_sum(n) { i, x =>
        let s = str("item ", i, " ", x);
        vm.log.push(copy(s));
        vm.total += i;
        s.len
    };
    print(before, " -> ", r);
    r
}

fn main() {
    let keep = str("main local ", 42);
    var vm = Vm { 0, [] };
    let a = run(vm, 4);
    var ticks = 0;
    tick(3) { ticks += 1; vm.log.push(str("tick ", ticks)); };
    print(keep, " ", a, " ", vm.total, " ", ticks);
    for s in vm.log { print(s); }
}
