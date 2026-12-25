#include "optim/transform/ir_edit.h"

bool cir_edit_replace_uses(CirFunction *function, CirValue *from,
						   CirValue *to) {
	if(from == NULL || to == NULL || from == to) {
		return false;
	}
	bool changed = false;
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->a == from) {
				inst->a = to;
				changed = true;
			}
			if(inst->b == from) {
				inst->b = to;
				changed = true;
			}
			if(inst->op == CIR_CALL) {
				dq_foreach(inst->args, k) {
					if(dq_at(inst->args, k) == from) {
						dq_at(inst->args, k) = to;
						changed = true;
					}
				}
			}
		}
	}
	return changed;
}

void cir_edit_erase_inst(CirBlock *block, size_t index) {
	size_t count = dq_len(block->insts);
	for(size_t i = index; i + 1 < count; ++i) {
		dq_at(block->insts, i) = dq_at(block->insts, i + 1);
	}
	(void)dq_pop_back(block->insts);
}
