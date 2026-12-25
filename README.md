This is a compiler for C-- language (cmm).

Usage:

```sh
make
./Code/parser [-O0|-O1|-O2] [-b|--backend mmc|llvm|mips] source.cmm [output.ir]
```

The default backend is MIPS. `-b mips` emits MIPS32 assembly for SPIM
(`spim -file output.s`). `-b mmc` emits MMC IR and `-b llvm` emits textual
LLVM IR. `-O1` runs local CIR cleanup including block-local CSE; `-O2`
additionally promotes scalar locals to SSA with `mem2reg`, runs dominance-
scoped CSE and interprocedural integer constant propagation, and lowers SSA
back to memory for MMC/MIPS. LLVM output retains SSA `phi` instructions.

MMC IR can be executed by `simulator` tools.
