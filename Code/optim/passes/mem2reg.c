#include "optim/passes/passes.h"

#include "optim/analysis/cfg.h"
#include "optim/analysis/dominator.h"
#include "optim/transform/ir_edit.h"
#include "optim/transform/value.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	CirValue *slot;
	Type *type;
	CirValue *initial;
} Candidate;

typedef struct {
	CirModule *module;
	CirFunction *function;
	const CirCfg *cfg;
	const CirDominators *dom;
	Candidate *candidates;
	size_t candidate_count;
	size_t block_count;
	int *slot_var;
	unsigned value_limit;
	CirValue **phi_values;
	CirInst **phi_insts;
	bool changed;
} RenameCtx;

static bool is_scalar_candidate(const Type *type) {
	return type != NULL &&
		   (type->kind == TY_INT || type->kind == TY_FLOAT);
}

static int candidate_at(const RenameCtx *ctx, const CirValue *value) {
	if(value == NULL || value->id >= ctx->value_limit) {
		return -1;
	}
	return ctx->slot_var[value->id];
}

static bool is_candidate_slot(const RenameCtx *ctx, const CirValue *value,
							  int var) {
	return var >= 0 && ctx->candidates[var].slot == value;
}

static void note_operand(const int *slot_var, unsigned limit,
						 const CirValue *value, bool *valid) {
	if(value == NULL || value->id >= limit) {
		return;
	}
	int var = slot_var[value->id];
	if(var >= 0) {
		valid[var] = false;
	}
}

static void rename_block(RenameCtx *ctx, size_t block_index,
						 CirValue **current) {
	CirBlock *block = cir_dom_block_at(ctx->dom, block_index);
	if(block == NULL) {
		return;
	}
	size_t var_count = ctx->candidate_count;
	CirValue **saved = malloc(var_count * sizeof *saved);
	if(saved == NULL) {
		abort();
	}
	memcpy(saved, current, var_count * sizeof *saved);
	for(size_t v = 0; v < var_count; ++v) {
		CirValue *phi = ctx->phi_values[v * ctx->block_count + block_index];
		if(phi != NULL) {
			current[v] = phi;
		}
	}

	size_t index = 0;
	while(index < dq_len(block->insts)) {
		CirInst *inst = dq_at(block->insts, index);
		if(inst->op == CIR_PHI) {
			++index;
			continue;
		}
		if(inst->op == CIR_LOAD) {
			int var = candidate_at(ctx, inst->a);
			if(is_candidate_slot(ctx, inst->a, var)) {
				CirValue *replacement = current[var];
				if(replacement == NULL) {
					replacement = ctx->candidates[var].initial;
				}
				if(inst->result != NULL && replacement != NULL &&
				   inst->result != replacement) {
					cir_edit_replace_uses(ctx->function, inst->result, replacement);
					for(size_t k = 0; k < var_count; ++k) {
						if(current[k] == inst->result) {
							current[k] = replacement;
						}
					}
				}
				cir_edit_erase_inst(block, index);
				ctx->changed = true;
				continue;
			}
		} else if(inst->op == CIR_STORE) {
			int var = candidate_at(ctx, inst->a);
			if(is_candidate_slot(ctx, inst->a, var)) {
				current[var] = inst->b;
				cir_edit_erase_inst(block, index);
				ctx->changed = true;
				continue;
			}
		}
		++index;
	}

	size_t succ_count = cir_cfg_successor_count(ctx->cfg, block);
	for(size_t s = 0; s < succ_count; ++s) {
		const CirCfgEdge *edge =
			cir_cfg_successor_edge(ctx->cfg, block, s);
		if(edge == NULL || edge->to == NULL) {
			continue;
		}
		bool duplicate = false;
		for(size_t q = 0; q < s; ++q) {
			const CirCfgEdge *previous =
				cir_cfg_successor_edge(ctx->cfg, block, q);
			if(previous != NULL && previous->to == edge->to) {
				duplicate = true;
				break;
			}
		}
		if(duplicate) {
			continue;
		}
		size_t succ_index = cir_dom_index(ctx->dom, edge->to);
		if(succ_index == (size_t)-1) {
			continue;
		}
		for(size_t v = 0; v < var_count; ++v) {
			CirInst *phi =
				ctx->phi_insts[v * ctx->block_count + succ_index];
			if(phi == NULL) {
				continue;
			}
			CirValue *value = current[v];
			if(value == NULL) {
				value = ctx->candidates[v].initial;
			}
			dq_push_back_handle(phi->phi.values, value);
			dq_push_back_handle(phi->phi.blocks, block);
		}
	}

	size_t child_count = cir_dom_child_count(ctx->dom, block_index);
	for(size_t c = 0; c < child_count; ++c) {
		size_t child = cir_dom_child_at(ctx->dom, block_index, c);
		if(child != (size_t)-1) {
			rename_block(ctx, child, current);
		}
	}
	memcpy(current, saved, var_count * sizeof *saved);
	free(saved);
}

