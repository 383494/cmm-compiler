#pragma once

#include "ir/cir.h"

#include <stdbool.h>
#include <stddef.h>

typedef enum {
	CIR_EDGE_BR,
	CIR_EDGE_CONDBR_TRUE,
	CIR_EDGE_CONDBR_FALSE,
} CirEdgeKind;

typedef struct {
	CirBlock *from;
	CirBlock *to;
	CirEdgeKind kind;
} CirCfgEdge;

typedef struct CirCfg CirCfg;

// Builds an immutable CFG snapshot. Mutating the function invalidates it.
CirCfg *cir_cfg_build(const CirFunction *function);
void cir_cfg_free(CirCfg *cfg);

bool cir_cfg_reachable(const CirCfg *cfg, const CirBlock *block);
size_t cir_cfg_incoming_count(const CirCfg *cfg, const CirBlock *block);
const CirCfgEdge *cir_cfg_incoming_edge(const CirCfg *cfg,
										const CirBlock *block,
										size_t index);
size_t cir_cfg_block_count(const CirCfg *cfg);
CirBlock *cir_cfg_block_at(const CirCfg *cfg, size_t index);
size_t cir_cfg_successor_count(const CirCfg *cfg, const CirBlock *block);
const CirCfgEdge *cir_cfg_successor_edge(const CirCfg *cfg,
										 const CirBlock *block,
										 size_t index);
