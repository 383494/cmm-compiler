#include "optim/passes/passes.h"

#include "optim/transform/ir_edit.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

static bool scalar_type(const Type *type) {
	return type != NULL &&
		   (type->kind == TY_INT || type->kind == TY_FLOAT ||
			type->kind == TY_PTR);
}

static bool is_tracked_slot(const CirValue *value, const bool *candidate,
							const bool *escaped) {
	return value != NULL && candidate[value->id] && !escaped[value->id];
}

static void note_escape(const CirValue *value, const bool *candidate,
						bool *escaped) {
	if(value != NULL && candidate[value->id]) {
		escaped[value->id] = true;
	}
}

bool cir_pass_localmem(const CirModule *module, CirFunction *function) {
	unsigned max_id = module->next_value;
	size_t slots = (size_t)max_id + 1;
	bool *candidate = calloc(slots, sizeof *candidate);
	bool *escaped = calloc(slots, sizeof *escaped);
	bool *has_load = calloc(slots, sizeof *has_load);
	bool *dead_store = calloc(slots, sizeof *dead_store);
	CirValue **known = calloc(slots, sizeof *known);
	if(candidate == NULL || escaped == NULL || has_load == NULL ||
	   dead_store == NULL || known == NULL) {
		abort();
	}

	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op == CIR_ALLOCA && scalar_type(inst->type) &&
			   inst->result != NULL) {
				candidate[inst->result->id] = true;
			}
		}
	}

	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op == CIR_LOAD && is_tracked_slot(inst->a, candidate, escaped)) {
				continue;
			}
			if(inst->op == CIR_STORE && is_tracked_slot(inst->a, candidate, escaped)) {
				note_escape(inst->b, candidate, escaped);
				continue;
			}
			note_escape(inst->a, candidate, escaped);
			note_escape(inst->b, candidate, escaped);
			if(inst->op == CIR_CALL) {
				dq_foreach(inst->args, k) {
					note_escape(dq_at(inst->args, k), candidate, escaped);
				}
			}
		}
	}

	bool changed = false;
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		memset(known, 0, slots * sizeof *known);
		size_t j = 0;
		while(j < dq_len(block->insts)) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op == CIR_STORE &&
			   is_tracked_slot(inst->a, candidate, escaped)) {
				known[inst->a->id] = inst->b;
				++j;
				continue;
			}
			if(inst->op == CIR_LOAD &&
			   is_tracked_slot(inst->a, candidate, escaped) &&
			   inst->result != NULL && known[inst->a->id] != NULL) {
				CirValue *replacement = known[inst->a->id];
				cir_edit_replace_uses(function, inst->result, replacement);
				for(size_t k = 0; k < slots; ++k) {
					if(known[k] == inst->result) {
						known[k] = replacement;
					}
				}
				cir_edit_erase_inst(block, j);
				changed = true;
				continue;
			}
			++j;
		}
	}

	// Recompute load presence after forwarding; any tracked scalar alloca with
	// no remaining loads has unobservable stores.
	memset(has_load, 0, slots * sizeof *has_load);
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op == CIR_LOAD &&
			   is_tracked_slot(inst->a, candidate, escaped)) {
				has_load[inst->a->id] = true;
			}
		}
	}
	for(size_t id = 0; id < slots; ++id) {
		dead_store[id] = candidate[id] && !escaped[id] && !has_load[id];
	}
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		size_t j = dq_len(block->insts);
		while(j > 0) {
			--j;
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op == CIR_STORE && inst->a != NULL &&
			   dead_store[inst->a->id]) {
				cir_edit_erase_inst(block, j);
				changed = true;
			}
		}
	}

	free(known);
	free(dead_store);
	free(has_load);
	free(escaped);
	free(candidate);
	return changed;
}
