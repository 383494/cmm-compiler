#include "optim/passes/passes.h"

#include "optim/transform/cfg_edit.h"
#include "optim/transform/ir_edit.h"
#include "optim/transform/value.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
	CP_UNDEF,
	CP_CONST,
	CP_NAC,
} CpKind;

typedef struct {
	CpKind kind;
	int32_t value;
} CpValue;

typedef struct {
	const CirModule *module;
	CpValue *facts;     // indexed by CirValue.id, includes parameter facts
	CpValue *returns;   // indexed by function position
	bool *block_exec;   // indexed by CirBlock.id
	size_t function_count;
	unsigned value_limit;
	unsigned block_limit;
} CpContext;

static CpValue cp_undef(void) {
	return (CpValue){.kind = CP_UNDEF, .value = 0};
}

static CpValue cp_const(int32_t value) {
	return (CpValue){.kind = CP_CONST, .value = value};
}

static CpValue cp_nac(void) {
	return (CpValue){.kind = CP_NAC, .value = 0};
}

static bool cp_equal(CpValue lhs, CpValue rhs) {
	return lhs.kind == rhs.kind &&
		   (lhs.kind != CP_CONST || lhs.value == rhs.value);
}

static CpValue cp_meet(CpValue lhs, CpValue rhs) {
	if(lhs.kind == CP_UNDEF) {
		return rhs;
	}
	if(rhs.kind == CP_UNDEF) {
		return lhs;
	}
	if(lhs.kind == CP_NAC || rhs.kind == CP_NAC) {
		return cp_nac();
	}
	return lhs.value == rhs.value ? lhs : cp_nac();
}

static bool update_fact(CpValue *slot, CpValue value, bool *changed) {
	CpValue updated = cp_meet(*slot, value);
	if(cp_equal(updated, *slot)) {
		return false;
	}
	*slot = updated;
	*changed = true;
	return true;
}

static bool mark_block_exec(CpContext *ctx, const CirBlock *block,
							bool *changed) {
	if(block == NULL || block->id > ctx->block_limit) {
		return false;
	}
	if(!ctx->block_exec[block->id]) {
		ctx->block_exec[block->id] = true;
		*changed = true;
		return true;
	}
	return false;
}

static bool is_block_exec(const CpContext *ctx, const CirBlock *block) {
	return block != NULL && block->id <= ctx->block_limit &&
		   ctx->block_exec[block->id];
}

static CpValue value_fact(const CpContext *ctx, const CirValue *value) {
	if(value == NULL || value->id == 0 ||
	   value->id > ctx->value_limit || value->type == NULL ||
	   value->type->kind != TY_INT) {
		return cp_nac();
	}
	if(value->kind == CIR_VAL_CONST) {
		return cp_const(cir_value_bits_to_int32(value->bits));
	}
	if(value->kind == CIR_VAL_TEMP || value->kind == CIR_VAL_PARAM) {
		return ctx->facts[value->id];
	}
	return cp_nac();
}

static bool eval_cmp(CirCmp cmp, int32_t lhs, int32_t rhs) {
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

static bool edge_executable(const CpContext *ctx, const CirBlock *from,
							const CirBlock *to) {
	if(!is_block_exec(ctx, from) || dq_empty(from->insts)) {
		return false;
	}
	const CirInst *term = dq_back(from->insts);
	if(term->op == CIR_BR) {
		return term->true_block == to;
	}
	if(term->op == CIR_CONDBR) {
		CpValue lhs = value_fact(ctx, term->a);
		CpValue rhs = value_fact(ctx, term->b);
		if(lhs.kind == CP_CONST && rhs.kind == CP_CONST) {
			CirBlock *taken = eval_cmp(term->cmp, lhs.value, rhs.value)
								  ? term->true_block
								  : term->false_block;
			return taken == to;
		}
		if(lhs.kind == CP_NAC || rhs.kind == CP_NAC) {
			return term->true_block == to || term->false_block == to;
		}
		return false;
	}
	return false;
}

static CirFunction *find_function(const CirModule *module, const char *name) {
	if(module == NULL || name == NULL) {
		return NULL;
	}
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
		if(strcmp(function->name, name) == 0) {
			return function;
		}
	}
	return NULL;
}

