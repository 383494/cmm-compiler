#include "cir.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

CirModule *cir_module_new(TypeTable *types) {
	CirModule *module = calloc(1, sizeof *module);
	if(module == NULL) {
		abort();
	}
	module->types = types;
	return module;
}

void *cir_alloc(CirModule *module, size_t size) {
	void *block = calloc(1, size);
	if(block == NULL) {
		abort();
	}
	dq_push_back_handle(module->owned, block);
	return block;
}

char *cir_strdup(CirModule *module, const char *text) {
	if(text == NULL) {
		return NULL;
	}
	size_t size = strlen(text) + 1;
	char *copy = cir_alloc(module, size);
	memcpy(copy, text, size);
	return copy;
}

char *cir_format(CirModule *module, const char *format, ...) {
	va_list args;
	va_start(args, format);
	va_list measure;
	va_copy(measure, args);
	int length = vsnprintf(NULL, 0, format, measure);
	va_end(measure);
	if(length < 0) {
		va_end(args);
		abort();
	}
	char *text = cir_alloc(module, (size_t)length + 1);
	vsnprintf(text, (size_t)length + 1, format, args);
	va_end(args);
	return text;
}

CirFunction *cir_function_new(CirModule *module, const char *name, Type *ret,
							  Type *sig, CirLinkage linkage) {
	CirFunction *function = cir_alloc(module, sizeof *function);
	function->id = ++module->next_function;
	function->name = cir_strdup(module, name);
	function->ret = ret;
	function->sig = sig;
	function->linkage = linkage;
	dq_push_back_handle(module->functions, function);
	return function;
}

CirBlock *cir_block_new(CirModule *module, CirFunction *function,
						const char *name) {
	CirBlock *block = cir_alloc(module, sizeof *block);
	block->id = ++module->next_block;
	block->name = cir_strdup(module, name);
	dq_push_back_handle(function->blocks, block);
	return block;
}

CirValue *cir_value_new(CirModule *module, CirValueKind kind,
						const char *name, Type *type, Type *pointee) {
	CirValue *value = cir_alloc(module, sizeof *value);
	value->id = ++module->next_value;
	value->name = cir_strdup(module, name);
	value->type = type;
	value->kind = kind;
	if(kind == CIR_VAL_CONST) {
		value->bits = 0;
	} else {
		value->pointee = pointee;
	}
	dq_push_back_handle(module->values, value);
	return value;
}

CirInst *cir_inst_new(CirModule *module, CirOp op) {
	CirInst *inst = cir_alloc(module, sizeof *inst);
	inst->op = op;
	return inst;
}

CirGlobal *cir_global_new(CirModule *module, const char *name, Type *type,
						  CirValue *value, CirValue *initializer,
						  CirLinkage linkage) {
	CirGlobal global = {
		.name = cir_strdup(module, name),
		.type = type,
		.value = value,
		.initializer = initializer,
		.linkage = linkage,
	};
	dq_push_back_handle(module->globals, global);
	return &dq_back(module->globals);
}

void cir_module_free(CirModule *module) {
	if(module == NULL) {
		return;
	}
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
		dq_foreach(function->blocks, j) {
			CirBlock *block = dq_at(function->blocks, j);
			dq_foreach(block->insts, k) {
				CirInst *inst = dq_at(block->insts, k);
				if(inst->op == CIR_CALL) {
					dq_free_handle(inst->args);
				} else if(inst->op == CIR_PHI) {
					dq_free_handle(inst->phi.values);
					dq_free_handle(inst->phi.blocks);
				}
			}
			dq_free_handle(block->insts);
		}
		dq_free_handle(function->blocks);
		dq_free_handle(function->params);
	}
	dq_free_handle(module->functions);
	dq_free_handle(module->globals);
	dq_free_handle(module->values);
	dq_foreach(module->owned, i) {
		free(dq_at(module->owned, i));
	}
	dq_free_handle(module->owned);
	type_table_destroy(module->types);
	free(module);
}

static const char *value_text(const CirValue *value) {
	return value != NULL && value->name != NULL ? value->name : "<null>";
}

static const char *bin_text(CirBinOp op) {
	switch(op) {
	case CIR_ADD:
		return "+";
	case CIR_SUB:
		return "-";
	case CIR_MUL:
		return "*";
	case CIR_DIV:
		return "/";
	default:
		return "?";
	}
}

static const char *cmp_text(CirCmp cmp) {
	switch(cmp) {
	case CIR_EQ:
		return "==";
	case CIR_NE:
		return "!=";
	case CIR_LT:
		return "<";
	case CIR_LE:
		return "<=";
	case CIR_GT:
		return ">";
	case CIR_GE:
		return ">=";
	default:
		return "?";
	}
}

