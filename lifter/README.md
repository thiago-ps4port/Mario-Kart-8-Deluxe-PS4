# The lifter

Translates the ARM64 code of Switch modules to C. It is TotK Recomp's `recomp/` folder at commit `a08476d1`
(github.com/valentderah/totk-pc-recomp, MIT, see `LICENSE`), itself in part from LAS Recomp. The comments in the files
keep their paths: `recomp/` is this folder, `runtime/` is NX2Jaguar's `runtime/`.

`nx2j lift` (`nx2jaguar/lift.py`) calls `gen.py`. Changed here:

- `gen.py`: the import path, and the folder whose sources are part of the key a chunk is reused by.
- `hostmem.py`: new, for Linux. TotK Recomp's reads the free memory on Windows only, and without it `gen.py` starts one
  worker for every CPU, about 1.3 GiB each.
- `waits.py`: new. A loop that waits for another thread to write reads memory again on every pass; without it the C
  compiler may read once and go round for ever (`tests/test_waits.py`).
- `check_content.py`: only the mark that `gen.py` writes into its output.
- `lifter.py`, `patches.py`: two comments lost an address of a game.

Its patch tables for one game are left out. `gen.py` needs Python's `numpy` and `lz4`.
