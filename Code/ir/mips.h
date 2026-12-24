#pragma once

#include "ir/cir.h"

#include <stdbool.h>
#include <stdio.h>

// Emit MIPS32 assembly from CIR for the SPIM simulator.
bool cir_emit_mips(FILE *out, const CirModule *module);