static int function_index(const CirModule *module,
						  const CirFunction *target) {
	if(module == NULL || target == NULL) {
		return -1;
	}
	dq_foreach(module->functions, i) {
		if(dq_at(module->functions, i) == target) {
			return (int)i;
		}
	}
	return -1;
}

static CpValue eval_bin(const CpContext *ctx, const CirInst *inst) {
	if(inst->type == NULL || inst->type->kind != TY_INT) {
		return cp_nac();
	}
	CpValue lhs = value_fact(ctx, inst->a);
	CpValue rhs = value_fact(ctx, inst->b);
	if(inst->bin == CIR_MUL) {
		if((lhs.kind == CP_CONST && lhs.value == 0) ||
		   (rhs.kind == CP_CONST && rhs.value == 0)) {
			return cp_const(0);
		}
	}
	if(lhs.kind == CP_NAC || rhs.kind == CP_NAC) {
		return cp_nac();
	}
	if(lhs.kind == CP_UNDEF || rhs.kind == CP_UNDEF) {
		return cp_undef();
	}
	uint32_t left = (uint32_t)lhs.value;
	uint32_t right = (uint32_t)rhs.value;
	uint32_t bits = 0;
	switch(inst->bin) {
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
		if(rhs.value == 0 ||
		   (lhs.value == INT32_MIN && rhs.value == -1)) {
			return cp_nac();
		}
		return cp_const(lhs.value / rhs.value);
	}
	return cp_const(cir_value_bits_to_int32(bits));
}

static CpValue eval_phi(const CpContext *ctx, const CirBlock *block,
						const CirInst *inst) {
	CpValue result = cp_undef();
	size_t count = dq_len(inst->phi.values);
	if(dq_len(inst->phi.blocks) < count) {
		count = dq_len(inst->phi.blocks);
	}
	for(size_t i = 0; i < count; ++i) {
		CirBlock *pred = dq_at(inst->phi.blocks, i);
		if(!edge_executable(ctx, pred, block)) {
			continue;
		}
		CirValue *value = dq_at(inst->phi.values, i);
		CpValue incoming = value_fact(ctx, value);
		if(incoming.kind == CP_NAC) {
			return cp_nac();
		}
		result = cp_meet(result, incoming);
	}
	return result;
}

static CpValue eval_call(const CpContext *ctx, const CirInst *inst) {
	if(inst->callee == NULL) {
		return cp_nac();
	}
	if(inst->is_builtin) {
		if(strcmp(inst->callee, "write") == 0) {
			return cp_const(0);
		}
		return cp_nac();
	}
	CirFunction *callee = find_function(ctx->module, inst->callee);
	if(callee == NULL || callee->ret == NULL ||
	   callee->ret->kind != TY_INT) {
		return cp_nac();
	}
	int index = function_index(ctx->module, callee);
	if(index < 0 || (size_t)index >= ctx->function_count) {
		return cp_nac();
	}
	return ctx->returns[index];
}

static CpValue eval_inst(const CpContext *ctx, const CirBlock *block,
						 const CirInst *inst) {
	switch(inst->op) {
	case CIR_BIN:
		return eval_bin(ctx, inst);
	case CIR_PHI:
		return eval_phi(ctx, block, inst);
	case CIR_CALL:
		return eval_call(ctx, inst);
	case CIR_LOAD:
	case CIR_GEP:
	case CIR_ALLOCA:
		return cp_nac();
	case CIR_STORE:
	case CIR_COPY:
	case CIR_BR:
	case CIR_CONDBR:
	case CIR_RET:
		return cp_undef();
	}
	return cp_nac();
}