static void dump_inst(FILE *out, const CirInst *inst) {
	fprintf(out, "    ");
	switch(inst->op) {
	case CIR_ALLOCA:
		fprintf(out, "%s = alloca %u", value_text(inst->result), type_size(inst->type));
		break;
	case CIR_LOAD:
		fprintf(out, "%s = load %s", value_text(inst->result), value_text(inst->a));
		break;
	case CIR_STORE:
		fprintf(out, "store %s, %s", value_text(inst->b), value_text(inst->a));
		break;
	case CIR_GEP:
		if(inst->b == NULL) {
			fprintf(out, "%s = gep %s, %d", value_text(inst->result), value_text(inst->a), inst->offset);
		} else {
			fprintf(out, "%s = gep %s, %s", value_text(inst->result), value_text(inst->a), value_text(inst->b));
		}
		break;
	case CIR_COPY:
		fprintf(out, "copy %s, %s", value_text(inst->a), value_text(inst->b));
		break;
	case CIR_BIN:
		fprintf(out, "%s = %s %s %s", value_text(inst->result), bin_text(inst->bin), value_text(inst->a), value_text(inst->b));
		break;
	case CIR_CALL:
		fprintf(out, "%s = call %s(", value_text(inst->result), inst->callee != NULL ? inst->callee : "<null>");
		dq_foreach(inst->args, i) {
			if(i != 0) {
				fprintf(out, ", ");
			}
			fprintf(out, "%s", value_text(dq_at(inst->args, i)));
		}
		fprintf(out, ")");
		break;
	case CIR_PHI:
		fprintf(out, "%s = phi", value_text(inst->result));
		dq_foreach(inst->phi.values, i) {
			CirBlock *block = i < dq_len(inst->phi.blocks)
								  ? dq_at(inst->phi.blocks, i)
								  : NULL;
			fprintf(out, " [%s, %s]", value_text(dq_at(inst->phi.values, i)), block != NULL && block->name != NULL ? block->name : "<null>");
		}
		break;
	case CIR_BR:
		fprintf(out, "br %s", inst->true_block != NULL ? inst->true_block->name : "<null>");
		break;
	case CIR_CONDBR:
		fprintf(out, "condbr %s %s %s, %s, %s", value_text(inst->a), cmp_text(inst->cmp), value_text(inst->b), inst->true_block->name, inst->false_block->name);
		break;
	case CIR_RET:
		fprintf(out, "ret %s", value_text(inst->a));
		break;
	}
	fputc('\n', out);
}

void cir_dump(FILE *out, const CirModule *module) {
	if(out == NULL || module == NULL) {
		return;
	}
	dq_foreach(module->globals, i) {
		CirGlobal *global = &dq_at(module->globals, i);
		fprintf(out, "global %s : %u", global->name, type_size(global->type));
		if(global->initializer != NULL) {
			fprintf(out, " = %s", value_text(global->initializer));
		}
		fputc('\n', out);
	}
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
		fprintf(out, "function %s\n", function->name);
		dq_foreach(function->blocks, j) {
			CirBlock *block = dq_at(function->blocks, j);
			fprintf(out, "  block %s\n", block->name);
			dq_foreach(block->insts, k) {
				dump_inst(out, dq_at(block->insts, k));
			}
		}
	}
}

static bool is_terminator(const CirInst *inst) {
	return inst->op == CIR_BR || inst->op == CIR_CONDBR || inst->op == CIR_RET;
}

static bool block_in_function(const CirFunction *function,
							  const CirBlock *block) {
	if(block == NULL) {
		return false;
	}
	dq_foreach(function->blocks, i) {
		if(dq_at(function->blocks, i) == block) {
			return true;
		}
	}
	return false;
}

static bool type_is_int_or_ptr(const Type *type) {
	return type != NULL && (type->kind == TY_INT || type->kind == TY_PTR);
}

static bool types_scalar_compat(const Type *lhs, const Type *rhs) {
	return lhs == rhs || (type_is_int_or_ptr(lhs) && type_is_int_or_ptr(rhs));
}

static bool type_valid(const Type *type) {
	if(type == NULL) {
		return false;
	}
	switch(type->kind) {
	case TY_VOID:
	case TY_INT:
	case TY_FLOAT:
	case TY_PTR:
		return true;
	case TY_ARRAY:
		return type->length >= 0 && type_valid(type->elem);
	case TY_STRUCT:
		if(type->struc == NULL) {
			return false;
		}
		dq_foreach(type->struc->fields, i) {
			if(!type_valid(dq_at(type->struc->fields, i).type)) {
				return false;
			}
		}
		return true;
	case TY_FUNC:
		if(!type_valid(type->func.ret)) {
			return false;
		}
		dq_foreach(type->func.params, i) {
			if(!type_valid(dq_at(type->func.params, i))) {
				return false;
			}
		}
		return true;
	}
	return false;
}

static bool type_is_scalar(const Type *type) {
	return type != NULL &&
		   (type->kind == TY_INT || type->kind == TY_FLOAT ||
			type->kind == TY_PTR);
}

