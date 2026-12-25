#include "optim/passes/passes.h"

#include "optim/transform/ir_edit.h"

#include <stdbool.h>
#include <stdlib.h>

typedef struct {
	CirBlock *block;
	CirInst *phi;
	CirValue *slot;
	CirValue *load_result;
	CirInst *load;
} PhiRewrite;

static size_t alloca_prefix(const CirBlock *block) {
	size_t count = 0;
	dq_foreach(block->insts, i) {
		if(dq_at(block->insts, i)->op != CIR_ALLOCA) {
			break;
		}
		++count;
	}
	return count;
}

static void insert_phi_rewrite(CirModule *module, CirFunction *function,
							   CirBlock *block, CirInst *phi,
							   PhiRewrite **rewrites, size_t *count,
							   size_t *capacity, size_t *entry_prefix) {
	if(*count == *capacity) {
		*capacity *= 2;
		*rewrites = realloc(*rewrites, *capacity * sizeof **rewrites);
		if(*rewrites == NULL) {
			abort();
		}
	}
	unsigned id = phi->result != NULL ? phi->result->id : ++module->next_value;
	Type *type = phi->type;
	CirValue *slot = cir_value_new(
		module, CIR_VAL_SLOT, cir_format(module, "v_phi_%u", id), type_ptr(module->types), type);
	CirInst *alloca = cir_inst_new(module, CIR_ALLOCA);
	alloca->result = slot;
	alloca->type = type;
	cir_edit_insert_inst(function->entry, *entry_prefix, alloca);
	++*entry_prefix;
	CirValue *load_result = cir_value_new(
		module, CIR_VAL_TEMP, cir_format(module, "ssa_load_%u", id), type, NULL);
	CirInst *load = cir_inst_new(module, CIR_LOAD);
	load->result = load_result;
	load->a = slot;
	load->type = type;
	(*rewrites)[*count] = (PhiRewrite){
		.block = block,
		.phi = phi,
		.slot = slot,
		.load_result = load_result,
		.load = load,
	};
	++*count;
}

bool cir_pass_out_of_ssa(CirModule *module, CirFunction *function) {
	if(module == NULL || function == NULL) {
		return false;
	}
	size_t capacity = 16;
	size_t count = 0;
	PhiRewrite *rewrites = malloc(capacity * sizeof *rewrites);
	if(rewrites == NULL) {
		abort();
	}
	size_t entry_prefix = alloca_prefix(function->entry);
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op == CIR_PHI) {
				insert_phi_rewrite(module, function, block, inst, &rewrites, &count, &capacity, &entry_prefix);
			}
		}
	}
	if(count == 0) {
		free(rewrites);
		return false;
	}

	// Replace phi uses with the load placed in the phi's block.
	for(size_t i = 0; i < count; ++i) {
		CirInst *phi = rewrites[i].phi;
		if(phi->result != NULL) {
			cir_edit_replace_uses(function, phi->result, rewrites[i].load_result);
		}
	}

	// Stores on each incoming edge populate the phi slot.
	for(size_t i = 0; i < count; ++i) {
		PhiRewrite *rw = &rewrites[i];
		CirInst *phi = rw->phi;
		size_t incoming = dq_len(phi->phi.values);
		for(size_t k = 0; k < incoming; ++k) {
			CirBlock *pred = dq_at(phi->phi.blocks, k);
			CirValue *value = dq_at(phi->phi.values, k);
			CirInst *store = cir_inst_new(module, CIR_STORE);
			store->a = rw->slot;
			store->b = value;
			store->type = phi->type;
			size_t position = dq_len(pred->insts);
			if(position > 0) {
				--position;
			}
			cir_edit_insert_inst(pred, position, store);
		}
	}

	// Remove phis and place their loads after any entry alloca prefix.
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		size_t j = dq_len(block->insts);
		while(j > 0) {
			--j;
			if(dq_at(block->insts, j)->op == CIR_PHI) {
				cir_edit_erase_inst(block, j);
			}
		}
		size_t position = block == function->entry ? alloca_prefix(block) : 0;
		for(size_t k = 0; k < count; ++k) {
			if(rewrites[k].block == block) {
				cir_edit_insert_inst(block, position, rewrites[k].load);
				++position;
			}
		}
	}
	free(rewrites);
	return true;
}
