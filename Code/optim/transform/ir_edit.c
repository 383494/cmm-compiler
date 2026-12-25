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
			} else if(inst->op == CIR_PHI) {
				dq_foreach(inst->phi.values, k) {
					if(dq_at(inst->phi.values, k) == from) {
						dq_at(inst->phi.values, k) = to;
						changed = true;
					}
				}
			}
		}
	}
	return changed;
}

void cir_edit_free_inst_aux(CirInst *inst) {
	if(inst == NULL) {
		return;
	}
	if(inst->op == CIR_CALL) {
		dq_free_handle(inst->args);
	} else if(inst->op == CIR_PHI) {
		dq_free_handle(inst->phi.values);
		dq_free_handle(inst->phi.blocks);
	}
}

void cir_edit_insert_inst(CirBlock *block, size_t index, CirInst *inst) {
	size_t count = dq_len(block->insts);
	if(index > count) {
		index = count;
	}
	dq_push_back_handle(block->insts, NULL);
	for(size_t i = count; i > index; --i) {
		dq_at(block->insts, i) = dq_at(block->insts, i - 1);
	}
	dq_at(block->insts, index) = inst;
}

void cir_edit_erase_inst(CirBlock *block, size_t index) {
	CirInst *removed = dq_at(block->insts, index);
	cir_edit_free_inst_aux(removed);
	size_t count = dq_len(block->insts);
	for(size_t i = index; i + 1 < count; ++i) {
		dq_at(block->insts, i) = dq_at(block->insts, i + 1);
	}
	(void)dq_pop_back(block->insts);
}

bool cir_edit_phi_remove_incoming(CirBlock *block, CirBlock *pred) {
	if(block == NULL || pred == NULL) {
		return false;
	}
	bool changed = false;
	dq_foreach(block->insts, i) {
		CirInst *inst = dq_at(block->insts, i);
		if(inst->op != CIR_PHI) {
			continue;
		}
		size_t count = dq_len(inst->phi.values);
		if(dq_len(inst->phi.blocks) < count) {
			count = dq_len(inst->phi.blocks);
		}
		size_t kept = 0;
		for(size_t j = 0; j < count; ++j) {
			if(dq_at(inst->phi.blocks, j) == pred) {
				changed = true;
				continue;
			}
			if(kept != j) {
				dq_at(inst->phi.blocks, kept) =
					dq_at(inst->phi.blocks, j);
				dq_at(inst->phi.values, kept) =
					dq_at(inst->phi.values, j);
			}
			++kept;
		}
		while(dq_len(inst->phi.values) > kept) {
			(void)dq_pop_back(inst->phi.values);
		}
		while(dq_len(inst->phi.blocks) > kept) {
			(void)dq_pop_back(inst->phi.blocks);
		}
	}
	return changed;
}