static bool analyze_function_values(CpContext *ctx, CirFunction *function,
									bool *changed) {
	if(!is_block_exec(ctx, function->entry)) {
		return true;
	}
	bool local_changed = true;
	size_t iterations = 0;
	size_t limit = (size_t)ctx->value_limit * 2u +
				   dq_len(function->blocks) * 2u + 32u;
	while(local_changed) {
		if(iterations++ > limit) {
			return false;
		}
		local_changed = false;
		dq_foreach(function->blocks, i) {
			CirBlock *block = dq_at(function->blocks, i);
			if(!is_block_exec(ctx, block)) {
				continue;
			}
			dq_foreach(block->insts, j) {
				CirInst *inst = dq_at(block->insts, j);
				if(inst->op == CIR_BR) {
					if(mark_block_exec(ctx, inst->true_block, changed)) {
						local_changed = true;
					}
					continue;
				}
				if(inst->op == CIR_CONDBR) {
					CpValue lhs = value_fact(ctx, inst->a);
					CpValue rhs = value_fact(ctx, inst->b);
					if(lhs.kind == CP_CONST && rhs.kind == CP_CONST) {
						CirBlock *taken =
							eval_cmp(inst->cmp, lhs.value, rhs.value)
								? inst->true_block
								: inst->false_block;
						if(mark_block_exec(ctx, taken, changed)) {
							local_changed = true;
						}
					} else if(lhs.kind == CP_NAC || rhs.kind == CP_NAC) {
						if(mark_block_exec(ctx, inst->true_block, changed)) {
							local_changed = true;
						}
						if(mark_block_exec(ctx, inst->false_block, changed)) {
							local_changed = true;
						}
					}
					continue;
				}
				if(inst->result == NULL || inst->result->type == NULL ||
				   inst->result->type->kind != TY_INT) {
					continue;
				}
				CpValue computed = eval_inst(ctx, block, inst);
				if(update_fact(&ctx->facts[inst->result->id],
							   computed,
							   changed)) {
					local_changed = true;
				}
			}
		}
	}
	return true;
}

static CpValue function_return_fact(const CpContext *ctx,
									const CirFunction *function) {
	if(function->ret == NULL || function->ret->kind != TY_INT) {
		return cp_nac();
	}
	CpValue result = cp_undef();
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		if(!is_block_exec(ctx, block)) {
			continue;
		}
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op == CIR_RET) {
				result = cp_meet(result, value_fact(ctx, inst->a));
			}
		}
	}
	return result;
}

static bool propagate_call_arguments(CpContext *ctx, bool *changed) {
	dq_foreach(ctx->module->functions, i) {
		CirFunction *caller = dq_at(ctx->module->functions, i);
		dq_foreach(caller->blocks, bi) {
			CirBlock *block = dq_at(caller->blocks, bi);
			if(!is_block_exec(ctx, block)) {
				continue;
			}
			dq_foreach(block->insts, j) {
				CirInst *inst = dq_at(block->insts, j);
				if(inst->op != CIR_CALL || inst->is_builtin ||
				   inst->callee == NULL) {
					continue;
				}
				CirFunction *callee =
					find_function(ctx->module, inst->callee);
				if(callee == NULL) {
					continue;
				}
				mark_block_exec(ctx, callee->entry, changed);
				if(callee->linkage == CIR_LINK_EXTERNAL ||
				   strcmp(callee->name, "main") == 0) {
					continue;
				}
				size_t arg_count = dq_len(inst->args);
				size_t param_count = dq_len(callee->params);
				if(arg_count != param_count) {
					continue;
				}
				dq_foreach(callee->params, p) {
					CirValue *param = dq_at(callee->params, p);
					if(param->kind != CIR_VAL_PARAM ||
					   param->type == NULL ||
					   param->type->kind != TY_INT) {
						continue;
					}
					CirValue *arg = dq_at(inst->args, p);
					CpValue actual = value_fact(ctx, arg);
					update_fact(&ctx->facts[param->id], actual, changed);
				}
			}
		}
	}
	return true;
}

