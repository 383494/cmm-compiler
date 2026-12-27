#include "optim/passes/passes.h"

#include "optim/analysis/cfg.h"
#include "optim/analysis/dominator.h"
#include "optim/transform/ir_edit.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
	CSE_OPERAND_NULL,
	CSE_OPERAND_VALUE,
	CSE_OPERAND_CONST,
} CseOperandKind;

typedef struct {
	CseOperandKind kind;
	unsigned id;
	unsigned bits;
	Type *type;
} CseOperand;

typedef struct {
	CirOp op;
	Type *type;
	CirBinOp bin;
	int offset;
	bool byte_offset;
	CseOperand a;
	CseOperand b;
} CseKey;

typedef struct {
	CseKey key;
	CirValue *value;
	size_t next;
} CseEntry;

typedef struct {
	size_t *buckets;
	size_t bucket_count;
	CseEntry *entries;
	size_t count;
	size_t capacity;
} CseTable;

typedef struct {
	CirFunction *function;
	const CirDominators *dom;
	CseTable table;
	bool changed;
} CseContext;

static CseOperand make_operand(const CirValue *value) {
	CseOperand operand;
	memset(&operand, 0, sizeof operand);
	if(value == NULL) {
		operand.kind = CSE_OPERAND_NULL;
	} else if(value->kind == CIR_VAL_CONST) {
		operand.kind = CSE_OPERAND_CONST;
		operand.bits = value->bits;
		operand.type = value->type;
	} else {
		operand.kind = CSE_OPERAND_VALUE;
		operand.id = value->id;
	}
	return operand;
}

static bool operand_equal(const CseOperand *lhs, const CseOperand *rhs) {
	if(lhs->kind != rhs->kind) {
		return false;
	}
	switch(lhs->kind) {
	case CSE_OPERAND_NULL:
		return true;
	case CSE_OPERAND_VALUE:
		return lhs->id == rhs->id;
	case CSE_OPERAND_CONST:
		return lhs->bits == rhs->bits && lhs->type == rhs->type;
	}
	return false;
}

static int operand_compare(const CseOperand *lhs, const CseOperand *rhs) {
	if(lhs->kind != rhs->kind) {
		return lhs->kind < rhs->kind ? -1 : 1;
	}
	switch(lhs->kind) {
	case CSE_OPERAND_NULL:
		return 0;
	case CSE_OPERAND_VALUE:
		if(lhs->id == rhs->id) {
			return 0;
		}
		return lhs->id < rhs->id ? -1 : 1;
	case CSE_OPERAND_CONST:
		if(lhs->type != rhs->type) {
			return (uintptr_t)lhs->type < (uintptr_t)rhs->type ? -1 : 1;
		}
		if(lhs->bits == rhs->bits) {
			return 0;
		}
		return lhs->bits < rhs->bits ? -1 : 1;
	}
	return 0;
}

static bool make_key(const CirInst *inst, CseKey *key) {
	if(inst == NULL || inst->result == NULL || inst->type == NULL) {
		return false;
	}
	if(inst->op != CIR_BIN && inst->op != CIR_GEP) {
		return false;
	}
	memset(key, 0, sizeof *key);
	key->op = inst->op;
	key->type = inst->type;
	if(inst->op == CIR_BIN) {
		if(inst->a == NULL || inst->b == NULL) {
			return false;
		}
		key->bin = inst->bin;
		key->a = make_operand(inst->a);
		key->b = make_operand(inst->b);
		if((inst->bin == CIR_ADD || inst->bin == CIR_MUL) &&
		   inst->type->kind == TY_INT &&
		   operand_compare(&key->a, &key->b) > 0) {
			CseOperand swap = key->a;
			key->a = key->b;
			key->b = swap;
		}
		return true;
	}
	if(inst->a == NULL) {
		return false;
	}
	key->offset = inst->offset;
	key->byte_offset = inst->byte_offset;
	key->a = make_operand(inst->a);
	key->b = make_operand(inst->b);
	return true;
}

static bool key_equal(const CseKey *lhs, const CseKey *rhs) {
	return lhs->op == rhs->op && lhs->type == rhs->type &&
		   lhs->bin == rhs->bin && lhs->offset == rhs->offset &&
		   lhs->byte_offset == rhs->byte_offset &&
		   operand_equal(&lhs->a, &rhs->a) &&
		   operand_equal(&lhs->b, &rhs->b);
}

static uint64_t hash_mix(uint64_t hash, uint64_t value) {
	hash ^= value + UINT64_C(0x9e3779b97f4a7c15) + (hash << 6) +
			(hash >> 2);
	return hash;
}

static uint64_t hash_operand(uint64_t hash, const CseOperand *operand) {
	hash = hash_mix(hash, (uint64_t)operand->kind);
	switch(operand->kind) {
	case CSE_OPERAND_NULL:
		break;
	case CSE_OPERAND_VALUE:
		hash = hash_mix(hash, operand->id);
		break;
	case CSE_OPERAND_CONST:
		hash = hash_mix(hash, operand->bits);
		hash = hash_mix(hash, (uint64_t)(uintptr_t)operand->type);
		break;
	}
	return hash;
}

static uint64_t key_hash(const CseKey *key) {
	uint64_t hash = UINT64_C(1469598103934665603);
	hash = hash_mix(hash, (uint64_t)key->op);
	hash = hash_mix(hash, (uint64_t)(uintptr_t)key->type);
	hash = hash_mix(hash, (uint64_t)key->bin);
	hash = hash_mix(hash, (uint64_t)(unsigned)key->offset);
	hash = hash_mix(hash, (uint64_t)key->byte_offset);
	hash = hash_operand(hash, &key->a);
	hash = hash_operand(hash, &key->b);
	return hash;
}