static bool place_phis(CirModule *module, RenameCtx *ctx,
					   const bool *df, const int *def_blocks,
					   size_t def_block_count, size_t *phi_prefix) {
	bool placed = false;
	size_t n = ctx->block_count;
	bool *def_mark = calloc(n, sizeof *def_mark);
	size_t *work = malloc(n * sizeof *work);
	if(def_mark == NULL || work == NULL) {
		free(def_mark);
		free(work);
		abort();
	}
	for(size_t v = 0; v < ctx->candidate_count; ++v) {
		memset(def_mark, 0, n * sizeof *def_mark);
		size_t top = 0;
		for(size_t i = 0; i < def_block_count; ++i) {
			size_t b = (size_t)def_blocks[i];
			if(b < n && !def_mark[b]) {
				def_mark[b] = true;
				work[top++] = b;
			}
		}
		while(top > 0) {
			size_t d = work[--top];
			for(size_t y = 0; y < n; ++y) {
				if(!df[d * n + y] ||
				   ctx->phi_values[v * n + y] != NULL) {
					continue;
				}
				CirBlock *block = cir_dom_block_at(ctx->dom, y);
				CirValue *phi_value = cir_value_new(
					module, CIR_VAL_TEMP, cir_format(module, "ssa_%u_%u", ctx->candidates[v].slot->id, block != NULL ? block->id : (unsigned)y), ctx->candidates[v].type, NULL);
				CirInst *phi = cir_inst_new(module, CIR_PHI);
				phi->result = phi_value;
				phi->type = ctx->candidates[v].type;
				if(block != NULL) {
					cir_edit_insert_inst(block, phi_prefix[y], phi);
					phi_prefix[y]++;
				}
				ctx->phi_values[v * n + y] = phi_value;
				ctx->phi_insts[v * n + y] = phi;
				placed = true;
				if(!def_mark[y]) {
					def_mark[y] = true;
					work[top++] = y;
				}
			}
		}
	}
	free(work);
	free(def_mark);
	return placed;
}

