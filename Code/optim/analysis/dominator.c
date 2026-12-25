#include "optim/analysis/dominator.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

struct CirDominators {
	const CirCfg *cfg;
	size_t count;
	unsigned max_id;
	size_t *index_by_id;
	size_t *idom;           // indexed by block index
	size_t *child_offset;   // length count + 1
	size_t *children;
	size_t words;
	uint64_t *bits;   // count * words, dominance sets
};

static bool dom_bit(const CirDominators *dom, size_t row, size_t col) {
	return (dom->bits[row * dom->words + col / 64u] &
			(1ULL << (col % 64u))) != 0;
}

static void dom_set_bit(CirDominators *dom, size_t row, size_t col) {
	dom->bits[row * dom->words + col / 64u] |= 1ULL << (col % 64u);
}

static size_t popcount_row(const CirDominators *dom, size_t row) {
	size_t count = 0;
	const uint64_t *bits = dom->bits + row * dom->words;
	for(size_t w = 0; w < dom->words; ++w) {
		count += (size_t)__builtin_popcountll(bits[w]);
	}
	return count;
}

CirDominators *cir_dom_build(const CirCfg *cfg) {
	if(cfg == NULL) {
		return NULL;
	}
	CirDominators *dom = calloc(1, sizeof *dom);
	if(dom == NULL) {
		abort();
	}
	dom->cfg = cfg;
	dom->count = cir_cfg_block_count(cfg);
	if(dom->count == 0) {
		return dom;
	}
	unsigned max_id = 0;
	for(size_t i = 0; i < dom->count; ++i) {
		CirBlock *block = cir_cfg_block_at(cfg, i);
		if(block != NULL && block->id > max_id) {
			max_id = block->id;
		}
	}
	dom->max_id = max_id;
	dom->index_by_id = malloc(((size_t)max_id + 1) * sizeof *dom->index_by_id);
	if(dom->index_by_id == NULL) {
		abort();
	}
	for(size_t i = 0; i <= max_id; ++i) {
		dom->index_by_id[i] = (size_t)-1;
	}
	for(size_t i = 0; i < dom->count; ++i) {
		CirBlock *block = cir_cfg_block_at(cfg, i);
		if(block != NULL) {
			dom->index_by_id[block->id] = i;
		}
	}
	dom->words = (dom->count + 63u) / 64u;
	dom->bits = calloc(dom->count * dom->words, sizeof *dom->bits);
	uint64_t *tmp = calloc(dom->words, sizeof *tmp);
	if(dom->bits == NULL || tmp == NULL) {
		free(tmp);
		cir_dom_free(dom);
		abort();
	}
	for(size_t i = 0; i < dom->count; ++i) {
		if(i == 0) {
			dom_set_bit(dom, i, 0);
		} else {
			for(size_t j = 0; j < dom->count; ++j) {
				dom_set_bit(dom, i, j);
			}
		}
	}
	bool changed = true;
	while(changed) {
		changed = false;
		for(size_t i = 1; i < dom->count; ++i) {
			CirBlock *block = cir_cfg_block_at(cfg, i);
			bool first = true;
			size_t pred_count = cir_cfg_incoming_count(cfg, block);
			for(size_t k = 0; k < pred_count; ++k) {
				const CirCfgEdge *edge =
					cir_cfg_incoming_edge(cfg, block, k);
				if(edge == NULL || edge->from == NULL ||
				   edge->from->id > max_id) {
					continue;
				}
				size_t p = dom->index_by_id[edge->from->id];
				if(p == (size_t)-1) {
					continue;
				}
				if(first) {
					memcpy(tmp, dom->bits + p * dom->words, dom->words * sizeof *tmp);
					first = false;
				} else {
					for(size_t w = 0; w < dom->words; ++w) {
						tmp[w] &= dom->bits[p * dom->words + w];
					}
				}
			}
			if(first) {
				memset(tmp, 0, dom->words * sizeof *tmp);
			}
			tmp[i / 64u] |= 1ULL << (i % 64u);
			uint64_t *row = dom->bits + i * dom->words;
			for(size_t w = 0; w < dom->words; ++w) {
				if(row[w] != tmp[w]) {
					row[w] = tmp[w];
					changed = true;
				}
			}
		}
	}
	free(tmp);

	dom->idom = malloc(dom->count * sizeof *dom->idom);
	if(dom->idom == NULL) {
		cir_dom_free(dom);
		abort();
	}
	for(size_t i = 0; i < dom->count; ++i) {
		dom->idom[i] = (size_t)-1;
	}
	for(size_t i = 1; i < dom->count; ++i) {
		size_t best = (size_t)-1;
		size_t best_count = 0;
		for(size_t j = 0; j < dom->count; ++j) {
			if(j == i || !dom_bit(dom, i, j)) {
				continue;
			}
			size_t count = popcount_row(dom, j);
			if(best == (size_t)-1 || count > best_count) {
				best = j;
				best_count = count;
			}
		}
		dom->idom[i] = best;
	}
	dom->child_offset = calloc(dom->count + 1,
							   sizeof *dom->child_offset);
	if(dom->child_offset == NULL) {
		cir_dom_free(dom);
		abort();
	}
	for(size_t i = 1; i < dom->count; ++i) {
		if(dom->idom[i] != (size_t)-1) {
			dom->child_offset[dom->idom[i] + 1]++;
		}
	}
	for(size_t i = 0; i < dom->count; ++i) {
		dom->child_offset[i + 1] += dom->child_offset[i];
	}
	size_t child_count = dom->child_offset[dom->count];
	if(child_count > 0) {
		dom->children = calloc(child_count, sizeof *dom->children);
		if(dom->children == NULL) {
			cir_dom_free(dom);
			abort();
		}
	}
	size_t *cursor = calloc(dom->count, sizeof *cursor);
	if(cursor == NULL) {
		cir_dom_free(dom);
		abort();
	}
	for(size_t i = 0; i < dom->count; ++i) {
		cursor[i] = dom->child_offset[i];
	}
	for(size_t i = 1; i < dom->count; ++i) {
		if(dom->idom[i] != (size_t)-1) {
			dom->children[cursor[dom->idom[i]]++] = i;
		}
	}
	free(cursor);
	return dom;
}