static Type *value_pointee(const CirValue *value) {
	switch(value->kind) {
	case CIR_VAL_ADDR:
	case CIR_VAL_SLOT:
	case CIR_VAL_GLOBAL:
		return value->pointee;
	case CIR_VAL_TEMP:
	case CIR_VAL_PARAM:
	case CIR_VAL_CONST:
		return NULL;
	}
	return NULL;
}

static bool value_has_valid_type(const CirValue *value) {
	Type *pointee = value != NULL ? value_pointee(value) : NULL;
	return value != NULL && type_valid(value->type) &&
		   (pointee == NULL || type_valid(pointee));
}

static bool check_operand(const CirModule *module, CirValue *const *by_id,
						  const CirValue *value, FILE *err) {
	if(value == NULL || value->id == 0 || value->id > module->next_value ||
	   by_id[value->id] != value || !value_has_valid_type(value)) {
		fprintf(err, "IR verifier: invalid operand\n");
		return false;
	}
	return true;
}

static bool define_result(const CirModule *module, CirValue *const *by_id,
						  bool *defined, CirInst *inst, CirValueKind kind,
						  Type *type, FILE *err) {
	CirValue *result = inst->result;
	if(result == NULL || result->kind != kind || result->type != type ||
	   (kind == CIR_VAL_TEMP && value_pointee(result) != NULL) ||
	   result->id == 0 || result->id > module->next_value ||
	   by_id[result->id] != result || defined[result->id]) {
		fprintf(err, "IR verifier: invalid or duplicate result\n");
		return false;
	}
	defined[result->id] = true;
	return true;
}

static const CirFunction *find_function(const CirModule *module,
										const char *name) {
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
		if(strcmp(function->name, name) == 0) {
			return function;
		}
	}
	return NULL;
}

typedef struct {
	size_t count;
	size_t words;
	uint64_t *bits;
	CirBlock **blocks;
	size_t *index_by_id;
	unsigned max_id;
	unsigned value_limit;
	bool *pred;   // count * count, pred[to * count + from]
} VerifyDom;

static void verify_dom_free(VerifyDom *dom) {
	free(dom->bits);
	free(dom->blocks);
	free(dom->index_by_id);
	free(dom->pred);
	memset(dom, 0, sizeof *dom);
}

