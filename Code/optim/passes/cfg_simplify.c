#include "optim/passes/passes.h"

#include "optim/analysis/cfg.h"
#include "optim/transform/cfg_edit.h"

static bool fold_equal_condbr(CirFunction *function) {
	bool changed = false;
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		if(dq_empty(block->insts)) {
			continue;
		}
		CirInst *term = dq_back(block->insts);
		if(term->op != CIR_CONDBR || term->true_block != term->false_block) {
			continue;
		}
		CirBlock *target = term->true_block;
		cir_edit_make_branch(block, target);
		changed = true;
	}
	return changed;
}

// Follows an unconditional trampoline chain. Returns the final target, or
// NULL when the chain contains a cycle.
static CirBlock *thread_target(CirFunction *function, CirBlock *target) {
	if(target == NULL) {
		return NULL;
	}
	size_t limit = dq_len(function->blocks);
	for(size_t steps = 0; steps <= limit; ++steps) {
		if(target == function->entry || dq_len(target->insts) != 1) {
			return target;
		}
		CirInst *only = dq_front(target->insts);
		if(only->op != CIR_BR || only->true_block == NULL) {
			return target;
		}
		target = only->true_block;
	}
	return NULL;
}

static bool thread_branches(CirFunction *function) {
	bool changed = false;
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		if(dq_empty(block->insts)) {
			continue;
		}
		CirInst *term = dq_back(block->insts);
		if(term->op == CIR_BR) {
			CirBlock *resolved =
				thread_target(function, term->true_block);
			if(resolved != NULL && resolved != term->true_block &&
			   resolved != function->entry) {
				cir_edit_set_true_target(term, resolved);
				changed = true;
			}
		} else if(term->op == CIR_CONDBR) {
			CirBlock *resolved_true =
				thread_target(function, term->true_block);
			if(resolved_true != NULL &&
			   resolved_true != term->true_block &&
			   resolved_true != function->entry) {
				cir_edit_set_true_target(term, resolved_true);
				changed = true;
			}
			CirBlock *resolved_false =
				thread_target(function, term->false_block);
			if(resolved_false != NULL &&
			   resolved_false != term->false_block &&
			   resolved_false != function->entry) {
				cir_edit_set_false_target(term, resolved_false);
				changed = true;
			}
		}
	}
	return changed;
}

static bool remove_unreachable(CirFunction *function) {
	CirCfg *cfg = cir_cfg_build(function);
	bool changed = false;
	size_t index = dq_len(function->blocks);
	while(index > 0) {
		--index;
		CirBlock *block = dq_at(function->blocks, index);
		if(!cir_cfg_reachable(cfg, block)) {
			cir_edit_release_block_insts(block);
			cir_edit_erase_block(function, index);
			changed = true;
		}
	}
	cir_cfg_free(cfg);
	return changed;
}

static bool merge_single_predecessor_blocks(CirFunction *function) {
	bool changed = false;
	for(;;) {
		CirCfg *cfg = cir_cfg_build(function);
		bool merged = false;
		dq_foreach(function->blocks, i) {
			CirBlock *block = dq_at(function->blocks, i);
			if(block == function->entry) {
				continue;
			}
			if(cir_cfg_incoming_count(cfg, block) != 1) {
				continue;
			}
			const CirCfgEdge *edge =
				cir_cfg_incoming_edge(cfg, block, 0);
			if(edge == NULL || edge->from == NULL ||
			   edge->from == block || dq_empty(edge->from->insts)) {
				continue;
			}
			CirBlock *predecessor = edge->from;
			CirInst *term = dq_back(predecessor->insts);
			if(term->op != CIR_BR || term->true_block != block) {
				continue;
			}
			cir_edit_merge_block_into(predecessor, block);
			cir_edit_erase_block(function, i);
			merged = true;
			changed = true;
			break;
		}
		cir_cfg_free(cfg);
		if(!merged) {
			break;
		}
	}
	return changed;
}

bool cir_pass_simplifycfg(CirFunction *function) {
	bool changed = false;
	if(fold_equal_condbr(function)) {
		changed = true;
	}
	if(thread_branches(function)) {
		changed = true;
	}
	if(remove_unreachable(function)) {
		changed = true;
	}
	if(merge_single_predecessor_blocks(function)) {
		changed = true;
	}
	return changed;
}
