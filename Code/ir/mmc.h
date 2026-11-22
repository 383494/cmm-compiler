#pragma once

#include "ir/cir.h"

#include <stdbool.h>
#include <stdio.h>

// Emit the MMC IR from CIR.
bool cir_emit_mmc(FILE *out, const CirModule *module);
