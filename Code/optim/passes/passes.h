#pragma once

#include "ir/cir.h"

#include <stdbool.h>

bool cir_pass_constfold(CirModule *module, CirFunction *function);
bool cir_pass_localmem(const CirModule *module, CirFunction *function);
bool cir_pass_algebraic(CirModule *module, CirFunction *function);
bool cir_pass_simplifycfg(CirFunction *function);
bool cir_pass_dce(const CirModule *module, CirFunction *function);
