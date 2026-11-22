#pragma once

#include "ir/cir.h"

#include <stdbool.h>
#include <stdio.h>

// Emit textual LLVM IR from CIR.
bool cir_emit_llvm(FILE *out, const CirModule *module);
