#pragma once

#include "ir/cir.h"

#include <stddef.h>

void cir_edit_make_branch(CirBlock *block, CirBlock *target);
void cir_edit_set_true_target(CirInst *term, CirBlock *target);
void cir_edit_set_false_target(CirInst *term, CirBlock *target);

void cir_edit_erase_block(CirFunction *function, size_t index);
void cir_edit_release_block_insts(CirBlock *block);
void cir_edit_merge_block_into(CirBlock *predecessor, CirBlock *block);