static bool verify_dom_build(const CirFunction *function,
							 unsigned value_limit, VerifyDom *dom) {
	memset(dom, 0, sizeof *dom);
	dom->value_limit = value_limit;
	dom->count = dq_len(function->blocks);
	if(dom->count == 0) {
		return false;
	}
	dom->blocks = calloc(dom->count, sizeof *dom->blocks);
	if(dom->blocks == NULL) {
		return false;
	}
	unsigned max_id = 0;
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		dom->blocks[i] = block;
		if(block->id > max_id) {
			max_id = block->id;
		}
	}
	dom->max_id = max_id;
	dom->index_by_id = malloc(((size_t)max_id + 1) * sizeof *dom->index_by_id);
	if(dom->index_by_id == NULL) {
		verify_dom_free(dom);
		return false;
	}
	for(size_t i = 0; i <= max_id; ++i) {
		dom->index_by_id[i] = (size_t)-1;
	}
	for(size_t i = 0; i < dom->count; ++i) {
		dom->index_by_id[dom->blocks[i]->id] = i;
	}
	dom->words = (dom->count + 63u) / 64u;
	dom->bits = calloc(dom->count * dom->words, sizeof *dom->bits);
	dom->pred = calloc(dom->count * dom->count, sizeof *dom->pred);
	if(dom->bits == NULL || dom->pred == NULL) {
		verify_dom_free(dom);
		return false;
	}
	for(size_t i = 0; i < dom->count; ++i) {
		CirBlock *block = dom->blocks[i];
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
			if(target == NULL || target->id > max_id) {
				continue;
			}
			size_t to = dom->index_by_id[target->id];
			if(to != (size_t)-1) {
				dom->pred[to * dom->count + i] = true;
			}
		}
	}
	for(size_t i = 0; i < dom->count; ++i) {
		if(i == 0) {
			dom->bits[0] |= 1ULL;
		} else {
			for(size_t j = 0; j < dom->count; ++j) {
				dom->bits[i * dom->words + j / 64u] |=
					1ULL << (j % 64u);
			}
		}
	}
	uint64_t *tmp = calloc(dom->words, sizeof *tmp);
	if(tmp == NULL) {
		verify_dom_free(dom);
		return false;
	}
	bool changed = true;
	while(changed) {
		changed = false;
		for(size_t i = 1; i < dom->count; ++i) {
			bool first = true;
			for(size_t p = 0; p < dom->count; ++p) {
				if(!dom->pred[i * dom->count + p]) {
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
	return true;
}

static bool verify_dom_dominates(const VerifyDom *dom, const CirBlock *a,
								 const CirBlock *b) {
	if(dom == NULL || a == NULL || b == NULL || a->id > dom->max_id ||
	   b->id > dom->max_id) {
		return false;
	}
	size_t ia = dom->index_by_id[a->id];
	size_t ib = dom->index_by_id[b->id];
	if(ia == (size_t)-1 || ib == (size_t)-1) {
		return false;
	}
	return (dom->bits[ib * dom->words + ia / 64u] &
			(1ULL << (ia % 64u))) != 0;
}

static bool ssa_use_valid(const VerifyDom *dom,
						  CirBlock *const *def_block,
						  const long *def_pos, const CirValue *value,
						  const CirBlock *use_block, long use_index) {
	if(value == NULL || value->id == 0 ||
	   value->id > dom->value_limit) {
		return false;
	}
	if(value->kind == CIR_VAL_CONST || value->kind == CIR_VAL_GLOBAL) {
		return true;
	}
	CirBlock *db = def_block[value->id];
	if(db == NULL) {
		return false;
	}
	if(db == use_block) {
		if(def_pos[value->id] < 0) {
			return true;
		}
		if(use_index >= 0 && def_pos[value->id] >= use_index) {
			return false;
		}
		return true;
	}
	return verify_dom_dominates(dom, db, use_block);
}

static bool verify_ssa_function(const CirModule *module,
								const CirFunction *function,
								CirBlock *const *def_block,
								const long *def_pos, FILE *err) {
	bool ok = false;
	VerifyDom dom;
	if(!verify_dom_build(function, module->next_value, &dom)) {
		fprintf(err, "IR verifier: cannot build dominance for '%s'\n", function->name);
		return false;
	}
#define SFAIL(...)                 \
	do {                           \
		fprintf(err, __VA_ARGS__); \
		goto done;                 \
	} while(0)
	dq_foreach(function->blocks, bi) {
		CirBlock *block = dq_at(function->blocks, bi);
		if(block->id > dom.max_id ||
		   dom.index_by_id[block->id] == (size_t)-1) {
			SFAIL("IR verifier: block missing from dominance in '%s'\n",
				  function->name);
		}
		size_t bidx = dom.index_by_id[block->id];
		size_t pred_count = 0;
		for(size_t p = 0; p < dom.count; ++p) {
			if(dom.pred[bidx * dom.count + p]) {
				++pred_count;
			}
		}
		bool saw_non_phi = false;
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op == CIR_PHI) {
				if(saw_non_phi) {
					SFAIL("IR verifier: phi after non-phi in '%s'\n",
						  function->name);
				}
				size_t count = dq_len(inst->phi.values);
				if(count != dq_len(inst->phi.blocks) ||
				   count != pred_count) {
					SFAIL("IR verifier: phi predecessor mismatch in '%s'\n",
						  function->name);
				}
				for(size_t k = 0; k < count; ++k) {
					CirBlock *incoming =
						dq_at(inst->phi.blocks, k);
					if(incoming == NULL || incoming->id > dom.max_id ||
					   dom.index_by_id[incoming->id] == (size_t)-1 ||
					   !dom.pred[bidx * dom.count +
								 dom.index_by_id[incoming->id]]) {
						SFAIL("IR verifier: invalid phi incoming block in '%s'\n",
							  function->name);
					}
					for(size_t q = 0; q < k; ++q) {
						if(dq_at(inst->phi.blocks, q) == incoming) {
							SFAIL("IR verifier: duplicate phi incoming block in '%s'\n",
								  function->name);
						}
					}
					CirValue *value =
						dq_at(inst->phi.values, k);
					if(value == inst->result) {
						continue;
					}
					long term_pos =
						dq_empty(incoming->insts)
							? -1
							: (long)(dq_len(incoming->insts) - 1);
					if(!ssa_use_valid(&dom, def_block, def_pos, value, incoming, term_pos)) {
						SFAIL("IR verifier: phi incoming value not dominated in '%s'\n",
							  function->name);
					}
				}
				continue;
			}
			saw_non_phi = true;
			long use_index = (long)j;
#define CHECK_USE(value)                                                          \
	do {                                                                          \
		if((value) != NULL &&                                                     \
		   !ssa_use_valid(&dom, def_block, def_pos, (value), block, use_index)) { \
			SFAIL("IR verifier: SSA use not dominated in '%s'\n",                 \
				  function->name);                                                \
		}                                                                         \
	} while(0)
			switch(inst->op) {
			case CIR_ALLOCA:
				break;
			case CIR_LOAD:
				CHECK_USE(inst->a);
				break;
			case CIR_STORE:
			case CIR_COPY:
			case CIR_BIN:
			case CIR_CONDBR:
				CHECK_USE(inst->a);
				CHECK_USE(inst->b);
				break;
			case CIR_GEP:
				CHECK_USE(inst->a);
				CHECK_USE(inst->b);
				break;
			case CIR_CALL:
				dq_foreach(inst->args, k) {
					CHECK_USE(dq_at(inst->args, k));
				}
				break;
			case CIR_RET:
				CHECK_USE(inst->a);
				break;
			case CIR_PHI:
				break;
			case CIR_BR:
				break;
			}
#undef CHECK_USE
		}
	}
	ok = true;
done:
#undef SFAIL
	verify_dom_free(&dom);
	return ok;
}

static bool verify_function(const CirModule *module,
							const CirFunction *function,
							CirValue *const *by_id, FILE *err) {
	bool ok = false;
	bool *defined = calloc((size_t)module->next_value + 1, sizeof *defined);
	bool *block_seen = calloc((size_t)module->next_block + 1,
							  sizeof *block_seen);
	CirBlock **def_block = calloc((size_t)module->next_value + 1,
								  sizeof *def_block);
	long *def_pos = malloc(((size_t)module->next_value + 1) * sizeof *def_pos);
	STRMAP_T(int) block_names = NULL;
	if(defined == NULL || block_seen == NULL || def_block == NULL ||
	   def_pos == NULL) {
		free(defined);
		free(block_seen);
		free(def_block);
		free(def_pos);
		return false;
	}
	for(unsigned i = 0; i <= module->next_value; ++i) {
		def_pos[i] = -2;
	}

#define VFAIL(...)                 \
	do {                           \
		fprintf(err, __VA_ARGS__); \
		goto done;                 \
	} while(0)

	if(function->name == NULL || function->ret == NULL ||
	   function->sig == NULL || function->sig->kind != TY_FUNC ||
	   function->sig->func.ret != function->ret ||
	   !type_valid(function->ret) || !type_valid(function->sig) ||
	   dq_empty(function->blocks)) {
		VFAIL("IR verifier: invalid function header\n");
	}
	if(function->entry != dq_front(function->blocks)) {
		VFAIL("IR verifier: entry block is not first in '%s'\n",
			  function->name);
	}
	if(dq_len(function->params) != dq_len(function->sig->func.params)) {
		VFAIL("IR verifier: parameter count mismatch in '%s'\n",
			  function->name);
	}
	dq_foreach(function->sig->func.params, i) {
		Type *expected = dq_at(function->sig->func.params, i);
		CirValue *param = dq_at(function->params, i);
		if(!check_operand(module, by_id, param, err) ||
		   !type_valid(expected) || defined[param->id]) {
			VFAIL("IR verifier: invalid parameter %zu in '%s'\n", i, function->name);
		}
		bool scalar = expected->kind == TY_INT ||
					  expected->kind == TY_FLOAT ||
					  expected->kind == TY_PTR;
		if(param->kind == CIR_VAL_PARAM) {
			if(!scalar || param->type != expected ||
			   value_pointee(param) != NULL) {
				VFAIL("IR verifier: invalid parameter %zu in '%s'\n", i, function->name);
			}
		} else if(param->kind == CIR_VAL_SLOT ||
				  param->kind == CIR_VAL_ADDR) {
			if(param->type == NULL || param->type->kind != TY_PTR ||
			   param->pointee != expected) {
				VFAIL("IR verifier: invalid parameter %zu in '%s'\n", i, function->name);
			}
		} else {
			VFAIL("IR verifier: invalid parameter %zu in '%s'\n", i, function->name);
		}
		defined[param->id] = true;
		def_block[param->id] = function->entry;
		def_pos[param->id] = -1;
	}

	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		if(block->id == 0 || block->id > module->next_block ||
		   block_seen[block->id] || block->name == NULL ||
		   strmap_has(block_names, block->name)) {
			VFAIL("IR verifier: duplicate block in '%s'\n", function->name);
		}
		block_seen[block->id] = true;
		strmap_put_handle(block_names, block->name, (void *)1);
	}

	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		bool saw_non_alloca = false;
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op == CIR_ALLOCA) {
				if(block != function->entry || saw_non_alloca) {
					VFAIL("IR verifier: alloca outside entry prefix in '%s'\n",
						  function->name);
				}
			} else {
				saw_non_alloca = true;
			}
			if(is_terminator(inst) && j + 1 != dq_len(block->insts)) {
				VFAIL("IR verifier: instruction after terminator in '%s'\n",
					  function->name);
			}

			switch(inst->op) {
			case CIR_ALLOCA:
				if(inst->type == NULL || inst->type->kind == TY_VOID ||
				   !type_valid(inst->type) ||
				   inst->result == NULL ||
				   inst->result->kind != CIR_VAL_SLOT ||
				   inst->result->type == NULL ||
				   inst->result->type->kind != TY_PTR ||
				   inst->result->pointee != inst->type ||
				   !check_operand(module, by_id, inst->result, err)) {
					VFAIL("IR verifier: malformed alloca\n");
				}
				if(!define_result(module, by_id, defined, inst, CIR_VAL_SLOT, type_ptr(module->types), err)) {
					VFAIL("IR verifier: malformed alloca result\n");
				}
				break;
			case CIR_LOAD:
				if(inst->type == NULL || !type_is_scalar(inst->type) ||
				   !type_valid(inst->type) || inst->a == NULL ||
				   !check_operand(module, by_id, inst->a, err) ||
				   !type_is_int_or_ptr(inst->a->type) ||
				   (inst->a->type->kind == TY_INT &&
					inst->a->kind != CIR_VAL_TEMP &&
					inst->a->kind != CIR_VAL_PARAM) ||
				   (value_pointee(inst->a) != NULL &&
					value_pointee(inst->a) != inst->type &&
					!(inst->type->kind == TY_INT &&
					  value_pointee(inst->a)->kind == TY_ARRAY))) {
					VFAIL("IR verifier: malformed load\n");
				}
				if(!define_result(module, by_id, defined, inst, CIR_VAL_TEMP, inst->type, err)) {
					VFAIL("IR verifier: malformed load result\n");
				}
				break;
			case CIR_STORE:
				if(inst->result != NULL || inst->type == NULL ||
				   !type_is_scalar(inst->type) || !type_valid(inst->type) ||
				   inst->a == NULL || inst->b == NULL ||
				   !check_operand(module, by_id, inst->a, err) ||
				   !check_operand(module, by_id, inst->b, err) ||
				   !type_is_int_or_ptr(inst->a->type) ||
				   (inst->a->type->kind == TY_INT &&
					inst->a->kind != CIR_VAL_TEMP &&
					inst->a->kind != CIR_VAL_PARAM) ||
				   (value_pointee(inst->a) != NULL &&
					value_pointee(inst->a) != inst->type &&
					!(inst->type->kind == TY_INT &&
					  value_pointee(inst->a)->kind == TY_ARRAY)) ||
				   !types_scalar_compat(inst->b->type, inst->type)) {
					VFAIL("IR verifier: malformed store\n");
				}
				break;
			case CIR_GEP:
				if(inst->type == NULL || inst->type->kind == TY_VOID ||
				   !type_valid(inst->type) || inst->a == NULL ||
				   !check_operand(module, by_id, inst->a, err) ||
				   inst->a->type->kind != TY_PTR ||
				   inst->result == NULL ||
				   inst->result->pointee != inst->type) {
					VFAIL("IR verifier: malformed gep\n");
				}
				if(inst->byte_offset) {
					if(inst->b != NULL &&
					   (!check_operand(module, by_id, inst->b, err) ||
						inst->b->type->kind != TY_INT)) {
						VFAIL("IR verifier: malformed byte gep\n");
					}
				} else {
					if(inst->a->pointee == NULL || inst->offset < 0) {
						VFAIL("IR verifier: malformed gep\n");
					}
					if(inst->b != NULL) {
						if(!check_operand(module, by_id, inst->b, err) ||
						   inst->b->type->kind != TY_INT ||
						   inst->a->pointee->kind != TY_ARRAY ||
						   inst->a->pointee->elem != inst->type) {
							VFAIL("IR verifier: malformed indexed gep\n");
						}
					} else if(inst->a->pointee->kind == TY_STRUCT) {
						bool found = false;
						if(inst->a->pointee->struc == NULL) {
							VFAIL("IR verifier: malformed member gep\n");
						}
						dq_foreach(inst->a->pointee->struc->fields, k) {
							StructField *field = &dq_at(
								inst->a->pointee->struc->fields, k);
							if((int)field->offset == inst->offset &&
							   field->type == inst->type) {
								found = true;
								break;
							}
						}
						if(!found) {
							VFAIL("IR verifier: gep offset has no field\n");
						}
					} else if(inst->a->pointee->kind == TY_ARRAY) {
						unsigned end = (unsigned)inst->offset +
									   type_size(inst->type);
						if(end > type_size(inst->a->pointee)) {
							VFAIL("IR verifier: byte gep leaves the array\n");
						}
					} else {
						VFAIL("IR verifier: malformed offset gep\n");
					}
				}
				if(!define_result(module, by_id, defined, inst, CIR_VAL_ADDR, type_ptr(module->types), err)) {
					VFAIL("IR verifier: malformed gep result\n");
				}
				break;
			case CIR_COPY:
				if(inst->result != NULL || inst->type == NULL ||
				   !type_is_aggregate(inst->type) ||
				   inst->a == NULL || inst->b == NULL ||
				   !check_operand(module, by_id, inst->a, err) ||
				   !check_operand(module, by_id, inst->b, err) ||
				   inst->a->type->kind != TY_PTR ||
				   inst->b->type->kind != TY_PTR ||
				   inst->a->pointee == NULL || inst->b->pointee == NULL ||
				   !types_layout_equal(inst->a->pointee, inst->type) ||
				   !types_layout_equal(inst->b->pointee, inst->type)) {
					VFAIL("IR verifier: malformed copy\n");
				}
				break;
			case CIR_BIN:
				if(inst->a == NULL || inst->b == NULL ||
				   inst->type == NULL ||
				   (inst->type->kind != TY_INT &&
					inst->type->kind != TY_FLOAT) ||
				   !check_operand(module, by_id, inst->a, err) ||
				   !check_operand(module, by_id, inst->b, err) ||
				   !types_scalar_compat(inst->a->type, inst->type) ||
				   !types_scalar_compat(inst->b->type, inst->type)) {
					VFAIL("IR verifier: malformed binary instruction\n");
				}
				if(!define_result(module, by_id, defined, inst, CIR_VAL_TEMP, inst->type, err)) {
					VFAIL("IR verifier: malformed binary result\n");
				}
				break;
			case CIR_CALL:
				if(inst->callee == NULL) {
					VFAIL("IR verifier: call without callee\n");
				}
				if(inst->is_builtin) {
					Type *result_type = type_int(module->types);
					if(strcmp(inst->callee, "read") == 0) {
						if(!dq_empty(inst->args) || inst->result == NULL ||
						   !define_result(module, by_id, defined, inst, CIR_VAL_TEMP, result_type, err)) {
							VFAIL("IR verifier: malformed READ\n");
						}
					} else if(strcmp(inst->callee, "write") == 0) {
						if(dq_len(inst->args) != 1 ||
						   inst->result == NULL) {
							VFAIL("IR verifier: malformed WRITE\n");
						}
						CirValue *arg = dq_front(inst->args);
						if(!check_operand(module, by_id, arg, err) ||
						   !types_scalar_compat(arg->type, result_type) ||
						   !define_result(module, by_id, defined, inst, CIR_VAL_TEMP, result_type, err)) {
							VFAIL("IR verifier: malformed WRITE\n");
						}
					} else {
						VFAIL("IR verifier: unknown builtin\n");
					}
					break;
				}
				const CirFunction *callee = find_function(module,
														  inst->callee);
				if(callee == NULL || callee->sig == NULL ||
				   type_is_aggregate(callee->ret)) {
					VFAIL("IR verifier: call to undefined or unsupported callee\n");
				}
				if(dq_len(inst->args) !=
				   dq_len(callee->sig->func.params)) {
					VFAIL("IR verifier: call arity mismatch\n");
				}
				for(size_t k = 0; k < dq_len(inst->args); ++k) {
					CirValue *arg = dq_at(inst->args, k);
					Type *expected = dq_at(callee->sig->func.params, k);
					if(!check_operand(module, by_id, arg, err)) {
						VFAIL("IR verifier: malformed call argument\n");
					}
					if(type_is_aggregate(expected)) {
						if(arg->type == NULL ||
						   arg->type->kind != TY_PTR) {
							VFAIL("IR verifier: aggregate argument mismatch\n");
						}
					} else if(!types_scalar_compat(arg->type, expected)) {
						VFAIL("IR verifier: call argument type mismatch\n");
					}
				}
				if(callee->ret->kind == TY_VOID) {
					if(inst->result != NULL) {
						VFAIL("IR verifier: void call has a result\n");
					}
				} else if(inst->result == NULL ||
						  !define_result(module, by_id, defined, inst, CIR_VAL_TEMP, callee->ret, err)) {
					VFAIL("IR verifier: malformed call result\n");
				}
				break;
			case CIR_PHI: {
				if(!module->ssa) {
					VFAIL("IR verifier: phi in non-SSA module\n");
				}
				if(inst->result == NULL || inst->type == NULL ||
				   !type_is_scalar(inst->type) ||
				   !type_valid(inst->type) || inst->a != NULL ||
				   inst->b != NULL ||
				   dq_len(inst->phi.values) !=
					   dq_len(inst->phi.blocks)) {
					VFAIL("IR verifier: malformed phi\n");
				}
				dq_foreach(inst->phi.values, k) {
					CirValue *value = dq_at(inst->phi.values, k);
					if(!check_operand(module, by_id, value, err) ||
					   !types_scalar_compat(value->type, inst->type)) {
						VFAIL("IR verifier: malformed phi operand\n");
					}
				}
				dq_foreach(inst->phi.blocks, k) {
					CirBlock *incoming = dq_at(inst->phi.blocks, k);
					if(!block_in_function(function, incoming)) {
						VFAIL("IR verifier: malformed phi block\n");
					}
				}
				if(!define_result(module, by_id, defined, inst, CIR_VAL_TEMP, inst->type, err)) {
					VFAIL("IR verifier: malformed phi result\n");
				}
				break;
			}
			case CIR_BR:
				if(inst->result != NULL ||
				   !block_in_function(function, inst->true_block)) {
					VFAIL("IR verifier: invalid branch target in '%s'\n",
						  function->name);
				}
				break;
			case CIR_CONDBR:
				if(inst->result != NULL || inst->a == NULL ||
				   inst->b == NULL ||
				   !check_operand(module, by_id, inst->a, err) ||
				   !check_operand(module, by_id, inst->b, err) ||
				   !types_scalar_compat(inst->a->type, inst->b->type) ||
				   (inst->a->type->kind != TY_INT &&
					inst->a->type->kind != TY_FLOAT &&
					inst->a->type->kind != TY_PTR) ||
				   !block_in_function(function, inst->true_block) ||
				   !block_in_function(function, inst->false_block)) {
					VFAIL("IR verifier: invalid conditional branch in '%s'\n",
						  function->name);
				}
				break;
			case CIR_RET:
				if(inst->result != NULL) {
					VFAIL("IR verifier: return has a result\n");
				}
				if(function->ret->kind == TY_VOID) {
					if(inst->a != NULL) {
						VFAIL("IR verifier: void return has a value\n");
					}
				} else if(inst->a == NULL ||
						  !check_operand(module, by_id, inst->a, err) ||
						  !types_scalar_compat(inst->a->type, function->ret) ||
						  type_is_aggregate(function->ret)) {
					VFAIL("IR verifier: return type mismatch\n");
				}
				break;
			}
		}
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->result != NULL) {
				def_block[inst->result->id] = block;
				def_pos[inst->result->id] = (long)j;
			}
		}
		if(dq_empty(block->insts) ||
		   !is_terminator(dq_back(block->insts))) {
			VFAIL("IR verifier: block '%s' has no terminator\n",
				  block->name);
		}
	}
	if(module->ssa &&
	   !verify_ssa_function(module, function, def_block, def_pos, err)) {
		goto done;
	}
	ok = true;
