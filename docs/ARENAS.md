# Design: arenas

*Status: implemented, December 2026.*

This note designs arenas (spec §4.4), the last deferred part of milestone 2,
and answers open question 6 of the implementation plan: how the collector
treats arena contents, whether arena pointers can be stored in GC objects,
and what checking an arena access costs.

## What the spec asks for

```c
Arena *arena = arena_create(1024);
defer arena_destroy(arena);

Player *p = new(arena) Player;
int scratch[] = new(arena) int[256];
```

- `new(arena) T` and `new(arena) T[n]` allocate from the arena. Allocations
  are zeroed and count against the memory limit.
- `arena_reset` and `arena_destroy` invalidate every allocation made from the
  arena. Pointers and slices into it stay valid *values*, but reading or
  writing through them throws an `error`.

The plan (§4.1) assumed this needs a generation number in every arena
pointer, checked on every access. It doesn't.

## The key observation

Every pointer and slice is already an object reference plus an offset:
a pointer is `{obj, off}` and a slice `{obj, off, len}`, where `obj` is an
`ec_Dyn` (`src/vm/object.h`). Every read or write through one already checks
the offset against the object's *current* length, because a dynamic array
can shrink under a pointer into it (`LDH`/`STH` and `COPY` in
`src/vm/execute.inc`, `deref` in `src/vm/vm.c`, `ptr_slot` and
`string_join` in `src/vm/stdlib.c`, `struct_slots` in `src/api/embed.c`).

So if arena memory lives in ordinary `ec_Dyn` objects, invalidating it is
just setting their length to 0. Every existing check then throws, with no
new opcode, no new pointer layout and **no cost on the access path**.

## Design

### Chunks

An arena allocates from **chunks**. A chunk is an ordinary `ec_Dyn` with a
fixed capacity whose length grows as allocations are bumped into it. Each
chunk holds elements of one layout (one type), so the collector traces it
exactly as it traces any other `ec_Dyn`: through its element layout, up to
its length.

- `new(arena) T` takes one element from the arena's current chunk for T's
  layout, creating a chunk if there is none or it is full.
- `new(arena) T[n]` takes n consecutive elements the same way. An allocation
  larger than a chunk gets a chunk of its own.
- The result is an ordinary pointer `{chunk, off}` or slice
  `{chunk, off, n}`. Nothing downstream knows it came from an arena.
- Allocations are zeroed when they are made, including zero values that are
  not all-zero bits (enums, nested dynamic arrays), as `new` does today.

A program that allocates many types from one arena has one partly filled
chunk per type. That is the price of keeping the collector unchanged.

### The arena object

A new heap object kind, `OBJ_ARENA`, holds the list of chunks, the current
chunk for each layout, a list of spare buffers, and a destroyed flag. The
collector marks every chunk of a live arena.

`Arena` is a built-in opaque type, like a host handle type: scripts hold
`Arena *` values and cannot dereference them. `arena_create`,
`arena_reset` and `arena_destroy` are library functions.

### Reset and destroy

`arena_reset(a)`:

1. sets the length of every chunk to 0 and marks it dead (a flag in the
   object header, read only on the error path to word the message);
2. detaches each chunk's buffer and keeps it in the arena's spare list;
3. forgets the chunks.

Later allocations get **new** chunk objects, which reuse the spare buffers.
A stale pointer still refers to its old, empty chunk, so it can never see
new data. A loop that resets an arena each iteration allocates only small
chunk headers, which the collector frees once no stale pointer refers to
them.

`arena_destroy(a)` does the same, frees the buffers instead of keeping
them, and marks the arena destroyed. Using a destroyed arena (allocating,
resetting or destroying it again) throws an `error`, as using a closed
resource does.

An arena that is never destroyed is collected like any object once nothing
refers to it. Its chunks live on while pointers into them exist, so
forgetting `arena_destroy` leaks nothing; the memory is just released later.

### Errors

A stale access reports what happened instead of the dynamic-array wording:

```
error: arena memory was used after arena_reset or arena_destroy
```

### Garbage collection (open question 6)

- **The collector traces arena contents.** Chunks are traced through their
  layouts, so arena memory may hold strings, dynamic arrays and pointers to
  GC objects, and they stay alive.
- **GC objects may hold arena pointers.** They are ordinary references to
  chunk objects. After a reset they refer to empty chunks, and using them
  throws.
- **Access costs nothing extra.** The existing length check does the work.

What arenas buy is not faster tracing. It is cheap allocation (a bump into a
chunk), far fewer heap objects for the collector to track and sweep (one
per chunk, not one per allocation), and memory that is released at a point
the script chooses.

