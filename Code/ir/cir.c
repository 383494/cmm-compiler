#include "cir.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

CirModule *cir_module_new(void) {
	CirModule *module = calloc(1, sizeof *module);
	if(module == NULL) {
		abort();
	}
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

CirFunction *cir_function_new(CirModule *module, const char *name, Type *ret) {
	CirFunction *function = cir_alloc(module, sizeof *function);
	function->id = ++module->next_function;
	function->name = cir_strdup(module, name);
	function->ret = ret;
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
						const char *name, Type *type) {
	CirValue *value = cir_alloc(module, sizeof *value);
	value->id = ++module->next_value;
	value->name = cir_strdup(module, name);
	value->type = type;
	value->kind = kind;
	return value;
}

CirInst *cir_inst_new(CirModule *module, CirOp op) {
	CirInst *inst = cir_alloc(module, sizeof *inst);
	inst->op = op;
	return inst;
}

CirGlobal *cir_global_new(CirModule *module, const char *name, Type *type,
						  CirValue *slot) {
	CirGlobal global = {
		.name = cir_strdup(module, name),
		.type = type,
		.slot = slot,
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
				dq_free_handle(inst->args);
			}
			dq_free_handle(block->insts);
		}
		dq_free_handle(function->blocks);
		dq_free_handle(function->params);
	}
	dq_free_handle(module->functions);
	dq_free_handle(module->globals);
	dq_foreach(module->owned, i) {
		free(dq_at(module->owned, i));
	}
	dq_free_handle(module->owned);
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
		fprintf(out, "global %s : %u\n", global->name, type_size(global->type));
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

static bool verify_function(const CirFunction *function, FILE *err) {
	if(function->name == NULL || dq_empty(function->blocks)) {
		fprintf(err, "IR verifier: function has no blocks\n");
		return false;
	}
	if(function->entry != dq_front(function->blocks)) {
		fprintf(err, "IR verifier: entry block is not first in '%s'\n", function->name);
		return false;
	}
	STRMAP_T(int) block_names = NULL;
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		if(block->name == NULL || strmap_has(block_names, block->name)) {
			fprintf(err, "IR verifier: duplicate block name in '%s'\n", function->name);
			strmap_free_handle(block_names);
			return false;
		}
		strmap_put_handle(block_names, block->name, (void *)1);
	}
	strmap_free_handle(block_names);

	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		bool saw_non_alloca = false;
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op == CIR_ALLOCA) {
				if(block != function->entry || saw_non_alloca) {
					fprintf(err, "IR verifier: alloca outside entry prefix in '%s'\n", function->name);
					return false;
				}
			} else {
				saw_non_alloca = true;
			}
			if(is_terminator(inst)) {
				if(j + 1 != dq_len(block->insts)) {
					fprintf(err, "IR verifier: instruction after terminator in '%s'\n", function->name);
					return false;
				}
			}
			switch(inst->op) {
			case CIR_ALLOCA:
				if(inst->result == NULL || inst->type == NULL) {
					fprintf(err, "IR verifier: malformed alloca\n");
					return false;
				}
				break;
			case CIR_LOAD:
				if(inst->result == NULL || inst->a == NULL) {
					fprintf(err, "IR verifier: malformed load\n");
					return false;
				}
				break;
			case CIR_STORE:
				if(inst->a == NULL || inst->b == NULL) {
					fprintf(err, "IR verifier: malformed store\n");
					return false;
				}
				break;
			case CIR_GEP:
				if(inst->result == NULL || inst->a == NULL ||
				   inst->type == NULL || inst->offset < 0) {
					fprintf(err, "IR verifier: malformed gep\n");
					return false;
				}
				break;
			case CIR_COPY:
				if(inst->a == NULL || inst->b == NULL || inst->type == NULL) {
					fprintf(err, "IR verifier: malformed copy\n");
					return false;
				}
				break;
			case CIR_BIN:
				if(inst->result == NULL || inst->a == NULL || inst->b == NULL) {
					fprintf(err, "IR verifier: malformed binary instruction\n");
					return false;
				}
				break;
			case CIR_CALL:
				if(inst->callee == NULL) {
					fprintf(err, "IR verifier: call without callee\n");
					return false;
				}
				dq_foreach(inst->args, k) {
					if(dq_at(inst->args, k) == NULL) {
						fprintf(err, "IR verifier: null call argument\n");
						return false;
					}
				}
				break;
			case CIR_BR:
				if(!block_in_function(function, inst->true_block)) {
					fprintf(err, "IR verifier: invalid branch target in '%s'\n", function->name);
					return false;
				}
				break;
			case CIR_CONDBR:
				if(inst->a == NULL || inst->b == NULL ||
				   !block_in_function(function, inst->true_block) ||
				   !block_in_function(function, inst->false_block)) {
					fprintf(err, "IR verifier: invalid conditional branch in '%s'\n", function->name);
					return false;
				}
				break;
			case CIR_RET:
				break;
			}
		}
		if(dq_empty(block->insts) ||
		   !is_terminator(dq_back(block->insts))) {
			fprintf(err, "IR verifier: block '%s' has no terminator\n", block->name);
			return false;
		}
	}
	return true;
}

bool cir_verify(const CirModule *module, FILE *err) {
	if(module == NULL || err == NULL) {
		return false;
	}
	STRMAP_T(int) function_names = NULL;
	STRMAP_T(int) global_names = NULL;
	dq_foreach(module->globals, i) {
		CirGlobal *global = &dq_at(module->globals, i);
		if(global->name == NULL || global->type == NULL || global->slot == NULL ||
		   strmap_has(global_names, global->name)) {
			fprintf(err, "IR verifier: malformed or duplicate global\n");
			strmap_free_handle(function_names);
			strmap_free_handle(global_names);
			return false;
		}
		strmap_put_handle(global_names, global->name, (void *)1);
	}
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
		if(function->name == NULL ||
		   strmap_has(function_names, function->name)) {
			fprintf(err, "IR verifier: duplicate function name\n");
			strmap_free_handle(function_names);
			strmap_free_handle(global_names);
			return false;
		}
		strmap_put_handle(function_names, function->name, (void *)1);
		if(!verify_function(function, err)) {
			strmap_free_handle(function_names);
			strmap_free_handle(global_names);
			return false;
		}
	}
	strmap_free_handle(function_names);
	strmap_free_handle(global_names);
	return true;
}