bool cir_pass_interconstprop(CirModule *module) {
	if(module == NULL || !module->ssa) {
		return false;
	}
	size_t function_count = dq_len(module->functions);
	unsigned value_limit = module->next_value;
	unsigned block_limit = module->next_block;
	CpValue *facts = malloc(((size_t)value_limit + 1) * sizeof *facts);
	CpValue *returns = malloc((function_count > 0 ? function_count : 1) *
							  sizeof *returns);
	bool *block_exec = calloc((size_t)block_limit + 1, sizeof *block_exec);
	if(facts == NULL || returns == NULL || block_exec == NULL) {
		abort();
	}
	for(size_t i = 0; i <= value_limit; ++i) {
		facts[i] = cp_undef();
	}
	for(size_t i = 0; i < function_count; ++i) {
		returns[i] = cp_undef();
	}
	CpContext ctx = {
		.module = module,
		.facts = facts,
		.returns = returns,
		.block_exec = block_exec,
		.function_count = function_count,
		.value_limit = value_limit,
		.block_limit = block_limit,
	};

	bool has_main = false;
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
		if(strcmp(function->name, "main") == 0 ||
		   function->linkage == CIR_LINK_EXTERNAL) {
			if(function->entry != NULL &&
			   function->entry->id <= block_limit) {
				block_exec[function->entry->id] = true;
			}
			dq_foreach(function->params, p) {
				CirValue *param = dq_at(function->params, p);
				if(param->kind == CIR_VAL_PARAM &&
				   param->id <= value_limit) {
					facts[param->id] = cp_nac();
				}
			}
			if(strcmp(function->name, "main") == 0) {
				has_main = true;
			}
		}
	}
	if(!has_main) {
		dq_foreach(module->functions, i) {
			CirFunction *function = dq_at(module->functions, i);
			if(function->entry != NULL &&
			   function->entry->id <= block_limit) {
				block_exec[function->entry->id] = true;
			}
			dq_foreach(function->params, p) {
				CirValue *param = dq_at(function->params, p);
				if(param->kind == CIR_VAL_PARAM &&
				   param->id <= value_limit) {
					facts[param->id] = cp_nac();
				}
			}
		}
	}

	size_t outer_limit =
		(size_t)value_limit * 2u + function_count * 2u +
		(size_t)block_limit + 32u;
	bool converged = false;
	for(size_t outer = 0; outer < outer_limit; ++outer) {
		bool changed = false;
		dq_foreach(module->functions, i) {
			CirFunction *function = dq_at(module->functions, i);
			if(!analyze_function_values(&ctx, function, &changed)) {
				free(block_exec);
				free(returns);
				free(facts);
				return false;
			}
			CpValue ret = function_return_fact(&ctx, function);
			update_fact(&returns[i], ret, &changed);
		}
		if(!propagate_call_arguments(&ctx, &changed)) {
			free(block_exec);
			free(returns);
			free(facts);
			return false;
		}
		if(!changed) {
			converged = true;
			break;
		}
	}
	if(!converged) {
		free(block_exec);
		free(returns);
		free(facts);
		return false;
	}

	bool changed = false;
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
		if(!is_block_exec(&ctx, function->entry)) {
			continue;
		}
		dq_foreach(function->params, p) {
			CirValue *param = dq_at(function->params, p);
			if(param->kind != CIR_VAL_PARAM ||
			   param->type == NULL || param->type->kind != TY_INT) {
				continue;
			}
			CpValue fact = facts[param->id];
			if(fact.kind == CP_CONST) {
				CirValue *constant = cir_value_int_constant(
					module, param->type, fact.value);
				if(cir_edit_replace_uses(function, param, constant)) {
					changed = true;
				}
			}
		}
		dq_foreach(function->blocks, bi) {
			CirBlock *block = dq_at(function->blocks, bi);
			if(!is_block_exec(&ctx, block)) {
				continue;
			}
			dq_foreach(block->insts, j) {
				CirInst *inst = dq_at(block->insts, j);
				if(inst->op == CIR_CONDBR) {
					CpValue lhs = value_fact(&ctx, inst->a);
					CpValue rhs = value_fact(&ctx, inst->b);
					if(lhs.kind == CP_CONST && rhs.kind == CP_CONST) {
						CirBlock *target =
							eval_cmp(inst->cmp, lhs.value, rhs.value)
								? inst->true_block
								: inst->false_block;
						if(target != inst->true_block) {
							cir_edit_phi_remove_incoming(
								inst->true_block, block);
						}
						if(target != inst->false_block) {
							cir_edit_phi_remove_incoming(
								inst->false_block, block);
						}
						cir_edit_make_branch(block, target);
						changed = true;
					}
					continue;
				}
				if((inst->op != CIR_CALL && inst->op != CIR_PHI &&
					inst->op != CIR_BIN) ||
				   inst->result == NULL ||
				   inst->result->type == NULL ||
				   inst->result->type->kind != TY_INT) {
					continue;
				}
				CpValue fact = facts[inst->result->id];
				if(fact.kind == CP_CONST) {
					CirValue *constant = cir_value_int_constant(
						module, inst->result->type, fact.value);
					if(cir_edit_replace_uses(function, inst->result, constant)) {
						changed = true;
					}
				}
			}
		}
	}
	free(block_exec);
	free(returns);
	free(facts);
	return changed;
}
