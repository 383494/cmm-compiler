#pragma once

#include "ir/cir.h"
#include "optim/analysis/cfg.h"

#include <stdbool.h>
#include <stddef.h>

typedef struct CirDominators CirDominators;

// The CFG must outlive the dominator result.
CirDominators *cir_dom_build(const CirCfg *cfg);
void cir_dom_free(CirDominators *dom);

size_t cir_dom_block_count(const CirDominators *dom);
CirBlock *cir_dom_block_at(const CirDominators *dom, size_t index);
size_t cir_dom_index(const CirDominators *dom, const CirBlock *block);
size_t cir_dom_idom_index(const CirDominators *dom, size_t index);
size_t cir_dom_child_count(const CirDominators *dom, size_t index);
size_t cir_dom_child_at(const CirDominators *dom, size_t index,
						size_t child);
bool cir_dom_dominates(const CirDominators *dom, const CirBlock *a,
					   const CirBlock *b);
