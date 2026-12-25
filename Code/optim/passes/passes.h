#pragma once

#include "ir/cir.h"

#include <stdbool.h>

bool cir_pass_constfold(CirModule *module, CirFunction *function);
bool cir_pass_localmem(const CirModule *module, CirFunction *function);
bool cir_pass_algebraic(CirModule *module, CirFunction *function);
bool cir_pass_simplifycfg(CirFunction *function);
bool cir_pass_dce(const CirModule *module, CirFunction *function);
bool cir_pass_cse(CirModule *module, CirFunction *function);
bool cir_pass_mem2reg(CirModule *module, CirFunction *function);
bool cir_pass_out_of_ssa(CirModule *module, CirFunction *function);
bool cir_pass_interconstprop(CirModule *module);
bool cir_pass_ssa_unreachable(CirModule *module, CirFunction *function);
