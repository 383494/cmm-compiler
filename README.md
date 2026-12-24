This is a compiler for C-- language (cmm).

Usage:

```sh
make
./Code/parser [-O0|-O1|-O2] [-b|--backend mmc|llvm|mips] source.cmm [output.ir]
```

The default backend is MIPS. `-b mips` emits MIPS32 assembly for SPIM
(`spim -file output.s`). `-b mmc` emits MMC IR and `-b llvm` emits textual
LLVM IR. The `-O` levels are accepted and stored for future CIR optimization
passes.

MMC IR can be executed by `simulator` tools.