done:
	strmap_free_handle(block_names);
	free(defined);
	free(block_seen);
	free(def_block);
	free(def_pos);
#undef VFAIL
	return ok;
}

bool cir_verify(const CirModule *module, FILE *err) {
	if(module == NULL || err == NULL || module->types == NULL) {
		return false;
	}
	bool ok = false;
	CirValue **by_id = calloc((size_t)module->next_value + 1,
							  sizeof *by_id);
	STRMAP_T(int) names = NULL;
	if(by_id == NULL) {
		return false;
	}
	dq_foreach(module->values, i) {
		CirValue *value = dq_at(module->values, i);
		if(value->id == 0 || value->id > module->next_value ||
		   by_id[value->id] != NULL || value->name == NULL ||
		   !value_has_valid_type(value)) {
			fprintf(err, "IR verifier: malformed or duplicate value\n");
			goto done;
		}
		by_id[value->id] = value;
		switch(value->kind) {
		case CIR_VAL_TEMP:
			if(value_pointee(value) != NULL) {
				fprintf(err, "IR verifier: scalar value has a pointee\n");
				goto done;
			}
			break;
		case CIR_VAL_PARAM:
			if(value_pointee(value) != NULL ||
			   !type_is_scalar(value->type)) {
				fprintf(err, "IR verifier: malformed parameter value\n");
				goto done;
			}
			break;
		case CIR_VAL_CONST:
			break;
		case CIR_VAL_ADDR:
		case CIR_VAL_SLOT:
		case CIR_VAL_GLOBAL: {
			Type *pointee = value_pointee(value);
			if(value->type->kind != TY_PTR || pointee == NULL ||
			   pointee->kind == TY_VOID) {
				fprintf(err, "IR verifier: malformed address value\n");
				goto done;
			}
			break;
		}
		}
	}
	dq_foreach(module->globals, i) {
		CirGlobal *global = &dq_at(module->globals, i);
		if(global->name == NULL || strmap_has(names, global->name) ||
		   global->type == NULL || global->type->kind == TY_VOID ||
		   !type_valid(global->type) || type_size(global->type) == 0 ||
		   global->value == NULL ||
		   global->value->kind != CIR_VAL_GLOBAL ||
		   global->value->type == NULL ||
		   global->value->type->kind != TY_PTR ||
		   global->value->pointee != global->type ||
		   global->value->id > module->next_value ||
		   by_id[global->value->id] != global->value) {
			fprintf(err, "IR verifier: malformed or duplicate global\n");
			goto done;
		}
		strmap_put_handle(names, global->name, (void *)1);
		if(global->initializer != NULL &&
		   (global->initializer->kind != CIR_VAL_CONST ||
			global->initializer->type != global->type)) {
			fprintf(err, "IR verifier: malformed global initializer\n");
			goto done;
		}
	}
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
		if(function->name == NULL || strmap_has(names, function->name)) {
			fprintf(err, "IR verifier: duplicate function name\n");
			goto done;
		}
		strmap_put_handle(names, function->name, (void *)1);
		if(!verify_function(module, function, by_id, err)) {
			goto done;
		}
	}
	for(unsigned i = 0; i <= module->next_value; ++i) {
		if(i != 0 && by_id[i] == NULL) {
			fprintf(err, "IR verifier: value id gap\n");
			goto done;
		}
	}
	ok = true;
done:
	strmap_free_handle(names);
	free(by_id);
	return ok;
}