void cir_dom_free(CirDominators *dom) {
	if(dom == NULL) {
		return;
	}
	free(dom->index_by_id);
	free(dom->idom);
	free(dom->child_offset);
	free(dom->children);
	free(dom->bits);
	free(dom);
}

size_t cir_dom_block_count(const CirDominators *dom) {
	return dom != NULL ? dom->count : 0;
}

CirBlock *cir_dom_block_at(const CirDominators *dom, size_t index) {
	if(dom == NULL || dom->cfg == NULL || index >= dom->count) {
		return NULL;
	}
	return cir_cfg_block_at(dom->cfg, index);
}

size_t cir_dom_index(const CirDominators *dom, const CirBlock *block) {
	if(dom == NULL || block == NULL || block->id > dom->max_id) {
		return (size_t)-1;
	}
	return dom->index_by_id[block->id];
}

size_t cir_dom_idom_index(const CirDominators *dom, size_t index) {
	if(dom == NULL || index >= dom->count) {
		return (size_t)-1;
	}
	return dom->idom[index];
}

size_t cir_dom_child_count(const CirDominators *dom, size_t index) {
	if(dom == NULL || index >= dom->count) {
		return 0;
	}
	return dom->child_offset[index + 1] - dom->child_offset[index];
}

size_t cir_dom_child_at(const CirDominators *dom, size_t index,
						size_t child) {
	if(dom == NULL || index >= dom->count ||
	   child >= cir_dom_child_count(dom, index)) {
		return (size_t)-1;
	}
	return dom->children[dom->child_offset[index] + child];
}

bool cir_dom_dominates(const CirDominators *dom, const CirBlock *a,
					   const CirBlock *b) {
	if(dom == NULL || a == NULL || b == NULL) {
		return false;
	}
	size_t ia = cir_dom_index(dom, a);
	size_t ib = cir_dom_index(dom, b);
	if(ia == (size_t)-1 || ib == (size_t)-1) {
		return false;
	}
	return dom_bit(dom, ib, ia);
}
