#include "optim/passes/passes.h"

#include "optim/transform/ir_edit.h"
#include "optim/transform/value.h"

#include <stdint.h>

bool cir_pass_algebraic(CirModule *module, CirFunction *function) {
	bool changed = false;
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op != CIR_BIN || inst->type == NULL ||
			   inst->type->kind != TY_INT) {
				continue;
			}
			int32_t lhs = 0;
			int32_t rhs = 0;
			bool left_const = cir_value_const_int(inst->a, &lhs);
			bool right_const = cir_value_const_int(inst->b, &rhs);
			CirValue *replacement = NULL;
			switch(inst->bin) {
			case CIR_ADD:
				if(right_const && rhs == 0) {
					replacement = inst->a;
				} else if(left_const && lhs == 0) {
					replacement = inst->b;
				}
				break;
			case CIR_SUB:
				if(right_const && rhs == 0) {
					replacement = inst->a;
				} else if(inst->a == inst->b) {
					replacement =
						cir_value_int_constant(module, inst->type, 0);
				}
				break;
			case CIR_MUL:
				if((right_const && rhs == 0) ||
				   (left_const && lhs == 0)) {
					replacement =
						cir_value_int_constant(module, inst->type, 0);
				} else if(right_const && rhs == 1) {
					replacement = inst->a;
				} else if(left_const && lhs == 1) {
					replacement = inst->b;
				}
				break;
			case CIR_DIV:
				if(right_const && rhs == 1) {
					replacement = inst->a;
				}
				break;
			}
			if(replacement != NULL &&
			   cir_edit_replace_uses(function, inst->result, replacement)) {
				changed = true;
			}
		}
	}
	return changed;
}
