# This fork: a faster Goose compiler

This is a fork of [aardappel/goose](https://github.com/aardappel/goose) that makes building Goose programs
fast. It follows upstream `master`: each change sits on top of it as a small, self-contained commit
that could go upstream as a pull request. Everything below this section is upstream's README.

It also adds two language features that upstream does not have, `par for` and racy views (below).
Code that uses them builds only with this compiler.

A speed change here must not change what the compiler produces. The generated C is byte-identical to
upstream's on the programs we measure, the test suite gives the same result, and every cache can check
itself (`GOOSE_VERIFY_NAMEUNITS=1` recomputes each cached answer and aborts on a difference).

## Where the time went, and where it goes now

Measured on two real programs: about 110k lines of Goose that become 1.04M lines of C, and about 65k
lines that become 376k lines of C. Times are wall clock on one Windows laptop (clang-cl, 32 threads).

| | Larger program, before | after | Smaller program, before | after |
|---|---|---|---|---|
| Goose check | 315 s | ~5.5 s | 19 s | ~2.2 s |
| Full build, C included | ~6 min | ~1.5 min | ~70 s | 40 s (split) |
| Build after a one-line edit | ~6 min | ~20-55 s | ~70 s | ~8 s |

The check got faster through caches and better algorithms in the typechecker and bounds-check removal
(memoized type queries, indexed store events, sorted merges at control-flow joins). It still checks
the whole program on every build.

## Split builds: `goose build --split`

Upstream writes a program's C as one file. With `--split` the C is cut into a few hundred units of about
128 KB (`GOOSE_SPLIT_KB`), compiled side by side, and each object is kept under a hash of its C, so
after an edit only the units whose C changed are compiled again. Names in the generated C are derived
from content, not from a running count, so an edit does not ripple into unrelated units.

**Why a full split build is faster although it does more work.** Every unit repeats the type
definitions it uses and the small functions it has copies of, so the total CPU time is higher. But a
single C file compiles on one core, while the units compile on all of them; and parts of the optimizer
cost more than linearly in the size of a file. The floor is the largest single function, which is a
unit of its own.

**Why a split build can run slower.** The C compiler sees one unit at a time:

- It can inline only functions whose body is in the same unit. Small functions (up to 4000 bytes of C,
  `GOOSE_SPLIT_INLINE`) are copied, `static`, into every unit that calls them to make up for this.
  The price: an edit to a helper copied into most units recompiles most units.
- Functions and globals have to be visible to other units, so the compiler can no longer specialize a
  function for the arguments it is always given, drop unused parameters, or assume a global is never
  written after startup.
- The duplicated copies make the program larger and spread related code apart.

On a large program this measured about 14% slower than the single file without the copies, and 4-8%
slower with them. `GOOSE_SPLIT_LTO=1` (clang, experimental) compiles the units to ThinLTO bitcode and
links them with lld, which inlines across all of them: within about 3% of the single file, but each
edit's link takes longer. The practical setup is split builds while working, the single file for
releases and benchmarks.

The unit holding the startup code that gives every global its initial value is compiled without
optimization: it runs once, and optimizing its megabytes of initializers took several seconds after
any edit to a global.

## Threads that share memory: `par for` and racy views (this fork's, not upstream's)

Upstream's threads share nothing: a worker gets copies of its arguments and talks to main through
queues. This fork adds two ways for threads to use the same memory, each checked by the compiler so
that a data race cannot break memory safety. Code that uses either builds only with this compiler.

### `par for`: parallel loops

An implementation of the loops in upstream's design note
[docs/design/child_threads.md](docs/design/child_threads.md), in its syntax, for programs that cannot
wait for upstream's own version; when that lands we follow it. The iterations of a `par for` run at the
same time on a pool of threads. The compiler checks that each iteration reads anything but writes only
what is its own, so a loop that compiles gives the same result as the plain `for` it would be, on any
number of threads.

```goose
par for i in n { out[i] = f(xs[i]); }                 // out[i] is this iteration's element
par for i in a..b { out[i] = g(i); }                  // a range
par for &x, i in xs { x = x * 2 + i; }               // each x of xs is its iteration's own
par for v, i in xs { sums[i] = weight(v); }          // v a copy, sums[i] owned
par for k in parts {                                  // a contiguous run of out per k
    for &v in out.chunk(k, parts) { v = k; }
}
```

**What a body may write.** The variables of the function around the loop are read-only in the body,
with these exceptions, which are the iteration's own:

- an array that the body reaches only as `out[i]`, where `i` is the loop's index;
- an array that the body reaches only as `out.chunk(i, n)` (the i-th of n contiguous runs) or
  `out.chunk_at(bounds, i)` (the run between `bounds[i]` and `bounds[i + 1]`), from `std`;
- in `par for &x in xs`, each `x`, as long as the body does not name `xs` itself.

An owned array cannot grow or shrink in the body. The body's own locals are its own, growable ones
included. When a write is refused, the error says why and what the body could write instead.

**Shared words.** An array of `u64` or `i64` that the body reaches only through
`marks.atomic_or(w, bits)`, `counts.atomic_add(w, n)` and `marks.atomic_load(w)` is shared by the
iterations: each call is one atomic access to word `w`, bounds-checked like `marks[w]`. `atomic_or`
and `atomic_add` return the word as it was, so an iteration can tell whether it was the one to set a
bit; an add wraps on overflow, an `i64` one too, also in a debug build. A plain read or write of the array in the same body makes it
the enclosing function's again, read-only, since a plain access would race with another iteration's
`atomic_or`; so does passing it to a function. Bind a field to a name first (`let om = vm.omark;`),
as for an owned array. The words must be 8-byte aligned (an unaligned one is a runtime error), which
a `u64` array on its own is; one packed into a struct after a field of odd size may not be. Outside a
`par for` the two are ordinary calls.

```goose
par for k in parts {                                 // mark the children of part k's frontier
    for f in frontier.chunk(k, parts) {
        let j = child(f);
        let bit = (1 as u64) << (j % 64);
        if ((marks.atomic_or(j / 64, bit) & bit) == 0) { /* j is newly marked: k's to visit */ }
    }
}
```

**Globals and references.** In the body and in every function it calls, globals are read-only, as
the variables of the function around the loop are in the body. That carries through references, as
`const` does: a reference taken to such a variable cannot be written through, wherever it is passed or
stored. A reference read out of a struct or an array is writable only if everything it may point to
is the iteration's own, so a struct from outside the loop that holds a writable reference does not
let the body write through it. To hand the iterations shared tables in a context struct, declare
those fields `const` (`tab: const T[>..]&`); fields that point to the body's own locals can stay
writable. A function that both main and a body call is checked separately for the body: it keeps
its writes for main, and only the body's version refuses them.

**What a body may not do**, also inside any function it calls: print, exit, spawn or wait for threads,
use queues, write a global, or call an extern outside the standard library's pure ones (`std`, `math`,
`binary`, whose parameters are scalars, `const` views, or numbers it writes back: `i32&`, `f64[:]`).
`os`'s monotonic clock is allowed too (`clock_ns()`, `clock()`), to time an iteration; its readings
are not ordered by iteration the way a plain `for`'s are. A body cannot `return` or `break` out of
the loop; `continue` ends one iteration.

