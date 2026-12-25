#include "optim/passes/passes.h"

#include "optim/analysis/cfg.h"
#include "optim/transform/cfg_edit.h"
#include "optim/transform/ir_edit.h"

#include <stdbool.h>
#include <stdlib.h>

bool cir_pass_ssa_unreachable(CirModule *module, CirFunction *function) {
	if(module == NULL || function == NULL || !module->ssa) {
		return false;
	}
	CirCfg *cfg = cir_cfg_build(function);
	size_t count = dq_len(function->blocks);
	CirBlock **removed = calloc(count > 0 ? count : 1, sizeof *removed);
	if(removed == NULL) {
		abort();
	}
	size_t removed_count = 0;
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		if(!cir_cfg_reachable(cfg, block)) {
			removed[removed_count++] = block;
		}
	}
	bool changed = false;
	if(removed_count > 0) {
		dq_foreach(function->blocks, i) {
			CirBlock *block = dq_at(function->blocks, i);
			for(size_t r = 0; r < removed_count; ++r) {
				cir_edit_phi_remove_incoming(block, removed[r]);
			}
		}
		for(size_t i = count; i > 0; --i) {
			CirBlock *block = dq_at(function->blocks, i - 1);
			if(!cir_cfg_reachable(cfg, block)) {
				cir_edit_release_block_insts(block);
				cir_edit_erase_block(function, i - 1);
				changed = true;
			}
		}
	}
	free(removed);
	cir_cfg_free(cfg);
	return changed;
}
