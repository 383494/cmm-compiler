#include "optim/analysis/cfg.h"

#include <stdlib.h>

struct CirCfg {
	unsigned max_id;
	size_t block_count;
	CirBlock **blocks;
	size_t *in_offset;   // indexed by block id, length max_id + 2
	CirCfgEdge *in_edges;
	size_t *out_offset;   // indexed by block id, length max_id + 2
	CirCfgEdge *out_edges;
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

static void count_outgoing(CirCfg *cfg, size_t *counts,
						   const CirBlock *from, const CirBlock *target) {
	if(edge_target_valid(cfg, target)) {
		counts[from->id]++;
	}
}

static void add_edge(CirCfg *cfg, size_t *cursor, CirBlock *from,
					 CirBlock *to, CirEdgeKind kind) {
	if(!edge_target_valid(cfg, to)) {
		return;
	}
	size_t slot = cursor[to->id]++;
	cfg->in_edges[slot].from = from;
	cfg->in_edges[slot].to = to;
	cfg->in_edges[slot].kind = kind;
}

static void add_out_edge(CirCfg *cfg, size_t *cursor, CirBlock *from,
						 CirBlock *to, CirEdgeKind kind) {
	if(!edge_target_valid(cfg, to)) {
		return;
	}
	size_t slot = cursor[from->id]++;
	cfg->out_edges[slot].from = from;
	cfg->out_edges[slot].to = to;
	cfg->out_edges[slot].kind = kind;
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
	cfg->block_count = dq_len(function->blocks);
	cfg->blocks = calloc(cfg->block_count > 0 ? cfg->block_count : 1,
						 sizeof *cfg->blocks);
	if(cfg->blocks == NULL) {
		abort();
	}
	dq_foreach(function->blocks, i) {
		cfg->blocks[i] = dq_at(function->blocks, i);
	}
	cfg->max_id = block_id_bound(function);
	size_t *in_counts = calloc((size_t)cfg->max_id + 1, sizeof *in_counts);
	size_t *out_counts = calloc((size_t)cfg->max_id + 1, sizeof *out_counts);
	cfg->in_offset =
		calloc((size_t)cfg->max_id + 2, sizeof *cfg->in_offset);
	cfg->out_offset =
		calloc((size_t)cfg->max_id + 2, sizeof *cfg->out_offset);
	cfg->reachable = calloc((size_t)cfg->max_id + 1,
							sizeof *cfg->reachable);
	if(in_counts == NULL || out_counts == NULL ||
	   cfg->in_offset == NULL || cfg->out_offset == NULL ||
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
			count_incoming(cfg, in_counts, term->true_block);
			count_outgoing(cfg, out_counts, block, term->true_block);
		} else if(term->op == CIR_CONDBR) {
			count_incoming(cfg, in_counts, term->true_block);
			count_incoming(cfg, in_counts, term->false_block);
			count_outgoing(cfg, out_counts, block, term->true_block);
			count_outgoing(cfg, out_counts, block, term->false_block);
		}
	}
	for(unsigned id = 0; id <= cfg->max_id; ++id) {
		cfg->in_offset[id + 1] = cfg->in_offset[id] + in_counts[id];
		cfg->out_offset[id + 1] = cfg->out_offset[id] + out_counts[id];
	}
	size_t in_edge_count = cfg->in_offset[cfg->max_id + 1];
	if(in_edge_count > 0) {
		cfg->in_edges = calloc(in_edge_count, sizeof *cfg->in_edges);
		if(cfg->in_edges == NULL) {
			abort();
		}
	}
	size_t out_edge_count = cfg->out_offset[cfg->max_id + 1];
	if(out_edge_count > 0) {
		cfg->out_edges = calloc(out_edge_count, sizeof *cfg->out_edges);
		if(cfg->out_edges == NULL) {
			abort();
		}
	}
	size_t *in_cursor =
		calloc((size_t)cfg->max_id + 1, sizeof *in_cursor);
	size_t *out_cursor =
		calloc((size_t)cfg->max_id + 1, sizeof *out_cursor);
	if(in_cursor == NULL || out_cursor == NULL) {
		abort();
	}
	for(unsigned id = 0; id <= cfg->max_id; ++id) {
		in_cursor[id] = cfg->in_offset[id];
		out_cursor[id] = cfg->out_offset[id];
	}
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		if(dq_empty(block->insts)) {
			continue;
		}
		CirInst *term = dq_back(block->insts);
		if(term->op == CIR_BR) {
			add_edge(cfg, in_cursor, block, term->true_block, CIR_EDGE_BR);
			add_out_edge(cfg, out_cursor, block, term->true_block, CIR_EDGE_BR);
		} else if(term->op == CIR_CONDBR) {
			add_edge(cfg, in_cursor, block, term->true_block, CIR_EDGE_CONDBR_TRUE);
			add_edge(cfg, in_cursor, block, term->false_block, CIR_EDGE_CONDBR_FALSE);
			add_out_edge(cfg, out_cursor, block, term->true_block, CIR_EDGE_CONDBR_TRUE);
			add_out_edge(cfg, out_cursor, block, term->false_block, CIR_EDGE_CONDBR_FALSE);
		}
	}
	free(in_cursor);
	free(out_cursor);
	free(in_counts);
	free(out_counts);
	collect_reachable(cfg, function);
	return cfg;
}

void cir_cfg_free(CirCfg *cfg) {
	if(cfg == NULL) {
		return;
	}
	free(cfg->blocks);
	free(cfg->in_offset);
	free(cfg->in_edges);
	free(cfg->out_offset);
	free(cfg->out_edges);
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

size_t cir_cfg_block_count(const CirCfg *cfg) {
	return cfg != NULL ? cfg->block_count : 0;
}

CirBlock *cir_cfg_block_at(const CirCfg *cfg, size_t index) {
	if(cfg == NULL || index >= cfg->block_count) {
		return NULL;
	}
	return cfg->blocks[index];
}

size_t cir_cfg_successor_count(const CirCfg *cfg, const CirBlock *block) {
	if(!block_valid(cfg, block)) {
		return 0;
	}
	return cfg->out_offset[block->id + 1] - cfg->out_offset[block->id];
}

const CirCfgEdge *cir_cfg_successor_edge(const CirCfg *cfg,
										 const CirBlock *block,
										 size_t index) {
	if(!block_valid(cfg, block)) {
		return NULL;
	}
	size_t begin = cfg->out_offset[block->id];
	size_t end = cfg->out_offset[block->id + 1];
	if(index >= end - begin) {
		return NULL;
	}
	return &cfg->out_edges[begin + index];
}
