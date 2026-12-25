#include "optim/analysis/cfg.h"

#include <stdlib.h>

struct CirCfg {
	unsigned max_id;
	size_t *in_offset;   // indexed by block id, length max_id + 2
	CirCfgEdge *in_edges;
	bool *reachable;   // indexed by block id, length max_id + 1
};

static unsigned block_id_bound(const CirFunction *function) {
	unsigned max_id = 0;
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		if(block->id > max_id) {
			max_id = block->id;
		}
	}
	return max_id;
}

static bool edge_target_valid(const CirCfg *cfg, const CirBlock *target) {
	return target != NULL && target->id <= cfg->max_id;
}

static void count_incoming(CirCfg *cfg, size_t *counts,
						   const CirBlock *target) {
	if(edge_target_valid(cfg, target)) {
		counts[target->id]++;
	}
}

static void add_incoming(CirCfg *cfg, size_t *cursor, CirBlock *from,
						 CirBlock *to, CirEdgeKind kind) {
	if(!edge_target_valid(cfg, to)) {
		return;
	}
	size_t slot = cursor[to->id]++;
	cfg->in_edges[slot].from = from;
	cfg->in_edges[slot].to = to;
	cfg->in_edges[slot].kind = kind;
}

static void collect_reachable(CirCfg *cfg, const CirFunction *function) {
	DEQUE_T(CirBlock *) stack = NULL;
	if(edge_target_valid(cfg, function->entry)) {
		cfg->reachable[function->entry->id] = true;
		dq_push_back_handle(stack, function->entry);
	}
	while(!dq_empty(stack)) {
		CirBlock *block = dq_pop_back(stack);
		if(dq_empty(block->insts)) {
			continue;
		}
		CirInst *term = dq_back(block->insts);
		CirBlock *targets[2] = {NULL, NULL};
		size_t target_count = 0;
		if(term->op == CIR_BR) {
			targets[target_count++] = term->true_block;
		} else if(term->op == CIR_CONDBR) {
			targets[target_count++] = term->true_block;
			targets[target_count++] = term->false_block;
		}
		for(size_t k = 0; k < target_count; ++k) {
			CirBlock *target = targets[k];
			if(edge_target_valid(cfg, target) &&
			   !cfg->reachable[target->id]) {
				cfg->reachable[target->id] = true;
				dq_push_back_handle(stack, target);
			}
		}
	}
	dq_free_handle(stack);
}

CirCfg *cir_cfg_build(const CirFunction *function) {
	CirCfg *cfg = calloc(1, sizeof *cfg);
	if(cfg == NULL) {
		abort();
	}
	cfg->max_id = block_id_bound(function);
	size_t *counts = calloc((size_t)cfg->max_id + 1, sizeof *counts);
	cfg->in_offset =
		calloc((size_t)cfg->max_id + 2, sizeof *cfg->in_offset);
	cfg->reachable = calloc((size_t)cfg->max_id + 1,
							sizeof *cfg->reachable);
	if(counts == NULL || cfg->in_offset == NULL ||
	   cfg->reachable == NULL) {
		abort();
	}

	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		if(dq_empty(block->insts)) {
			continue;
		}
		CirInst *term = dq_back(block->insts);
		if(term->op == CIR_BR) {
			count_incoming(cfg, counts, term->true_block);
		} else if(term->op == CIR_CONDBR) {
			count_incoming(cfg, counts, term->true_block);
			count_incoming(cfg, counts, term->false_block);
		}
	}
	for(unsigned id = 0; id <= cfg->max_id; ++id) {
		cfg->in_offset[id + 1] = cfg->in_offset[id] + counts[id];
	}
	size_t edge_count = cfg->in_offset[cfg->max_id + 1];
	if(edge_count > 0) {
		cfg->in_edges = calloc(edge_count, sizeof *cfg->in_edges);
		if(cfg->in_edges == NULL) {
			abort();
		}
	}
	size_t *cursor = calloc((size_t)cfg->max_id + 1, sizeof *cursor);
	if(cursor == NULL) {
		abort();
	}
	for(unsigned id = 0; id <= cfg->max_id; ++id) {
		cursor[id] = cfg->in_offset[id];
	}
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		if(dq_empty(block->insts)) {
			continue;
		}
		CirInst *term = dq_back(block->insts);
		if(term->op == CIR_BR) {
			add_incoming(cfg, cursor, block, term->true_block, CIR_EDGE_BR);
		} else if(term->op == CIR_CONDBR) {
			add_incoming(cfg, cursor, block, term->true_block, CIR_EDGE_CONDBR_TRUE);
			add_incoming(cfg, cursor, block, term->false_block, CIR_EDGE_CONDBR_FALSE);
		}
	}
	free(cursor);
	free(counts);
	collect_reachable(cfg, function);
	return cfg;
}

void cir_cfg_free(CirCfg *cfg) {
	if(cfg == NULL) {
		return;
	}
	free(cfg->in_offset);
	free(cfg->in_edges);
	free(cfg->reachable);
	free(cfg);
}

static bool block_valid(const CirCfg *cfg, const CirBlock *block) {
	return cfg != NULL && block != NULL && block->id <= cfg->max_id;
}

bool cir_cfg_reachable(const CirCfg *cfg, const CirBlock *block) {
	return block_valid(cfg, block) && cfg->reachable[block->id];
}

size_t cir_cfg_incoming_count(const CirCfg *cfg, const CirBlock *block) {
	if(!block_valid(cfg, block)) {
		return 0;
	}
	return cfg->in_offset[block->id + 1] - cfg->in_offset[block->id];
}

const CirCfgEdge *cir_cfg_incoming_edge(const CirCfg *cfg,
										const CirBlock *block,
										size_t index) {
	if(!block_valid(cfg, block)) {
		return NULL;
	}
	size_t begin = cfg->in_offset[block->id];
	size_t end = cfg->in_offset[block->id + 1];
	if(index >= end - begin) {
		return NULL;
	}
	return &cfg->in_edges[begin + index];
}
