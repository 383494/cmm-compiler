#include "optim/analysis/uses.h"

static void adjust_operand(int *uses, const CirValue *value, int delta) {
	if(value != NULL) {
		uses[value->id] += delta;
	}
}

void cir_uses_adjust_inst(int *uses, const CirInst *inst, int delta) {
	switch(inst->op) {
	case CIR_ALLOCA:
	case CIR_BR:
		break;
	case CIR_LOAD:
		adjust_operand(uses, inst->a, delta);
		break;
	case CIR_STORE:
	case CIR_COPY:
	case CIR_BIN:
	case CIR_CONDBR:
		adjust_operand(uses, inst->a, delta);
		adjust_operand(uses, inst->b, delta);
		break;
	case CIR_GEP:
		adjust_operand(uses, inst->a, delta);
		adjust_operand(uses, inst->b, delta);
		break;
	case CIR_CALL:
		dq_foreach(inst->args, i) {
			adjust_operand(uses, dq_at(inst->args, i), delta);
		}
		break;
	case CIR_PHI:
		dq_foreach(inst->phi.values, i) {
			adjust_operand(uses, dq_at(inst->phi.values, i), delta);
		}
		break;
	case CIR_RET:
		adjust_operand(uses, inst->a, delta);
		break;
	}
}

void cir_uses_count(const CirFunction *function, int *uses) {
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		dq_foreach(block->insts, j) {
			cir_uses_adjust_inst(uses, dq_at(block->insts, j), 1);
		}
	}
}
