This is a compiler for C-- language (cmm).

Usage:

```sh
make
./Code/parser [-O0|-O1|-O2] [-i|--input mmc|cmm] [-b|--backend mmc|llvm|mips] input [output]
```

By default the compiler accepts MMC IR (`-i mmc`), runs `-O2` optimization,
and emits optimized MMC IR (`-b mmc`). Pass `-i cmm` to compile C-- source.
`-b mips` emits MIPS32 assembly for SPIM (`spim -file output.s`), `-b llvm`
emits textual LLVM IR, and `-O0` disables optimization. `-O1` runs local CIR
cleanup including block-local CSE; `-O2` additionally promotes scalar locals
to SSA with `mem2reg`, runs dominance-scoped CSE and interprocedural integer
constant propagation, and lowers SSA back to memory for MMC/MIPS. LLVM output
retains SSA `phi` instructions.

MMC IR can be executed by `simulator` tools.