bool cir_pass_mem2reg(CirModule *module, CirFunction *function) {
	if(module == NULL || function == NULL) {
		return false;
	}
	unsigned value_limit = module->next_value + 1;
	int *slot_var = malloc(value_limit * sizeof *slot_var);
	if(slot_var == NULL) {
		abort();
	}
	for(unsigned i = 0; i < value_limit; ++i) {
		slot_var[i] = -1;
	}
	size_t capacity = 16;
	size_t candidate_count = 0;
	Candidate *candidates = calloc(capacity, sizeof *candidates);
	bool *valid = calloc(capacity, sizeof *valid);
	if(candidates == NULL || valid == NULL) {
		abort();
	}
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op != CIR_ALLOCA ||
			   !is_scalar_candidate(inst->type) ||
			   inst->result == NULL || inst->result->id >= value_limit) {
				continue;
			}
			if(candidate_count == capacity) {
				capacity *= 2;
				candidates = realloc(candidates,
									 capacity * sizeof *candidates);
				valid = realloc(valid, capacity * sizeof *valid);
				if(candidates == NULL || valid == NULL) {
					abort();
				}
			}
			candidates[candidate_count].slot = inst->result;
			candidates[candidate_count].type = inst->type;
			candidates[candidate_count].initial = NULL;
			slot_var[inst->result->id] = (int)candidate_count;
			valid[candidate_count] = true;
			++candidate_count;
		}
	}

	// Reject slots that are used as anything other than load/store addresses.
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op == CIR_LOAD) {
				note_operand(slot_var, value_limit, inst->b, valid);
				continue;
			}
			if(inst->op == CIR_STORE) {
				note_operand(slot_var, value_limit, inst->b, valid);
				continue;
			}
			note_operand(slot_var, value_limit, inst->a, valid);
			note_operand(slot_var, value_limit, inst->b, valid);
			if(inst->op == CIR_CALL) {
				dq_foreach(inst->args, k) {
					note_operand(slot_var, value_limit, dq_at(inst->args, k), valid);
				}
			} else if(inst->op == CIR_PHI) {
				dq_foreach(inst->phi.values, k) {
					note_operand(slot_var, value_limit, dq_at(inst->phi.values, k), valid);
				}
			}
		}
	}
	size_t kept = 0;
	for(size_t i = 0; i < candidate_count; ++i) {
		slot_var[candidates[i].slot->id] = -1;
		if(valid[i]) {
			candidates[kept] = candidates[i];
			slot_var[candidates[kept].slot->id] = (int)kept;
			++kept;
		}
	}
	candidate_count = kept;
	free(valid);
	if(candidate_count == 0) {
		free(candidates);
		free(slot_var);
		return false;
	}
	for(size_t i = 0; i < candidate_count; ++i) {
		candidates[i].initial = cir_value_zero_constant(
			module, candidates[i].type);
	}

	CirCfg *cfg = cir_cfg_build(function);
	if(cfg == NULL) {
		free(candidates);
		free(slot_var);
		return false;
	}
	if(cir_cfg_incoming_count(cfg, function->entry) > 0) {
		cir_cfg_free(cfg);
		free(candidates);
		free(slot_var);
		return false;
	}
	CirDominators *dom = cir_dom_build(cfg);
	size_t block_count = cir_dom_block_count(dom);
	if(dom == NULL || block_count == 0) {
		cir_dom_free(dom);
		cir_cfg_free(cfg);
		free(candidates);
		free(slot_var);
		return false;
	}

	bool *df = calloc(block_count * block_count, sizeof *df);
	if(df == NULL) {
		abort();
	}
	for(size_t b = 1; b < block_count; ++b) {
		CirBlock *block = cir_dom_block_at(dom, b);
		if(cir_cfg_incoming_count(cfg, block) < 2) {
			continue;
		}
		size_t idom_b = cir_dom_idom_index(dom, b);
		size_t pred_count = cir_cfg_incoming_count(cfg, block);
		for(size_t k = 0; k < pred_count; ++k) {
			const CirCfgEdge *edge =
				cir_cfg_incoming_edge(cfg, block, k);
			if(edge == NULL || edge->from == NULL) {
				continue;
			}
			size_t runner = cir_dom_index(dom, edge->from);
			size_t guard = 0;
			while(runner != (size_t)-1 && runner != idom_b &&
				  guard <= block_count) {
				df[runner * block_count + b] = true;
				runner = cir_dom_idom_index(dom, runner);
				++guard;
			}
		}
	}

	CirValue **phi_values =
		calloc(candidate_count * block_count, sizeof *phi_values);
	CirInst **phi_insts =
		calloc(candidate_count * block_count, sizeof *phi_insts);
	size_t *phi_prefix = calloc(block_count, sizeof *phi_prefix);
	if(phi_values == NULL || phi_insts == NULL || phi_prefix == NULL) {
		abort();
	}
	RenameCtx ctx = {
		.module = module,
		.function = function,
		.cfg = cfg,
		.dom = dom,
		.candidates = candidates,
		.candidate_count = candidate_count,
		.block_count = block_count,
		.slot_var = slot_var,
		.value_limit = value_limit,
		.phi_values = phi_values,
		.phi_insts = phi_insts,
		.changed = false,
	};

	for(size_t v = 0; v < candidate_count; ++v) {
		int *def_blocks = malloc(block_count * sizeof *def_blocks);
		size_t def_count = 0;
		if(def_blocks == NULL) {
			abort();
		}
		for(size_t b = 0; b < block_count; ++b) {
			CirBlock *block = cir_dom_block_at(dom, b);
			bool has_store = false;
			dq_foreach(block->insts, j) {
				CirInst *inst = dq_at(block->insts, j);
				if(inst->op == CIR_STORE &&
				   inst->a == candidates[v].slot) {
					has_store = true;
					break;
				}
			}
			if(has_store) {
				def_blocks[def_count++] = (int)b;
			}
		}
		place_phis(module, &ctx, df, def_blocks, def_count, phi_prefix);
		free(def_blocks);
	}

	CirValue **current = calloc(candidate_count, sizeof *current);
	if(current == NULL) {
		abort();
	}
	for(size_t v = 0; v < candidate_count; ++v) {
		current[v] = candidates[v].initial;
	}
	rename_block(&ctx, 0, current);
	free(current);

	// Remove promoted alloca instructions.
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		size_t j = 0;
		while(j < dq_len(block->insts)) {
			CirInst *inst = dq_at(block->insts, j);
			int var = inst->op == CIR_ALLOCA
						  ? candidate_at(&ctx, inst->result)
						  : -1;
			if(is_candidate_slot(&ctx, inst->result, var)) {
				cir_edit_erase_inst(block, j);
				ctx.changed = true;
				continue;
			}
			++j;
		}
	}

	free(phi_prefix);
	free(phi_insts);
	free(phi_values);
	free(df);
	cir_dom_free(dom);
	cir_cfg_free(cfg);
	free(candidates);
	free(slot_var);
	return ctx.changed;
}
