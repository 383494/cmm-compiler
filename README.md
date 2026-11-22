This is a compiler for C-- language (cmm).

Usage:

```sh
make
./Code/parser [-O0|-O1|-O2] [-b|--backend mmc|llvm] source.cmm [output.ir]
```

The default backend is MMC. `-b llvm` emits textual LLVM IR. The `-O` levels
are accepted and stored for future CIR optimization passes.

MMC IR can be executed by `simulator` tools.
