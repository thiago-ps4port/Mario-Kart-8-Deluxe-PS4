# The lifted code as one library

`game_full.so` holds every lifted module of a project with its function tables. On the PS4, `ps4/elf_loader.c` loads it
into direct memory (`ps4/full_library.c`); the Linux executable links the lifted objects directly instead.

```sh
nx2j library ps4            # build/library/ps4/game_full.so   (FreeBSD target, OpenOrbis headers)
nx2j library host --check   # build/library/host/game_full.so  (Linux: the same code with -mno-sse4a), then tested
bash library/check_fma.sh   # ff_fma.c against the host's FMA instruction, and its speed
```

The numbers below are from one program of 27.3 million ARM instructions in 379,619 functions (three modules).

## Flags

Every unit gets `-march=btver2 -O1 -fno-strict-aliasing -fPIC -fno-plt -ffunction-sections -DFF_FULL_NO_FNPROF
-fomit-frame-pointer -fno-asynchronous-unwind-tables -fno-unwind-tables`; the chunks also `-include full_prelude.h`
and `-fvisibility=hidden`. The tables keep default visibility, so their symbols are exported. The link is `ld.lld
-shared -z separate-code -z max-page-size=0x4000 -z now --hash-style=sysv`.

- `-fno-strict-aliasing`: the lifted code reads guest memory and the registers in `Cpu` through differently typed
  pointers.
- `-fno-plt`: imports are called with `call *sym@GOTPCREL(%rip)`, so the library has no PLT and only GLOB_DAT
  relocations for them.
- `FF_FULL_NO_FNPROF` turns the profiling hook the lifter puts into every function into nothing. This took 5 to 9% off
  the code.
- No unwind tables: the runtime is C, and `kern_backtrace` walks the guest's frame chain, not the host's.

An object is kept while the hash of its command, compiler, source and every header it read stays the same.

`build/library/order.txt`, when it exists, is the link order of hot functions, one `f_<address>` a line, hottest first.
`tools/hle/hot_order.py` writes it from `perf report --sort sym`. Together at the start of the code, the functions a
frame runs share pages. Only the layout changes.

The order in which a frame first enters the functions, taken from a trace of its instructions, with the rest of a
profile after it, is better: in one game a simulated 32 KiB instruction cache missed 12% less than without an order and
a table of 32 pages 42% less, while the hottest first alone missed 4% and 42% more. Either way a frame's code all but fits
into the eight 2 MiB pages that the PS4's CPU remembers.

The report (`build/library/<target>/report.txt`) covers segments, relocations, functions per module and imports. The
command fails when the library breaks a rule of the loader (thread-local data, text relocations, initializers, other
relocation types), imports a name that `ps4/full_library.c` does not provide, lacks functions of the lift, or is larger
than the address window the PS4 app reserves.

The program above gives 408 MiB of code and reserves 426 MiB of direct memory. A full build took 16 minutes with 14
jobs on 20 threads.

## Why one library

`rt_dispatch_init` (`runtime/dispatch.c`) stores each host function as a 32-bit offset from one anchor, so all lifted
code must lie within 4 GiB. Separate libraries would lie wherever the kernel puts them. No module calls another
directly, so splitting would gain nothing either.

## Double fma

`runtime/simd_fp.h` lowers the double FMADD family, FMLA `.2d`, FRECPS and FRSQRTS to `__builtin_elementwise_fma`. The
Jaguar has no FMA instruction, so clang would turn each lane into a call of libm's `fma`, an integer emulation on the
PS4. Float FMA never calls out; `simd_fp.h` computes it inline in double precision.

`full_prelude.h` redefines the builtin by operand type: `ff_fma` for a `double`, `ff_fma2` for both lanes of a vector in
one call. `ff_fma.c` is correctly rounded. Its fast path covers round-to-nearest where nothing intermediate is
subnormal or overflows: Dekker's exact product, TwoSum, a round-to-odd step and one addition (Boldo and Melquiond,
2008). Everything else goes to `fma_slow.c` (musl's integer method), which honours the MXCSR rounding mode, DAZ and FTZ.
Two FTZ corrections make it match the FMA instruction bit for bit.

`check_fma.sh [millions]` compares `ff_fma`, both lanes of `ff_fma2` and `ff_fmaf` with the host's VFMADD in every
rounding mode, with and without DAZ and FTZ: 1,025,362,944 double and 576,281,216 float inputs without a mismatch
(`check_fma.sh 4`). Time per call on fast-path operands, on a 4.8 GHz desktop CPU, median of three runs:

| fma | throughput, ns | latency, ns |
| --- | --- | --- |
| `ff_fma` | 5.2 | 9.5 |
| `ff_fma2`, per lane | 2.9 | |
| `fma_slow.c`, built for btver2 | 7.6 | 12.8 |
| OpenOrbis's `fma` | 12.7 | 15.4 |
| glibc's generic `fma` | 8.7 | 12.7 |
| VFMADD instruction | 1.2 | 2.5 |

The script also runs the float vectors of `simd_fp.h` against VFMADD and compares the results of all floating-point
operations with and without `RT_FPCR_DEFAULT` (`test_fpcr.c`, `[lift] fpcr` in docs/PROFILE.md). `test_lanes.c` holds
the lane operations `simd.h` does with SSE4.1 (`sl_gen`, `sl_vec`) against the loop over the lanes that defines them.

## Native routines, direct PLT calls, indirect branches

`tools/hle/hle_scan.py` runs before the compile. It reads the function starts of the lift and the module images, and
hashes each function's code with everything masked out that a relocation or another layout changes. `tools/hle/hle_db.json`
maps such signatures to *kinds* (`hle/hle_kinds.h`: memmove, memset, memcmp, strlen, ...). A function with a known
signature is a **native site**, and so is a thunk or PLT stub that ends in one. A PLT stub whose GOT word holds a lifted
function is a **PLT site**. The scanner writes one header a unit into `build/library/hle/` (only when its text changes),
`table.c` with the sites the runtime switches, `sites.json` and `report.txt`.

`full_prelude.h` turns `FN_ENTER(address)`, the first statement of every lifted function, into that function's line of
its unit's header:

- nothing for most functions;
- for a native site, a test of the site's byte and a tail call of `ff_hle_<kind>` (`hle/hle_native.c`: SSE2, reads that
  never cross into a page the guest does not touch);