**Your own externs.** Declare a C function `extern pure fn` to let a body call it:

```goose
extern pure fn text_width(font: i64, size: f32, text: const u8[:]) -> f32 = "gui_text_width";
```

`pure` is your promise, which the compiler cannot check: the C function may be called from many
threads at once, and its only effects are on what it is passed. Its parameters follow the standard
library's rule above (scalars, `const` views, numbers it writes back). A cache inside it must be
thread-safe. Code that uses `pure` builds only with this compiler.

**Every refusal at once.** A check stops a loop at its first refusal. When porting much code to
`par for`, set `GOOSE_PAR_ALL=1` and one check lists them all: every direct write to a variable of
the function around the loop, and every effect in the body or in any function it calls (the latter
with the calls that led there). The list is a survey, not the check itself: it does not follow
references, so a write through one (to a global, say) shows only in the normal check. So under it
the compile always fails, and the normal check, after the fixes, has the last word.

**The one gap**, which the design note accepts: two variables that are views of the same array, one
written as the iteration's own and the other read, are not told apart, so such a body can read
elements another iteration is writing.

**How it runs.**

- The first `par for` starts a pool of threads, within the program's thread cap, the thread that forks
  among them: `GOOSE_THREADS` in all if that is set, else one per CPU. Under Windows, on a hybrid CPU
  or one whose cores run two threads each, the default is one thread per physical core of the fastest
  kind instead, each kept to a core of its own: a fork waits for its slowest chunk, which is the one
  on an efficiency core, or on a core whose other thread is busy too. A 13900HX (8 performance cores of
  24, 32 CPUs) gets 8.
- `par_threads(n)` sets the pool's size from the next fork on (0: the default again) and returns the
  size it will be; a size beyond those cores' threads is not held to them. `hardware_threads()` is
  every CPU. Time a few sizes on the loops that matter: past a point, more threads make a loop
  slower.
- The pool starts at the first fork, and each of its threads first makes its data stacks, the most
  any `par for` body needs. A program whose first fork must be quick (a page's first layout, say) can
  start it sooner with `par_warm()`, which returns at once and leaves the threads to start in the
  background; it returns the pool's size.
- A loop is cut into 4 chunks per thread, which the threads claim one at a time, so uneven iterations
  even out. The loop ends when every chunk is done.
- Between loops the pool threads wait for 200 microseconds, then sleep on a condition variable. They
  wait in `umwait` where the CPU has it (Intel since Alder Lake), which leaves the core to its other
  thread and wakes on the next fork, else in a spin of `pause` instructions: a
  program that forks in a tight loop does not pay a wake-up each time, and an idle one does not burn a
  core. A program with longer serial work between its forks can spin longer, with `par_spin_us(us)`
  (or `GOOSE_PAR_SPIN_US`), at the cost of a core per pool thread for that long after each fork.
- A body with growable locals, or one calling functions that have them, runs on the pool thread's own
  data stacks, which are emptied after each chunk.
- These run as plain loops, in order, on the thread that reaches them: a `par for` inside another's
  body, one in a contained worker, one that starts while another fork runs, every loop under
  `GOOSE_THREADS=1`, and every loop under `goose run` (TinyCC).

**What it costs.** A fork and join is a few atomic operations plus waking the pool, so it pays when a
loop does at least several microseconds of work; a few hundred cheap iterations are usually faster as a
plain `for`. `bench/fork_cost/par_cost.goose` measures the fork and join on its own, loops with work in
them, and a tree walk per iteration with a growable work list. Run it with and without
`GOOSE_THREADS=1` to see the gain on your machine.

### Racy views: a worker reading main's arrays in place

A worker that needs much of main's data while main keeps running and changing it (a JIT compiling on
a background thread, say) cannot afford a snapshot copy per job. A racy view lets it read main's
arrays where they are. What it reads may be stale, or mixed from before and after one of main's
changes, and the worker must tolerate that, for instance by having main check an epoch before using
its result. What it cannot do is read outside main's memory, or crash on what it reads.

