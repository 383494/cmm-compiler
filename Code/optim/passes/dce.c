#include "optim/passes/passes.h"

#include "optim/transform/ir_edit.h"

#include <stdbool.h>
#include <stdlib.h>

static bool is_root(const CirInst *inst) {
	switch(inst->op) {
	case CIR_PHI:
	case CIR_BIN:
	case CIR_GEP:
	case CIR_LOAD:
	case CIR_ALLOCA:
		return false;
	default:
		return true;
	}
}

static void mark_operand(const CirValue *value, const size_t *def_idx,
						 unsigned value_limit, bool *live, size_t *work,
						 size_t *top) {
	if(value == NULL || value->id > value_limit) {
		return;
	}
	size_t idx = def_idx[value->id];
	if(idx != (size_t)-1 && !live[idx]) {
		live[idx] = true;
		work[(*top)++] = idx;
	}
}

bool cir_pass_dce(const CirModule *module, CirFunction *function) {
	if(module == NULL || function == NULL) {
		return false;
	}
	size_t total_insts = 0;
	dq_foreach(function->blocks, bi) {
		CirBlock *block = dq_at(function->blocks, bi);
		total_insts += dq_len(block->insts);
	}
	if(total_insts == 0) {
		return false;
	}
	unsigned value_limit = module->next_value;
	size_t *def_idx = malloc(((size_t)value_limit + 1) * sizeof *def_idx);
	CirInst **insts = malloc(total_insts * sizeof *insts);
	bool *live = calloc(total_insts, sizeof *live);
	size_t *work = malloc(total_insts * sizeof *work);
	if(def_idx == NULL || insts == NULL || live == NULL || work == NULL) {
		abort();
	}
	for(size_t i = 0; i <= value_limit; ++i) {
		def_idx[i] = (size_t)-1;
	}

	size_t top = 0;
	size_t flat = 0;
	dq_foreach(function->blocks, bi) {
		CirBlock *block = dq_at(function->blocks, bi);
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			insts[flat] = inst;
			if(inst->result != NULL && inst->result->id <= value_limit) {
				def_idx[inst->result->id] = flat;
			}
			if(is_root(inst)) {
				live[flat] = true;
				work[top++] = flat;
			}
			++flat;
		}
	}

	while(top > 0) {
		size_t idx = work[--top];
		CirInst *inst = insts[idx];
		switch(inst->op) {
		case CIR_ALLOCA:
		case CIR_BR:
			break;
		case CIR_LOAD:
		case CIR_RET:
			mark_operand(inst->a, def_idx, value_limit, live, work, &top);
			break;
		case CIR_STORE:
		case CIR_COPY:
		case CIR_BIN:
		case CIR_CONDBR:
		case CIR_GEP:
			mark_operand(inst->a, def_idx, value_limit, live, work, &top);
			mark_operand(inst->b, def_idx, value_limit, live, work, &top);
			break;
		case CIR_CALL:
			dq_foreach(inst->args, k) {
				mark_operand(dq_at(inst->args, k), def_idx, value_limit, live, work, &top);
			}
			break;
		case CIR_PHI:
			dq_foreach(inst->phi.values, k) {
				mark_operand(dq_at(inst->phi.values, k), def_idx, value_limit, live, work, &top);
			}
			break;
		}
	}

	bool changed = false;
	flat = 0;
	dq_foreach(function->blocks, bi) {
		CirBlock *block = dq_at(function->blocks, bi);
		size_t count = dq_len(block->insts);
		size_t base = flat;
		flat += count;
		for(size_t j = count; j > 0; --j) {
			if(!live[base + j - 1]) {
				cir_edit_erase_inst(block, j - 1);
				changed = true;
			}
		}
	}

	free(work);
	free(live);
	free(insts);
	free(def_idx);
	return changed;
}
