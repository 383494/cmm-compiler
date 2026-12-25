#include "optim/passes/passes.h"

#include "optim/analysis/uses.h"
#include "optim/transform/ir_edit.h"

#include <stdlib.h>

static bool removable(const CirInst *inst, const int *uses) {
	if(inst->result == NULL) {
		return false;
	}
	switch(inst->op) {
	case CIR_PHI:
	case CIR_BIN:
	case CIR_GEP:
	case CIR_LOAD:
	case CIR_ALLOCA:
		return uses[inst->result->id] == 0;
	default:
		return false;
	}
}

bool cir_pass_dce(const CirModule *module, CirFunction *function) {
	int *uses = calloc((size_t)module->next_value + 1, sizeof *uses);
	if(uses == NULL) {
		abort();
	}
	cir_uses_count(function, uses);
	bool changed = false;
	size_t block_count = dq_len(function->blocks);
	for(size_t bi = block_count; bi > 0; --bi) {
		CirBlock *block = dq_at(function->blocks, bi - 1);
		size_t count = dq_len(block->insts);
		for(size_t j = count; j > 0; --j) {
			CirInst *inst = dq_at(block->insts, j - 1);
			if(!removable(inst, uses)) {
				continue;
			}
			cir_uses_adjust_inst(uses, inst, -1);
			cir_edit_erase_inst(block, j - 1);
			changed = true;
		}
	}
	free(uses);
	return changed;
}