```goose
struct Vm { code: Op[>..]&, shapes: Shape[>..<]&, epoch: i64 = 0 }

fn count_dicts(vm) -> i64 {           // untyped: one body for Vm& and racy Vm
    var n = 0;
    for i in vm.shapes.len { if vm.shapes[i].dict { n++; } }
    return n;
}

thread_fn compile(vm: racy Vm, job: i64) {
    qput(Result { job: job, epoch: vm.epoch, dicts: count_dicts(vm) });
}

fn main() {
    // ... build vm ...
    let w = thread_spawn_contained(compile, racy(vm), 1);
    // main goes on changing vm; it uses a result only if its epoch still matches
}
```

- `racy(xs)` of a resizable array `T[>..]` or `T[>..<]` gives a `racy T[:]`. `racy(s)` of a struct
  gives a `racy S`, whose fields that are references to resizable arrays read as their own
  `racy T[:]`. Only main makes views: a worker's arrays end with the worker.
- The elements must be plain data: integers, floats, bools, and fixed arrays, structs and fixed-mode
  enums of those. A view reads `v[i]`, `v.len` and the fields of a struct view, nothing else. Writing
  through it, taking `&v[i]`, and `for x in v` are compile errors (read by index). Reading a field that
  is any other kind of reference is a compile error too, so a struct may hold some the worker leaves
  alone.
- A view is a type of its own and cannot be passed where `T[:]` is expected. Write the code that reads
  it with untyped parameters, as above, and the same body compiles for main's `Vm&` and the worker's
  view. A write in such a body fails to compile only in the view's version, which shows exactly where
  a job would write.
- A view lives in locals, parameters and results only, and reaches a worker as a `thread_spawn`
  argument. Spawn racy readers with `thread_spawn_contained`: a bounds check that fails on a length
  that just shrank then ends only that job.

**How it stays safe.** Goose never moves an array's elements, and a data stack's memory stays mapped
until the program ends, so the base a view takes stays valid. Each read checks its index against the
length main last stored, and also against the end of the memory region the array lies in, so a stale
or garbage length cannot reach unmapped memory. Each element is copied with one volatile load per
word: the C compiler cannot load it a second time, so the value checked is the value used. After the
copy a bool is made 0 or 1, and an enum's tag must name one of its variants or the read fails (a stray
tag in a `match` could otherwise jump anywhere). On Windows a worker's page-fault handler also commits
pages of main's regions it touches, which read as zeros.

**What it costs.** Main's code does not change: no barrier and no check on its writes, and a program
without views compiles to exactly the C it did before. A read through a view costs a bounds check, the
copy, and for bools and enums the check of its bits.

The design notes are [tools/par_for.md](tools/par_for.md) and [tools/racy_views.md](tools/racy_views.md).

## Callbacks from C: an `extern fn` taking a block (this fork's, not upstream's)

C that Goose calls may call a Goose block back before it returns, as a JIT's
code calls the natives it needs or a sort calls its comparator. The extern
declares the block's type as its one type parameter:

```goose
extern fn each_sum<F: fn(i64, f64) -> i64>(n: i64) -> i64;

let r = each_sum(4) { i, x => vm.log.push(str(i, " ", x)); i };
```

C gets two more arguments, the function to call and the environment to call
it with, and calls `((int64_t (*)(void *, int64_t, double))fn)(env, i, x)` as
often as it likes before it returns. The block is an ordinary function value
(§7.6): it reaches the caller's locals by reference, may allocate, grow and
call back into the same extern, and the call is checked as if the extern
called the block any number of times while it runs. So the §5 rules hold
across it: a view the extern reads, into an array the block may shrink, is
refused at the call. The block's parameters and result are scalars, and a
`return` in it cannot leave through C.

A call costs C one indirect call, and the extern call one link in a
thread-local chain of the environments in use, which each call checks: a block
C keeps after its extern call returned, or calls from another thread, stops
the program. Externs without a block are unchanged. The design note is
[tools/extern_callbacks.md](tools/extern_callbacks.md).

## Other additions

| | |
|---|---|
| `chunk`, `chunk_at` | In `std`: `xs.chunk(k, n)` is the k-th of n contiguous runs of a slice, `xs.chunk_at(bounds, k)` the run between two offsets. |
| `--no-unreached` | Check only the functions the program reaches. By default an uncalled function is checked on its own, which can specialize again much of what it calls; this skips that, so its errors go unreported. The generated code is the same. |
| `GOOSE_CFLAGS` | Flags added to every C compile, after the optimization ones, such as `-march=x86-64-v3`. Objects built with other flags are kept apart, so a change compiles everything again once. |
| `--stats` | Also prints how long each phase took (parse, check, optimize, bounds checks, codegen, emit, C compile, link). |
| `tools/sampler` | A small Windows sampling profiler for compiler runs (exclusive and inclusive time, callers, time within a function). |
| `tools/bench.ps1` | Times several compiler builds against each other, each in a block of runs. |
| `tools/check_split.py` | Builds programs both ways and compares what they print. |

See [docs/command_line.md](docs/command_line.md) for the options in full.

---

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="docs/logo/logo_white_fg_trans_bg_mini.png">
  <source media="(prefers-color-scheme: light)" srcset="docs/logo/logo_black_fg_white_bg_mini.png">
  <img alt="The Goose programming language" src="docs/logo/logo_black_fg_white_bg_mini.png">
</picture>

# The Goose Programming Language

A memory-safe systems language with no heap allocator, garbage collector, or
lifetime annotations. In this repository's benchmarks, Goose runs faster than
C++ and Rust while using less memory.

[Tutorial](docs/tutorial.md) · [Reference](docs/reference.md) ·
[Specification](docs/goose_spec.md) · [Command line](docs/command_line.md) ·
[Packages](docs/packages.md) ·
[Samples](samples/README.md) · [Benchmarks](bench/results.md) ·
[Standard library](docs/stdlib.md)

