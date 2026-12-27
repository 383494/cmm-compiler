#include "optim/passes/passes.h"

#include "optim/transform/cfg_edit.h"
#include "optim/transform/ir_edit.h"
#include "optim/transform/value.h"

#include <stdint.h>

static bool fold_int_bin(CirBinOp op, int32_t lhs, int32_t rhs,
						 int32_t *result) {
	uint32_t left = (uint32_t)lhs;
	uint32_t right = (uint32_t)rhs;
	uint32_t bits = 0;
	switch(op) {
	case CIR_ADD:
		bits = left + right;
		break;
	case CIR_SUB:
		bits = left - right;
		break;
	case CIR_MUL:
		bits = left * right;
		break;
	case CIR_DIV:
		// CIR integer division truncates toward zero, like C.
		if(rhs == 0 || (lhs == INT32_MIN && rhs == -1)) {
			return false;
		}
		*result = lhs / rhs;
		return true;
	}
	*result = cir_value_bits_to_int32(bits);
	return true;
}

static bool eval_int_cmp(CirCmp cmp, int32_t lhs, int32_t rhs) {
	switch(cmp) {
	case CIR_EQ:
		return lhs == rhs;
	case CIR_NE:
		return lhs != rhs;
	case CIR_LT:
		return lhs < rhs;
	case CIR_LE:
		return lhs <= rhs;
	case CIR_GT:
		return lhs > rhs;
	case CIR_GE:
		return lhs >= rhs;
	}
	return false;
}

bool cir_pass_constfold(CirModule *module, CirFunction *function) {
	bool changed = false;
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op == CIR_BIN && inst->type != NULL &&
			   inst->type->kind == TY_INT) {
				int32_t lhs = 0;
				int32_t rhs = 0;
				if(!cir_value_const_int(inst->a, &lhs) ||
				   !cir_value_const_int(inst->b, &rhs)) {
					continue;
				}
				int32_t result = 0;
				if(!fold_int_bin(inst->bin, lhs, rhs, &result)) {
					continue;
				}
				CirValue *constant =
					cir_value_int_constant(module, inst->type, result);
				if(cir_edit_replace_uses(function, inst->result, constant)) {
					changed = true;
				}
			} else if(inst->op == CIR_PHI && module->ssa &&
					  inst->result != NULL) {
				CirValue *unique = NULL;
				bool trivial = true;
				dq_foreach(inst->phi.values, k) {
					CirValue *val = dq_at(inst->phi.values, k);
					if(val == inst->result) {
						continue;
					}
					if(unique == NULL) {
						unique = val;
					} else if(unique != val) {
						int32_t c1 = 0, c2 = 0;
						if(!(cir_value_const_int(unique, &c1) &&
							 cir_value_const_int(val, &c2) &&
							 c1 == c2)) {
							trivial = false;
							break;
						}
					}
				}
				if(trivial && unique != NULL) {
					if(cir_edit_replace_uses(function, inst->result, unique)) {
						changed = true;
					}
				}
			} else if(inst->op == CIR_CONDBR) {
				int32_t lhs = 0;
				int32_t rhs = 0;
				if(!cir_value_const_int(inst->a, &lhs) ||
				   !cir_value_const_int(inst->b, &rhs)) {
					continue;
				}
				CirBlock *target = eval_int_cmp(inst->cmp, lhs, rhs)
									   ? inst->true_block
									   : inst->false_block;
				if(module->ssa) {
					if(target != inst->true_block) {
						cir_edit_phi_remove_incoming(
							inst->true_block, block);
					}
					if(target != inst->false_block) {
						cir_edit_phi_remove_incoming(
							inst->false_block, block);
					}
				}
				cir_edit_make_branch(block, target);
				changed = true;
			}
		}
	}
	return changed;
}