static void table_init(CseTable *table) {
	table->bucket_count = 16;
	table->buckets = malloc(table->bucket_count * sizeof *table->buckets);
	if(table->buckets == NULL) {
		abort();
	}
	for(size_t i = 0; i < table->bucket_count; ++i) {
		table->buckets[i] = (size_t)-1;
	}
	table->entries = NULL;
	table->count = 0;
	table->capacity = 0;
}

static void table_free(CseTable *table) {
	free(table->buckets);
	free(table->entries);
	memset(table, 0, sizeof *table);
}

static void table_rehash(CseTable *table, size_t bucket_count) {
	size_t *buckets = malloc(bucket_count * sizeof *buckets);
	if(buckets == NULL) {
		abort();
	}
	for(size_t i = 0; i < bucket_count; ++i) {
		buckets[i] = (size_t)-1;
	}
	for(size_t i = table->count; i > 0; --i) {
		size_t index = i - 1;
		size_t bucket = (size_t)(key_hash(&table->entries[index].key) &
								 (bucket_count - 1));
		table->entries[index].next = buckets[bucket];
		buckets[bucket] = index;
	}
	free(table->buckets);
	table->buckets = buckets;
	table->bucket_count = bucket_count;
}

static void table_put(CseTable *table, const CseKey *key,
					  CirValue *value) {
	if(table->count == table->capacity) {
		size_t capacity = table->capacity == 0 ? 16 : table->capacity * 2;
		CseEntry *entries =
			realloc(table->entries, capacity * sizeof *entries);
		if(entries == NULL) {
			abort();
		}
		table->entries = entries;
		table->capacity = capacity;
	}
	if(table->count + 1 > table->bucket_count - table->bucket_count / 4) {
		table_rehash(table, table->bucket_count * 2);
	}
	size_t index = table->count++;
	table->entries[index].key = *key;
	table->entries[index].value = value;
	size_t bucket =
		(size_t)(key_hash(key) & (table->bucket_count - 1));
	table->entries[index].next = table->buckets[bucket];
	table->buckets[bucket] = index;
}

static CirValue *table_get(const CseTable *table, const CseKey *key) {
	size_t bucket =
		(size_t)(key_hash(key) & (table->bucket_count - 1));
	for(size_t index = table->buckets[bucket]; index != (size_t)-1;
		index = table->entries[index].next) {
		if(key_equal(&table->entries[index].key, key)) {
			return table->entries[index].value;
		}
	}
	return NULL;
}

static void table_pop(CseTable *table, size_t saved_count) {
	while(table->count > saved_count) {
		size_t index = table->count - 1;
		size_t bucket =
			(size_t)(key_hash(&table->entries[index].key) &
					 (table->bucket_count - 1));
		size_t *link = &table->buckets[bucket];
		while(*link != (size_t)-1) {
			if(*link == index) {
				*link = table->entries[index].next;
				break;
			}
			link = &table->entries[*link].next;
		}
		--table->count;
	}
}

static void cse_process_block(CseContext *ctx, CirBlock *block) {
	if(block == NULL) {
		return;
	}
	size_t saved_count = ctx->table.count;
	size_t index = 0;
	while(index < dq_len(block->insts)) {
		CirInst *inst = dq_at(block->insts, index);
		CseKey key;
		if(!make_key(inst, &key)) {
			++index;
			continue;
		}
		CirValue *existing = table_get(&ctx->table, &key);
		if(existing != NULL && existing != inst->result) {
			cir_edit_replace_uses(ctx->function, inst->result, existing);
			cir_edit_erase_inst(block, index);
			ctx->changed = true;
			continue;
		}
		if(existing == NULL) {
			table_put(&ctx->table, &key, inst->result);
		}
		++index;
	}
	if(ctx->dom != NULL) {
		size_t block_index = cir_dom_index(ctx->dom, block);
		if(block_index != (size_t)-1) {
			size_t child_count =
				cir_dom_child_count(ctx->dom, block_index);
			for(size_t c = 0; c < child_count; ++c) {
				size_t child =
					cir_dom_child_at(ctx->dom, block_index, c);
				if(child != (size_t)-1) {
					cse_process_block(ctx,
									  cir_dom_block_at(ctx->dom, child));
				}
			}
		}
	}
	table_pop(&ctx->table, saved_count);
}

bool cir_pass_cse(CirModule *module, CirFunction *function) {
	if(module == NULL || function == NULL) {
		return false;
	}
	CseContext ctx = {
		.function = function,
		.dom = NULL,
		.changed = false,
	};
	table_init(&ctx.table);
	bool ok = true;
	if(module->ssa) {
		CirCfg *cfg = cir_cfg_build(function);
		CirDominators *dom = cir_dom_build(cfg);
		if(dom != NULL && cir_dom_block_count(dom) > 0) {
			ctx.dom = dom;
			CirBlock *entry = function->entry;
			size_t entry_index = cir_dom_index(dom, entry);
			if(entry_index != (size_t)-1) {
				cse_process_block(&ctx, entry);
			}
		} else {
			ok = false;
		}
		cir_dom_free(dom);
		cir_cfg_free(cfg);
	} else if(!module->ssa) {
		dq_foreach(function->blocks, i) {
			cse_process_block(&ctx, dq_at(function->blocks, i));
		}
	}
	table_free(&ctx.table);
	return ok && ctx.changed;
}
