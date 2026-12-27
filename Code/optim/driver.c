#include "optim/opt.h"

#include "optim/passes/passes.h"

#include <stdbool.h>
#include <stddef.h>

#define CIR_OPT_FIXPOINT_LIMIT 64u

static void cleanup_fixpoint(CirModule *module, CirFunction *function) {
	bool changed = false;
	unsigned iteration = 0;
	do {
		changed = false;
		if(cir_pass_constfold(module, function)) {
			changed = true;
		}
		if(cir_pass_algebraic(module, function)) {
			changed = true;
		}
		if(cir_pass_cse(module, function)) {
			changed = true;
		}
		if(cir_pass_localmem(module, function)) {
			changed = true;
		}
		if(cir_pass_simplifycfg(function)) {
			changed = true;
		}
		if(cir_pass_dce(module, function)) {
			changed = true;
		}
		++iteration;
	} while(changed && iteration < CIR_OPT_FIXPOINT_LIMIT);
}

static bool ssa_cleanup_fixpoint(CirModule *module,
								 CirFunction *function) {
	bool changed = false;
	bool any = false;
	unsigned iteration = 0;
	do {
		changed = false;
		if(cir_pass_constfold(module, function)) {
			changed = true;
		}
		if(cir_pass_ssa_unreachable(module, function)) {
			changed = true;
		}
		if(cir_pass_algebraic(module, function)) {
			changed = true;
		}
		if(cir_pass_cse(module, function)) {
			changed = true;
		}
		if(cir_pass_dce(module, function)) {
			changed = true;
		}
		any = any || changed;
		++iteration;
	} while(changed && iteration < CIR_OPT_FIXPOINT_LIMIT);
	return any;
}

void cir_optimize(CirModule *module) {
	if(module == NULL || module->opt_level == 0) {
		return;
	}
	module->ssa = false;
	dq_foreach(module->functions, i) {
		cleanup_fixpoint(module, dq_at(module->functions, i));
	}
	if(module->opt_level >= 2) {
		dq_foreach(module->functions, i) {
			(void)cir_pass_mem2reg(module,
								   dq_at(module->functions, i));
		}
		module->ssa = true;
		dq_foreach(module->functions, i) {
			(void)ssa_cleanup_fixpoint(module,
									   dq_at(module->functions, i));
		}
		for(unsigned iteration = 0;
			iteration < CIR_OPT_FIXPOINT_LIMIT;
			++iteration) {
			bool changed = cir_pass_interconstprop(module);
			dq_foreach(module->functions, i) {
				if(ssa_cleanup_fixpoint(module,
										dq_at(module->functions, i))) {
					changed = true;
				}
			}
			if(!changed) {
				break;
			}
		}
	}
}

void cir_out_of_ssa(CirModule *module) {
	if(module == NULL || !module->ssa) {
		return;
	}
	dq_foreach(module->functions, i) {
		(void)cir_pass_out_of_ssa(module, dq_at(module->functions, i));
	}
	module->ssa = false;
	dq_foreach(module->functions, i) {
		cleanup_fixpoint(module, dq_at(module->functions, i));
	}
}
