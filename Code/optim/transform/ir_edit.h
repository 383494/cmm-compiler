#pragma once

#include "ir/cir.h"

#include <stdbool.h>
#include <stddef.h>

bool cir_edit_replace_uses(CirFunction *function, CirValue *from,
						   CirValue *to);
void cir_edit_insert_inst(CirBlock *block, size_t index, CirInst *inst);
void cir_edit_free_inst_aux(CirInst *inst);
void cir_edit_erase_inst(CirBlock *block, size_t index);
bool cir_edit_phi_remove_incoming(CirBlock *block, CirBlock *pred);
