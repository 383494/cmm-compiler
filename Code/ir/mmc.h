#pragma once

#include "ir/cir.h"

#include <stdbool.h>
#include <stdio.h>

// Emit the MMC IR from CIR.
bool cir_emit_mmc(FILE *out, const CirModule *module);

// Parse MMC IR from `in` and translate it to CIR. Returns NULL after writing
// a diagnostic to `err` (which must not be NULL) on malformed or unsupported
// input.
CirModule *cir_parse_mmc(FILE *in, FILE *err);