### Memory limit

A chunk's whole buffer counts against `memory_limit` from the moment it is
allocated, and so do spare buffers kept by `arena_reset`. `arena_destroy`
releases them at once.

### `arena_create`'s argument

`Arena *arena_create(int chunk_bytes)` sets the size of each chunk's buffer
(rounded up to whole 8-byte slots). 0 picks a default of 4 KiB; a negative
size throws. It is a tuning hint: allocations larger than a chunk still
succeed.

## Not included

- **Arena dynamic arrays.** A dynamic array grows by reallocating its buffer,
  which an arena cannot do. A struct allocated in an arena may still contain
  a dynamic array; the array itself is GC memory.
- **Strings in arenas.** Strings are immutable and shared, and stay GC
  memory.
- **A host API for arenas.** The spec says hosts "can create arenas per
  script execution". Nothing needs it yet: a script can create and reset its
  own arena per call. It can be added later (`ec_push_arena`, and `Arena *`
  as a type that crosses the API) without changing anything here. Remove
  that bullet from spec §4.4 until then.

## Fix needed first: REPL display of stale memory

The REPL's value display (`src/vm/show.c`) reads through slices and pointers
without checking the object's length. This is an existing bug:

```
>>> int a[..];
>>> array_push(a, 1); array_push(a, 2);
>>> int s[] = a[0:2];
>>> array_clear(a);
>>> s
{1, 2} : int[]
```

Today it shows elements that no longer exist. With arenas it would read a
detached buffer, so fix it first: show a stale slice or pointer as
`<no longer exists>`.

## Implementation steps

1. Fix the REPL display of stale slices and pointers, with a test.
2. Parser: accept `new(expr) T` and `new(expr) T[n]` (it rejects them now,
   `src/front/parser.c:784`).
3. Checker: the built-in `Arena` type; `arena_create`, `arena_reset`,
   `arena_destroy`; the arena expression in `new` must be `Arena *`.
4. VM: `OBJ_ARENA` with collector support; `NEWA` and `NEWAARR` opcodes
   (or an arena operand on `NEWBOX` and `NEWARR`); chunks, spare buffers and
   the dead flag; the stale-arena error message at every length check.
5. Tests: allocation and zeroing, stale pointers and slices after reset and
   destroy (load, store, `copy`, `string_join`, `parse_int`, passing a stale
   pointer to a native), arena memory holding GC references under
   `gc_stress`, memory-limit accounting, destroyed-arena errors, and
   `ec_to_struct` on a stale pointer.
6. Benchmark `new` against `new(arena)` with a reset per iteration, and add
   the result to `bench/README.md`.
7. Documentation: spec §4.4 (answer the open question, drop the host
   bullet), `docs/GUIDE.md`, `docs/STDLIB.md`, and the plan.

## Decisions

Approved as proposed:

1. Chunks per type, so the collector is unchanged. The alternative, mixed
   chunks with a per-allocation layout table, saves memory for programs that
   allocate many types from one arena, at the cost of new tracing code.
2. Reset creates new chunk objects and reuses only their buffers, so stale
   pointers can never see new data.
3. Destroying an arena twice throws rather than doing nothing.
4. No host API for arenas yet.

## Implementation notes

- `OBJ_ARENA` and the chunk functions are in `src/vm/object.c`; the
  collector marks an arena's chunks (`src/vm/gc.c`). A chunk's buffer is
  exactly `capacity × element size` slots, so a spare buffer is reused only
  by a chunk of the same size. `arena_reset` frees the spares the previous
  reset kept but nothing reused, so spares never pile up.
- `new(arena)` compiles to one instruction, `ANEW`. The arena functions are
  ordinary library functions (`src/vm/stdlib.c`).
- `arena_reset` and `arena_destroy` never allocate: the arena reserves room
  for its spare buffers whenever it adds a chunk.
- Every length check that can see a dead chunk reports the arena message;
  the `for` loop over a slice goes through the same checks.

## Results

`bench/alloc/` builds a 500-node list and a 256-element scratch array per
frame for 4,000 frames, once with `new` and once from an arena reset each
frame. Measured as in [`bench/README.md`](../bench/README.md) (i7-1260P,
WSL2, GCC 13.3 `-O3`), best of 5 runs:

| Benchmark | Time |
| --- | --- |
| `alloc/new` | 0.363 s |
| `alloc/arena` | 0.175 s |

The arena version is 2.1 times faster. The collector still traces the arena's
memory, since the nodes hold pointers; the gain comes from bump allocation and
from having one heap object per chunk instead of one per node.