Goose has syntax familiar to C and Rust programmers, but **there is no heap**.
Every dynamic value lives inline on data stacks managed by the compiler.
Growth advances a pointer, and memory is freed when its scope ends. The
language's type and lifetime rules make this memory model safe to use.

[![Discord Chat](https://img.shields.io/badge/chat-discord-blue)](https://discord.gg/397eZdbnsR)
[![Twitter Follow](https://img.shields.io/twitter/follow/wvo.svg?style=social)](https://twitter.com/wvo)

## Why Goose

* **Faster than C++ and than safe Rust, while memory safe.** Over sixteen
  benchmarks Goose runs at 3.3x the speed of idiomatic C++, 1.16x hand-optimized
  C++ and 1.12x the best safe Rust, and uses 1.9x, 1.3x and 1.2x less memory
  ([results](bench/results.md)). These gains
  come from Goose's data layouts and memory model.
* **No allocator, no GC, no reference counting, no destructors.** Memory is a
  handful of data stacks that the compiler assigns statically. Freeing a
  structure with a million elements takes a single store, no matter how
  deeply it is nested.
* **Growth preserves references.** A reference into a growing array stays valid for as
  long as the array does. In the corresponding benchmarks, Goose keeps typed
  references where C++ must call `reserve` and safe Rust uses `u32` indices.
* **Memory safe with zero annotations.** There is no lifetime syntax, there
  are no aliasing or exclusivity rules, and there is no `unsafe`. The compiler
  infers what every reference is rooted at and rejects references that could
  outlive their owners.
* **Nested data stays inline.** A string, an array of strings, a record with
  variable-size fields and an array of those records are each stored as one
  contiguous block that contains no pointers. A example record that takes 160 bytes
  and one allocation in C++ takes 29 bytes and no allocations in Goose.
* **Variable sized Enums.** Variable-mode ADTs store each value at
  the size of its own variant rather than that of the largest variant. On the
  benchmark that exercises this, they use 4x less memory than a Rust `enum`
  and run at 2x its speed.
* **Links narrower than pointers.** A relative reference stores a typed, checked
  link as a 1, 2 or 4-byte offset. Structures built from them are position
  independent, so a data structure can be written to a file as is. Saving
  it is a single write, and loading it is a single read followed by a
  verification pass that rejects malformed or hostile data.
* **Everything is built in place, guaranteed.** A value is constructed at its
  final destination through any depth of calls. `items.push(parse(line))`
  writes the parsed record directly into the array, and returning a growable
  array by value does not copy it.
* **Returns across multiple calls.** `return err from load` returns from a
  function any number of frames up the call stack. It is checked statically,
  and needs no unwinder, no `Result` type and no `?` on every call.
* **Threads with no shared memory.** A worker is compiled as a separate program
  with its own memory, and flat values are passed between threads through
  typed queues with a `memcpy`. Data races, locks, atomics and memory
  orderings do not exist in the language.
* **Generics and higher-order functions with no overhead.** An untyped
  parameter is generic. Function values are compile-time entities, so
  `xs.filter() { it > 0 }` compiles to what the handwrittend loop would looks like and builds its
  result directly in its destination.
* **Compiles to C and can call C.** Goose compiles to one C file, so it runs wherever
  a C compiler does and calls C directly through `extern fn`. The bundled
  TinyCC backend compiles and runs a program in-process, with no build step.

The [tutorial](docs/tutorial.md) walks through all of this by example, the
[reference](docs/reference.md) covers the whole language topic by topic,
the [specification](docs/goose_spec.md) has the exact rules, and the
[benchmarks](bench/results.md) have the numbers, including the cases where
Goose loses.

## Features

This section focuses on what distinguishes Goose. The [tutorial](docs/tutorial.md)
explains these features in more detail, and the [samples](samples/README.md)
show them in thirty-one complete programs.

### One memory model: data stacks freed at scope exit

A program has the native call stack, static data and N data stacks, where the
compiler works out N. A data stack is a large address-space reservation with a
bump pointer, and there is no other memory. At most one resizable value is
live per stack and it is always on top, so growth never moves anything and
never checks a capacity. All of this is proved at compile time; the runtime
tracks only the bump pointers.

```goose
for round in 3 {
    var scratch: u8[>..] = [];                        // grow-only: growth is a pointer bump
    for i in 100000 { scratch.push((i % 256) as! u8); }
    print("round ", round, ": ", scratch.len, " bytes");
}                                                     // the free: one store to the stack top
```

### Memory never moves, so references survive growth

```goose
struct Item { id: i32, weight: f32 }

var items: Item[>..] = [];
let first .= items.push(Item { 1, 0.5 });             // a reference to element 0
for i: i32 in 2..1000001 { items.push(Item { i, 0.0 }); }
first.weight = 99.5;                                  // still valid, a million pushes later
```

`push` returns a reference to the new element, so a program can link elements
while building the array. A `vector<T>` or `Vec<T>` may reallocate and cannot
provide this guarantee. Stable references account for several benchmark gains.

### Safe references, no annotations

Every reference and slice has a static *root*: the variable that bounds its
target's lifetime. A reference must not outlive the variable that owns its
target or access that target through an incompatible type. The compiler infers
roots and specializes functions for them, so no annotations are needed. There
are no aliasing or exclusivity rules. When a lifetime check fails, the error
names the reference's root and its destination:

```goose
fn longest(a: u8[:], b: u8[:]) -> u8[:] { if a.len >= b.len { a } else { b } }

var outer: u8[>..] = [];
var w = outer[..];
{
    var inner: u8[>..] = [];
    format(inner, "inner text");
    w = longest(outer, inner);     // error: storing a reference rooted at inner,
}                                  //        which does not outlive the destination (§9.2)
```

A slice `T[:]` lets a function accept a range from any array kind without
copying its elements. For example, `split` returns slices into its input, and
a dictionary keyed by `u8[:]` stores views of strings rather than copies.

### Nested data stays inline

There is no single array type. Instead there is a family of array types that
differ only in how their size can change. Every member is laid out as
`[metadata][elements...]`, inline and packed, never as a pointer to a separate
block of elements:

| Type | What it is |
|---|---|
| `T[k]` | fixed size, known at compile time |
| `T[]`, `T[varint]` | sized at construction, frozen after; a fixed or variable-width length |
| `T[..k]`, `T[..]` | capacity inline; grows and shrinks within it |
| `T[>..]` | **grow-only**: the most commonly used kind; references into it stay valid |
| `T[>..<]` | **grow-shrink**: stacks, queues, heaps |

Strings are `u8` arrays: `u8[>..]` is a builder, `u8[]` a finished string
stored inline in whatever holds it, `u8[..16]` a small string inside a struct,
`u8[:]` a view. A struct may contain variable-size parts, which are stored
inline in declaration order, so a record is a sequence of bytes with no
indirection in it:

```goose
struct Item  { sku: u8[varint], qty: varint, cents: varint }
struct Order { id: varint, customer: u8[varint], items: Item[varint] }

var book: Order[>..] = [];
book.push(Order { id: 1001, customer: "alice",
                  items: [Item { sku: "SKU-441", qty: 2, cents: 1999 },
                          Item { sku: "SKU-7", qty: 1, cents: 500 }] });
```

That order is **29 bytes and 0 allocations**. As C++ `std::string` +
`std::vector<Item>` it is 160 bytes and 1 allocation, and as Rust `String` +
`Vec<Item>` it is 153 bytes and 4 allocations. An entire order book is a single
array, so reading it streams through the cache. The trade-off is that an array
of variable-size elements is sequential: you can iterate it but not index it
(unless you keep a second array of references into it as an index).

### Enums in two sizes

Algebraic data types are the only form of dynamic polymorphism; there is no
inheritance and there are no vtables. Every ADT can be stored in two ways,
chosen at the point of use. Fixed mode (`Shape`) stores a tag plus room for
the largest payload, so values can be indexed and overwritten. Variable mode
(`Shape..`) gives each value exactly the size of its variant. An array of
such values becomes sequential and a value never changes variant, but in
exchange you may take references *into* a payload:

```goose
enum Shape { Circle { r: f64 }, Rect { w: f64, h: f64 }, Dot }

var packed: Shape..[>..] = [];                 // 9, 17 and 1 bytes, not 17 each
packed.push(Shape.Circle { r: 1.0 });
packed.push(Shape.Rect { w: 2.0, h: 3.0 });
packed.push(Shape.Dot);
for s in packed {
    match s { Rect &r => { r.w += 1.0; }, _ => {} }   // edits the payload in place, inside the array
}
```

*Case functions* provide another way to dispatch on a variant: define one
overload per variant. Calls dispatch on the tag through a jump table, and the
compiler checks that the overloads cover every variant:

```goose
fn area(s: Shape.Circle) -> f64 { 3.14159 * s.r * s.r }
fn area(s: Shape.Rect) -> f64   { s.w * s.h }
fn area(s: Shape.Dot) -> f64    { 0.0 }

for s in packed { print(s, " area ", area(s)); }
```

### Links narrower than pointers

A `T&` is a machine address: it takes eight bytes and never dangles. A
*relative reference* is the same link stored as a narrow offset. A `T&<u32>`
is measured from the field itself to a target in the same array, so the
structure is position independent. A `T&<u32 in pool>` is measured from the
base of a named pool, so other arrays can link into the pool. `T&<u32>?` uses
offset 0 as null. Here is a binary search tree in one grow-only array, with
12-byte nodes:

```goose
struct Node { key: i32, left: Node&<u32>?, right: Node&<u32>? }   // 12 bytes, links included

fn insert(pool: Node[>..]&, key: i32) {
    if pool.len == 0 { pool.push(Node { key: key }); return; }
    var cur .= pool[0];                             // .= binds a reference; = would copy the node
    loop {
        if key == cur.key { return; }
        let next = if key < cur.key { cur.left } else { cur.right };
        if next { cur .= next; continue; }          // narrowed by `if`: next is a Node&
        if key < cur.key { cur.left .= pool.push(Node { key: key }); }
        else             { cur.right .= pool.push(Node { key: key }); }
        return;
    }
}
```

References are transparent (there is no `*` or `->`). `.=` binds or retargets
a reference, and `Node?` is a nullable reference that `if`, `guard` and
`assert` narrow. The insert is one push and one store, and the push cannot
invalidate `cur`. When lifetimes are not nested, the standard library's
[`slot_pool<T>`](docs/stdlib.md#slot_pool) pairs a grow-only `items` array
with a freelist. `alloc_ref` reuses a free slot or
pushes a new one, and `free` returns a slot to the pool. Since a slot's memory
is never actually freed, a stale slot reads a *different value of the correct
type* rather than corrupting memory.

[`slice_pool<T>`](docs/stdlib.md#slice_pool) provides contiguous runs with
allocation, free and resize operations. The language features `reusable` and
`reusable[]` are **deprecated** in favor of these pool types. They remain
available for existing code and the [remaining migration gaps](docs/design/root_structs.md#separate-follow-up-reusable-pools-in-the-stdlib);
removal is a later step.

### Saving and loading data as bytes

```goose
var image: u8[>..] = tree.to_bytes();           // a framed byte image of the whole array
var loaded, ok = from_bytes<Node[>..]>(image);  // verified before it becomes a value
image[image.len - 3] = 200;                     // tamper with a link ...
var bad, bok = from_bytes<Node[>..]>(image);    // ... and it is false and an empty array
```

The tree's links are self-relative, so the tree means the same thing wherever
it is stored. Saving it writes its bytes and loading it reads them back, with
no serializer, no schema and no pointer fixups. `from_bytes` checks the
framing, every tag, every length and every link before the bytes become a
value, so a corrupt or hostile file makes it return `false`, never a wild
reference.

### In-place construction

The copy-free construction guarantee
([spec §4.3](docs/goose_spec.md#43-the-in-place-construction-guarantee)) says a
constructed value is always built at its final location, which is passed down
through calls. A function returning a grow-only array by value writes its
elements directly into the caller's variable, or into a field of the record
being built inside another array, so out-parameters are rarely needed.

```goose
words.push(str("word", i));                    // formatted straight into the new element
let evens = xs.filter() { it % 2 == 0 };       // built straight into `evens`: no temporary
book.push(Order { id: 1001, customer: "alice", items: parse_items("SKU-441:2:1999;SKU-7:1:500") });
```

### Returning errors across calls

```goose
struct User { name: u8[..16], age: i32 }

fn load(text: u8[:]) -> User[>..], u8[] {
    var users: User[>..] = [];
    each_split(text, '\n') { users.push(parse_user(it)); };
    return users, "";
}

fn parse_user(line: u8[:]) -> User {              // returns a User: no Result, no error parameter
    let comma = find(line, ",");
    guard comma >= 0 else { return [], str("expected name,age: ", line) from load; }
    let age, ok = parse_int(line[comma + 1..]);
    guard ok else { return [], str("bad age: ", line) from load; }
    let name = trim(line[..comma]);
    return User { name: name, age: age as i32 };
}
```

`return E from f` returns `E` as the result of the innermost active call of
`f`, however many frames up that call is. Every function in between keeps its
plain signature. The construct is checked statically: every call of
`parse_user` must lie inside a `load` call, so nothing can go uncaught at
runtime. It is implemented as a hidden discriminant checked in each frame
rather than as an unwinder, and the message is built directly where `load`'s
caller wants it. The parsers in the samples use it for every syntax error.

### Generics and function blocks

```goose
fn twice(x) { x + x }                              // an untyped parameter is a generic one

fn each_pair<T, F>(xs: T[:]) {                     // F is a function value: a compile-time entity
    for i in 0..xs.len - 1 { F(xs[i], xs[i + 1]); }
}

fn first_gap(xs: i64[:]) -> i64 {
    each_pair(xs) { a, b => if b - a > 1 { return a; } };   // returns from first_gap, not each_pair
    return -1;
}

let evens = xs.filter() { it % 2 == 0 };
let total = fold(xs, 0) { acc, x => acc + x };
sort(xs) { a, b => a > b };
```

Everything is monomorphized. Type arguments are inferred from argument types;
type parameters that do not appear in those types can be supplied explicitly.
Function values are passed as generic parameters. Every call of a function
value is direct and can be inlined, function values cannot escape, and there
are no closure objects or function pointers, so a higher-order function
compiles to exactly the loop it looks like. A block may `return` from its
lexically enclosing function, and nested functions can use the enclosing
function's locals.

### Threads with no shared memory

```goose
thread_fn worker() {                                // a separate program with its own memory
    loop {
        let job = qget<Job>();                      // blocks on the typed queue for Job
        guard job.n >= 0 else { break; }            // -1 means stop
        qput(Result { n: job.n, digits: count_digits(job.n) });
    }
}

for i in n { ids.push(thread_spawn(worker)); }
```

There is no shared mutable memory. A `thread_fn` and everything it calls is
compiled as its own program with its own data stacks and its own copies of the
globals. Values are passed between threads through typed queues, one per
type, and must be *flat*, with no references at any depth. Passing them is
cheap because a flat Goose value is contiguous: a job or a result can carry
real data, such as pixels, and passing it is a single `memcpy`.

A failed check or `abort` in a worker started with `thread_spawn_contained`
ends only that worker. Its message goes to whoever waits for it, not to
stderr, so a supervisor can log it and start another:

```goose
var why: u8[>..] = [];
while !thread_wait(thread_spawn_contained(serve, attempt), why) {
    log(why);                                       // "assert failed (serve.goose:12)"
    why.clear();
    attempt++;
}
```

The first `thread_wait(id, msg)` for a worker takes the message; a caller
that doesn't ask for it loses it.

### Compiling to and calling C

```goose
extern fn hypot(x: f64, y: f64) -> f64;             // straight from libm
extern fn crc32_bytes(s: const u8[:]) -> u32;       // a slice crosses as { data, len }
extern fn stats_of(xs: i32[:], out: Stats&);        // a struct filled through a pointer
```

An `extern fn` binds a Goose signature to a C symbol. The `math` and `os`
modules use this interface. Only types with supported C representations may
cross the boundary; unsupported signatures are rejected at the declaration.
The compiler emits one C file for the whole program. The bundled TinyCC
backend can compile and run that C inside the Goose compiler's process.

### Where the speed comes from

Much of the speed comes from the memory model: no heap allocation or
per-object teardown, contiguous data, narrow links, and enums sized for the
variant they contain. Every index is bounds-checked, and the compiler removes
checks it can prove unnecessary. An `assert` on a slice length often lets the
compiler remove the remaining checks in a kernel, so that the kernel can be
vectorized. `--bce-lines` reports the checks that remain. `checkfree fn`
rejects a kernel if any bounds check remains in it; index types let graph
edges keep the validation done while the graph was built.
Benchmark measurements use whole-process wall-clock time, including teardown.

| Geometric mean over 16 benchmarks | vs idiomatic C++ | vs hand-optimized C++ | vs best safe Rust |
|---|---:|---:|---:|
| speed, MSVC backend | 3.51x | 1.24x | 1.13x |
| speed, clang backend | 3.54x | 1.26x | 1.19x |
| peak memory | 1.95x less | 1.32x less | 1.25x less |

The [summary](bench/summary.md) explains the gains and losses;
[results.md](bench/results.md) has every measurement, and
[design.md](bench/design.md) explains what the suite tests.

### Limitations

* You have to think about where data lives: who owns it, and how long its
  scope lasts. Usually the owner is the function that builds the data, which
  needs no extra work; when it is not, use a `slot_pool` or `slice_pool`.
* Recursive functions cannot keep growable data across a recursive call.
  Scratch data must end before the call, and data that outlives the call is
  passed in as a pool.
* Arrays of variable-size elements can be iterated but not indexed (unless
  you keep an index of references beside them). A fixed-mode enum cannot be
  pointed into, and a variable-mode one cannot be overwritten. You make this
  choice per container.
* There are no escaping closures, no function pointers and no dynamic
  dispatch beyond ADT tags, and only whole-program compilation is supported.
* A slot that was returned to a pool but is still referenced
  reads whatever its next owner put there. That is a logic bug, but never
  memory corruption.

[Tutorial §18](docs/tutorial.md#18-limitations) is the full list.

## Install a release

Prebuilt compilers for Windows (x64), Linux (x64) and macOS (Apple silicon
and Intel) are on the [releases page](https://github.com/aardappel/goose/releases),
with the graphics, audio, ui and physics packages compiled in. Unpack one
anywhere and put its directory on PATH: the compiler finds the standard
library, TinyCC's runtime and the packages beside itself, and keeps what it
builds under `~/.goose` (`GOOSE_HOME`). The archive also holds these docs, the
samples and the VS Code extension.

Each release also has `SHA256SUMS`, the SHA-256 of every archive. In the
directory an archive was downloaded to, `sha256sum -c --ignore-missing
SHA256SUMS` checks it (on macOS, `shasum -a 256` in place of `sha256sum`); on
Windows, `Get-FileHash` prints the hash to compare with the archive's line.

Running a program in-process (`goose file.goose`) needs nothing else on
Windows. On Linux it needs the C library's headers (`libc6-dev`, or
`glibc-devel`); on macOS, the SDK of the Xcode command line tools
(`xcode-select --install`). `goose build` also needs a C compiler: Visual
Studio 2022 or later, or clang, on Windows; gcc or clang elsewhere. The Linux
compiler needs glibc 2.35 or later (Ubuntu 22.04, Debian 12), and the macOS
compiler needs macOS 13.3 or later. macOS keeps a downloaded archive's files
from running until `xattr -dr com.apple.quarantine` is run on the unpacked
directory.

On macOS, a recent release is also on Homebrew: `brew install goose-lang`.

## Build and run

You need CMake 3.27 or later, a C++20 compiler (MSVC, clang or gcc) and Python
3 for the test and sample runners. TinyCC, which the in-process backend is
built from, is part of the tree. The graphics, audio, ui and physics
modules are packages in repositories of their own
([goose_gfx](https://github.com/aardappel/goose_gfx) and
[goose_physics](https://github.com/aardappel/goose_physics);
`docs/design/packages.md`). `-DGOOSE_BUILTIN_LIBS=all` fetches them with git
at configure time, at the pinned tags, and compiles them into the compiler,
so programs that use them run with nothing else installed. Without that
option the compiler is built on its own, and the first time a program
imports one of these packages, the package is built into `~/.goose`, which
needs git, cmake and a C compiler.

```bash
git clone https://github.com/aardappel/goose
cd goose
cmake -B build -DCMAKE_BUILD_TYPE=Release -DGOOSE_BUILTIN_LIBS=all
cmake --build build --config Release
```

`GOOSE_BUILTIN_LIBS` can also name some of the packages (`physics`, or
`gfx`, which includes `audio` and `ui` too). On
Linux, SDL needs the X11 or Wayland development packages
([`third_party/SDL/docs/README-linux.md`](https://github.com/libsdl-org/SDL/blob/main/docs/README-linux.md));
without them the build leaves the `gfx` module out and says what to install.

The runner scripts prefer `build/Release`, then `build/RelWithDebInfo`, then
`build`, then `build/Debug`. Pass `--exe` to select a specific compiler; use an
explicit Debug executable when testing with compiler assertions enabled.
The compiler is `build/goose` (`build/Release/goose.exe` with the Visual Studio
generator), and it finds the standard library in the source tree it was built
from. On Windows 10 version 1903 and later, its embedded manifest selects a
UTF-8 process code page so compiler paths do not depend on the system locale.
Earlier Windows versions retain their legacy code page. Generated native
executables retain their own process settings.

Run a program directly from source, in-process, with no C compiler and no
build step (`goose run` is the explicit form of the same command):

```bash
build/goose samples/01_tour.goose
```

Or build an executable, which is written beside the source. The compiler
finds a C compiler on the machine (`goose toolchain` shows which one) and
links the generated C with the runtime and any native modules the program
uses, including graphics. Programs that use threads must be built this way,
since TinyCC cannot place thread-local storage.

```bash
build/goose build samples/01_tour.goose && samples/01_tour
build/goose build samples/27_gfx_cube.goose && samples/27_gfx_cube
```

`goose check` only typechecks. `--debug` turns on the overflow, range and
tag checks, each of which names its source line when it fails, and
`--bce-lines` reports the bounds checks that remain on each line. Every
resizable value lives on a data stack of 2 GB of reserved address space,
committed as it is used, and `--stack-reserve 16G` changes that size.
[The command line](docs/command_line.md) describes every command and
option, including how to write the C for a build system or a C host of your
own (`goose -o tour.c tour.goose`).

A program with C of its own lists that C in a sidecar file beside the
source, `foo.build` beside `foo.goose`: `c_sources = ["impl.c"];`. Both
forms build that C, so an `extern fn` can call it either way. A program uses
a library by writing `import name from "source";` in its root file. The
source is a directory (`"./lib"`), or a git repository at a tag or commit
(`"owner/repo@v1"` on GitHub, `"host/owner/repo@ref"`), which is fetched
into `~/.goose` and built there once per C compiler
([packages](docs/packages.md)).

A program using `audio` plays procedural mono/stereo PCM through SDL3 without
opening a graphics window. See the [audio reference](docs/stdlib.md#audio).

The test suite and the samples run on Windows, macOS and Linux:

```bash
python test/run_tests.py
python samples/run_samples.py
```

For editing, the [VS Code extension](vscode/README.md) gives syntax
highlighting, the compiler's language server (`goose lsp`: errors as you
type, hover, go to definition, completion, rename, symbols) and one-key runs
through the JIT:

```bash
code --install-extension vscode/goose-language.vsix
```

Other editors can run `goose lsp` themselves; [editors](docs/editors.md)
has the configuration for Neovim, Helix and Emacs.

## Documentation

* [Documentation index](docs/index.md): the map of everything below, and
  the root of the documentation site built from these files
  ([how](docs/site/README.md)).
* [Tutorial](docs/tutorial.md): the friendly introduction, by example. Read
  this first.
* [Language reference](docs/reference.md): every feature, topic by topic,
  with a compiling example for each. It covers the whole language and is
  written to be read.
* [Language specification](docs/goose_spec.md): the exact rules, when you want
  to know why something did not compile.
* [Samples](samples/README.md): thirty-one complete programs in reading
  order, from a tour of the language to a JSON parser, a threaded Mandelbrot, a
  file tree built from two pools, a spinning cube on the GPU, thousands of
  boxes raining into a heap and a to-do list in windows of widgets.
* [Standard library](docs/stdlib.md): fourteen modules, all written in readable
  Goose under `stdlib/`. They include `gfx` for graphics on SDL3's GPU API ([how
  it is built](https://github.com/aardappel/goose_gfx/blob/main/docs/gfx.md))
  and `physics` for rigid body physics on Box3D ([how it is
  built](https://github.com/aardappel/goose_physics/blob/main/docs/physics.md)).
  The `ui` module provides fonts, [text rendering and game
  HUDs](docs/stdlib.md#text-rendering-and-game-huds). It also provides windows
  and widgets on Nuklear, drawn through gfx ([how it is
  built](https://github.com/aardappel/goose_gfx/blob/main/docs/ui.md)).
* [The command line](docs/command_line.md): every command and option of
  `goose`, from running and building to writing the C yourself, the
  formatter and the language server.
* [Building programs and using packages](docs/packages.md): libraries from
  git repositories or directories, a program's own C, and how to make a
  package of your own.
* [Benchmarks](bench/summary.md): the numbers, with the
  [full results](bench/results.md) and the [design](bench/design.md) behind them.
* [Implementation notes](docs/implementation.md): how the compiler works, pass
  by pass, and [how it is tested](docs/testing.md).

## Status

Goose is new. What exists today is a whole-program compiler of about thirty
thousand lines of C++, the specification, the standard library, the samples,
and a test suite that CI runs on Windows, macOS and Linux with an extra
sanitizer job. These are deliberately out of scope for now: moves for
resizable values, more than one resizable per struct, labeled `break`,
namespace privacy, and more OS/library access. Open items are tracked in the
[specification's Appendix B](docs/goose_spec.md#appendix-b-todo--open-items).

## License

Goose is licensed under the [Apache License, Version 2.0](LICENSE).

## Authors

**Wouter van Oortmerssen**: Language Design, Compiler Design, Coding standards.
[home](https://strlen.com/) page, [twitter](https://x.com/wvo).

**Claude Fable**: Compiler implementation, Benchmarking, Sample & Doc writing.

## History & Use of AI

This repo was produced almost entirely with AI, from a human language design.
I had designed Goose several years ago, and had started to implement it,
but running a game startup (which is built on another programming language of mine,
[Lobster](https://strlen.com/lobster/)) there was no time to finish it.
Which was sad, because I knew Goose could do things other languages can't,
and it should exist.

I had not expected AI to help with this until Fable came out. I thought it
might be capable enough to do a good job.
I made it essentially clone the style and structure of my other recent compiler
(Lobster), which is why if you look at the code, it looks rather similar to that.
My initial design had left lots of things unspecified, and lots of back and forth
with Fable made me decide on all of those, and it is now a better language for it.

It is also an experiment in using AI to implement a new language, rather than
reproduce an existing one.

You may wonder why I had it work in C++, if clearly I could have used any
language, like Rust, or my own Lobster, or.. Goose itself (that may still happen).
With Fable, it was my observation that it is almost equally capable in any
language, and the strong guardrails of Rust or other languages are not as pressing
as they once were.
Since the compiler emits C, you likely already need to have a C/C++ compiler around,
so sticking inside one ecosystem would seem to simplify deployment and adoption.
I've also integrated libtcc and who knows what other C libraries in the future.
And, like I said, to have the compiler code mimic my existing Lobster compiler seemed
fun, at least I can read it like it is my own.
