#include "optim/opt.h"

#include "optim/passes/passes.h"

#include <stdbool.h>
#include <stddef.h>

#define CIR_OPT_FIXPOINT_LIMIT 64u

void cir_optimize(CirModule *module) {
	if(module == NULL || module->opt_level == 0) {
		return;
	}
	// O2 currently shares the O1 cleanup schedule; SSA passes are not
	// implemented yet.
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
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
}
