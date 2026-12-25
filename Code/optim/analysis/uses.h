#pragma once

#include "ir/cir.h"

void cir_uses_count(const CirFunction *function, int *uses);
void cir_uses_adjust_inst(int *uses, const CirInst *inst, int delta);
