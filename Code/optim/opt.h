#pragma once

#include "ir/cir.h"

void cir_optimize(CirModule *module);
void cir_out_of_ssa(CirModule *module);
