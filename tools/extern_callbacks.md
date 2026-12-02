# Callbacks into Goose through an `extern fn`

Asked for by Netraider: Scriptraider's JIT code, run through an `extern fn` (`sr_jit_run`), calls Goose
natives directly instead of leaving through a stack switch and re-entering (a callout cost about
75-85 ns). Approved by Daniel on 12-03, who left the choice against upstream's proposal to us.

## The form

```goose
extern fn sr_jit_run<F: fn(i64, u64, i64, i64, u64) -> u64>(id: i64, ..., nested: i64) -> i64;

let r = sr_jit_run(id, ...) { id, this, ab, argc, nt => call_native(vm, id, this, ab, argc, nt) };
```

- **The type parameter** is the block, an ordinary static function value (§7.6), bound by its type.
  Its parameters and result are scalars. The block captures as any block does (§7.5), so `vm` is
  reached by reference and no reference crosses into C.
- **C** gets two more arguments after the declared ones, `void *fn, void *env`, and calls
  `((R (*)(void *, P...))fn)(env, args...)` any number of times before it returns. Its prototype
  says so: `int64_t sr_jit_run(..., void *, void *)`.
- **Checking** is of the call as if the extern were a Goose function that calls the block any number
  of times while it runs, before and after reading its arguments. So §5 holds across it (a view the
  extern reads, into an array the block may shrink, is refused at the call), the data stacks are
  published around the extern call, and a block that calls the same extern again is a §7.8 cycle,
  under its rule for growable locals.
- **Refused:** a `return` in the block (it would unwind through C), a type parameter without a
  function-type bound, non-scalar block parameters or result, and an extern block member taking one.

## How it is built

`src/extern_callback_parse.h` lowers the declaration into source the parser reads back, all on the
declaration's line:

```goose
extern fn __cbx<k>_run(...) -> R = "c_run";      // the C function (CB_EXTERN), readsalltops
extern pure fn __cbonce<k>() -> bool;             // CB_ONCE, emitted as 1
extern pure fn __cbloop<k>() -> bool;             // CB_LOOP, emitted as 0
extern pure fn __cbarg<k>_<i>() -> P_i;           // CB_ARG, C's i-th argument to the block
fn run<F: ...>(...) -> R {                        // cbwrapper: never inlined
    fn __cbfn(a0: P0, ...) -> PR { return F(a0, ...); }   // a C function for the block
    var __r = default<R>();
    if __cbonce<k>() {
        __cbfn(__cbarg<k>_0(), ...);              // becomes the environment and thunk
        __r = __cbx<k>_run(...);                  // the call, given both
        while __cbloop<k>() { __cbfn(...); __r = __cbx<k>_run(...); }   // checked only
    }
    __r
}
```

`src/extern_callback.h` (codegen) turns the call of `__cbfn` in the branch that runs into an
environment struct holding its C arguments but C's, and a thunk taking C's, as a `par for` fork is
built. The environments of the extern calls running on a thread form a chain from the thread-local
`gs_cbtop`; a thunk finds its own there before reading it, so a block C kept past its extern call, or
calls from another thread, stops the program instead of reading an environment that is gone. A
block is expanded where it is called, so `__cbfn` is what gives C a function to call; the optimizer
inlines neither it into the wrapper nor the wrapper into its callers.

## Against upstream's proposal

aardappel/goose#423 (open, PXblaZe) lets an extern name exports C may call: `extern fn
qsort_rows(rows: i64[:]) calls "compare_rows";`, checked the same way (a phantom loop calling the
exports). Per callback both are a direct call and a check. What decided it: an export cannot capture,
so a callback reaches the program's state only through globals (Scriptraider's natives take `vm:
Vm&`, a local), and #423 refuses exports called from worker threads. If upstream takes #423, both
can stand: `calls "x"` for C that finds its callbacks by symbol, this for C that is handed one.
Sending this upstream is Daniel's decision.

## Tests

`test/codegen/extern_callback*.goose` (with their C headers): blocks that allocate and grow the
caller's state, recursion through C, and a block called after its extern returned;
`test/errors_tc/extern_callback_*.goose` and `test/errors/extern_callback_*.goose` for the refusals.