- for a PLT site, a test of the byte and of the GOT word and a tail call of the target.

It also sends `rt_dispatch(c)`, at every indirect branch, to the library's `ff_dispatch`. That finds the function in a
table of 4096 words, one load, and calls the runtime's `rt_dispatch` for one that is not there, which puts it there
(`runtime/hle_abi.h`, `FfDispatch`). A lookup at each branch site gave the host's branch prediction a history for each,
but 60 bytes for each too; a frame runs through megabytes of code, and the Jaguar has 32 KB of instruction cache.

`runtime/hle_ctl.c` (interface `runtime/hle_abi.h`) switches the sites on after every hook and reroute. The settings are
`hle_native`, `hle_plt` and `hle_dispatch`, all `on` by default, changeable while running, or `FF_HLE_NATIVE`,
`FF_HLE_PLT` and `FF_HLE_DISPATCH` in the environment. A function the runtime reroutes keeps its site off.

Per call through a PLT stub on a desktop CPU, sites off
and on: `memmove` of 200 bytes 10.3 and 3.1 ns, `memset` of 64 bytes 9.7 and 2.0 ns, `strlen` of 64 bytes 6.5 and 4.0
ns. A whole frame took 4.3% less time on the busiest guest thread.

A program linked with another SDK version: run `hle_scan.py` with `--learn memcpy=memmove,memset=memset,...` once, with
the names its SDK exports. That adds their signatures to the database. Then run `nx2j library host --check`, and keep only
the kinds that pass. One that differs from its kind in some cases, as a `memcpy` that copies upwards does, goes into
`hle/sdk_native.c` in the form below and leaves those cases to the lift.

### An engine's or a game's own routines

Profiles of a game show functions of its engine or its own that are worth the same. `engines/<engine>/native.c` holds
those of an engine, the C file that `[lift] native` in `game.toml` names those of one game. `hle/hle_file.h` has the
macros: a routine is written beside its signature, and beside it `HLE_CASE`, which makes random cases for the test. The
scanner makes every function with that code a site, as for the routines above; here the signature also covers the
floating-point constants the function loads. A new one, step by step:

1. Find the function in a profile, and read its code.
2. `hle_scan.py --lift <build>/lifted --images <build>/images --signature <address>` prints its hash and its words.
3. Write `HLE_NATIVE(kind, "hash", words)` and `HLE_CASE(kind)`. The routine may return 0 for a case it does not want (a
   NaN, a rounding mode): the lifted function runs then, on what the routine left. A routine that uses addresses of
   the program's data is an `HLE_NATIVE_AT`, with the second hash of step 2, which covers those addresses. None may read
   the program's code, which the PS4 app leaves in its file until something looks at it (`ff_hle_by_u16` in
   `hle/hle_file.h` tells what the scanner found out about comparison functions).
4. `nx2j library host --check` compares both: the results, the callee-saved registers and every byte of the area. It
   prints what both take on these cases.

Few instructions are not always little time. A level or a filter that fades out in silence ends in subnormal numbers,
where each operation costs a hundred cycles and more. A routine for one computes with those as integers, in units of
2^-149, and still gives the same bits.

## Checks

`nx2j library <target> --check` loads the library on Linux through `ps4/elf_loader.c` (`test_full_load.c`), with stand-ins
for the PS4's memory calls that enforce its write-then-execute rule and 16 KiB alignment. Every import is a trap. It
compares each module's table with `ff_full_modules` and the lift, and checks that guest starts ascend inside their module
and host pointers fall inside the code. No guest code runs.

For the host library it also looks for SSE4a instructions, which Intel CPUs lack, and runs `hle/test_hle.c`: for every
native site, the lifted function and the native routine on the same random cases (overlaps, page ends, every alignment),
comparing the result and every byte of a 256 KiB area that ends at an inaccessible page. Routines of an engine's or a
game's file bring their own cases, half-way ones included: after a routine that leaves a case to the lift, the lifted
function runs and must get to the same result.

## Interface

- `ff_full_abi` (1), `ff_full_module_count`, `nx_game_id`, the project's `game.id`, and `nx_lift_id`, the ID in the
  `lift.json` of the code it was made from.
- `int ff_full_modules(RtModule *out, int max)`: the modules in layout order, ready for `rt_dispatch_init`.
- `<module>_fn_addrs`, `<module>_fn_ptrs` and `<module>_fn_count` for each module.
- `ff_full_hle_sites`, `ff_full_hle_kind_name` and `ff_full_dispatch` (`runtime/hle_abi.h`).

Everything else is hidden. The imports are the runtime's: `rt_dispatch`, `rt_svc`, `rt_udf`, `rt_brk`, `rt_ticks`,
`rt_fpcr_rmode` and `rt_spin_gate`, as far as the program needs them.
