#include "mmc.h"

#include "ir/types.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct Emit {
	FILE *out;
	const CirModule *module;
	DEQUE_T(char *) owned;
	STRMAP_T(int) used_names;
	unsigned next_temp;
	bool ok;
} Emit;

static Type *address_pointee(const CirValue *value) {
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

static bool value_has_scalar_float(const CirValue *value) {
	if(value == NULL) {
		return false;
	}
	if(value->type != NULL && value->type->kind == TY_FLOAT) {
		return true;
	}
	Type *pointee = address_pointee(value);
	return pointee != NULL && pointee->kind == TY_FLOAT;
}

static bool module_has_scalar_float(const CirModule *module) {
	dq_foreach(module->values, i) {
		if(value_has_scalar_float(dq_at(module->values, i))) {
			return true;
		}
	}
	dq_foreach(module->globals, i) {
		CirGlobal *global = &dq_at(module->globals, i);
		if(global->type != NULL && global->type->kind == TY_FLOAT) {
			return true;
		}
	}
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
		if(function->ret != NULL && function->ret->kind == TY_FLOAT) {
			return true;
		}
		if(function->sig == NULL) {
			continue;
		}
		dq_foreach(function->sig->func.params, j) {
			Type *param = dq_at(function->sig->func.params, j);
			if(param->kind == TY_FLOAT) {
				return true;
			}
		}
	}
	return false;
}

static void emit_unsupported(Emit *emit, const char *message) {
	if(emit->ok) {
		fprintf(stderr, "MMC emitter: %s\n", message);
	}
	emit->ok = false;
}

static void *emit_alloc(Emit *emit, size_t size) {
	void *block = malloc(size);
	if(block == NULL) {
		abort();
	}
	dq_push_back_handle(emit->owned, block);
	return block;
}

static char *emit_format(Emit *emit, const char *format, ...) {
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
	char *text = emit_alloc(emit, (size_t)length + 1);
	vsnprintf(text, (size_t)length + 1, format, args);
	va_end(args);
	return text;
}

static void emit_line(Emit *emit, const char *format, ...) {
	if(!emit->ok) {
		return;
	}
	va_list args;
	va_start(args, format);
	if(vfprintf(emit->out, format, args) < 0) {
		emit->ok = false;
	}
	va_end(args);
	if(fputc('\n', emit->out) == EOF) {
		emit->ok = false;
	}
}

static const char *new_temp(Emit *emit) {
	for(;;) {
		const char *name = emit_format(emit, "e%u", ++emit->next_temp);
		if(!strmap_has(emit->used_names, name)) {
			strmap_put_handle(emit->used_names, name, (void *)1);
			return name;
		}
	}
}

static const char *addr_text(Emit *emit, const CirValue *value) {
	if(value == NULL) {
		emit->ok = false;
		return "#0";
	}
	switch(value->kind) {
	case CIR_VAL_SLOT:
	case CIR_VAL_GLOBAL:
		return emit_format(emit, "&%s", value->name);
	case CIR_VAL_ADDR:
	case CIR_VAL_TEMP:
		return value->name;
	case CIR_VAL_PARAM:
		if(value->type != NULL && value->type->kind == TY_PTR) {
			return value->name;
		}
		break;
	case CIR_VAL_CONST:
		break;
	}
	emit->ok = false;
	return "#0";
}

static const char *value_text(Emit *emit, const CirValue *value) {
	if(value == NULL) {
		emit->ok = false;
		return "#0";
	}
	if(value->kind == CIR_VAL_SLOT || value->kind == CIR_VAL_GLOBAL) {
		return emit_format(emit, "&%s", value->name);
	}
	return value->name;
}

static const char *load_text(Emit *emit, const CirValue *value) {
	if(value == NULL) {
		emit->ok = false;
		return "#0";
	}
	if(value->kind == CIR_VAL_SLOT || value->kind == CIR_VAL_GLOBAL) {
		return value->name;
	}
	if(value->kind == CIR_VAL_ADDR || value->kind == CIR_VAL_TEMP ||
	   value->kind == CIR_VAL_PARAM) {
		return emit_format(emit, "*%s", value->name);
	}
	return value->name;
}

static const char *store_text(Emit *emit, const CirValue *value) {
	if(value == NULL) {
		emit->ok = false;
		return "#0";
	}
	if(value->kind == CIR_VAL_SLOT || value->kind == CIR_VAL_GLOBAL) {
		return value->name;
	}
	if(value->kind == CIR_VAL_ADDR || value->kind == CIR_VAL_TEMP ||
	   value->kind == CIR_VAL_PARAM) {
		return emit_format(emit, "*%s", value->name);
	}
	emit->ok = false;
	return "#0";
}


static const char *arg_text(Emit *emit, const CirValue *value) {
	return value_text(emit, value);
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
		return "+";
	}
}

static CirCmp invert_cmp(CirCmp cmp) {
	switch(cmp) {
	case CIR_EQ:
		return CIR_NE;
	case CIR_NE:
		return CIR_EQ;
	case CIR_LT:
		return CIR_GE;
	case CIR_LE:
		return CIR_GT;
	case CIR_GT:
		return CIR_LE;
	case CIR_GE:
		return CIR_LT;
	}
	return CIR_NE;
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
		return "==";
	}
}

static bool is_named_storage(const CirValue *value) {
	return value != NULL &&
		   (value->kind == CIR_VAL_SLOT || value->kind == CIR_VAL_GLOBAL);
}

static void emit_copy(Emit *emit, const CirInst *inst) {
	unsigned size = type_size(inst->type);
	if(size == 0 || size % 4 != 0) {
		emit->ok = false;
		return;
	}
	const char *src = addr_text(emit, inst->b);
	const char *dst = addr_text(emit, inst->a);
	for(unsigned offset = 0; offset < size; offset += 4) {
		const char *source;
		if(offset == 0 && is_named_storage(inst->b)) {
			source = inst->b->name;
		} else if(offset == 0) {
			source = load_text(emit, inst->b);
		} else {
			const char *address = new_temp(emit);
			emit_line(emit, "%s := %s + #%u", address, src, offset);
			source = emit_format(emit, "*%s", address);
		}
		const char *value = new_temp(emit);
		emit_line(emit, "%s := %s", value, source);
		if(offset == 0 && is_named_storage(inst->a)) {
			emit_line(emit, "%s := %s", inst->a->name, value);
		} else if(offset == 0) {
			emit_line(emit, "%s := %s", store_text(emit, inst->a), value);
		} else {
			const char *address = new_temp(emit);
			emit_line(emit, "%s := %s + #%u", address, dst, offset);
			emit_line(emit, "*%s := %s", address, value);
		}
	}
}

static void emit_gep(Emit *emit, const CirInst *inst) {
	const char *base = addr_text(emit, inst->a);
	if(inst->byte_offset) {
		if(inst->b == NULL) {
			if(inst->offset == 0) {
				emit_line(emit, "%s := %s", inst->result->name, base);
			} else if(inst->offset > 0) {
				emit_line(emit, "%s := %s + #%d", inst->result->name, base, inst->offset);
			} else {
				emit_line(emit, "%s := %s - #%ld", inst->result->name, base, -(long)inst->offset);
			}
			return;
		}
		emit_line(emit, "%s := %s + %s", inst->result->name, base, inst->b->name);
		return;
	}
	if(inst->b == NULL) {
		if(inst->offset == 0) {
			emit_line(emit, "%s := %s", inst->result->name, base);
		} else {
			emit_line(emit, "%s := %s + #%d", inst->result->name, base, inst->offset);
		}
		return;
	}
	unsigned stride = type_size(inst->type);
	if(stride == 0) {
		emit->ok = false;
		return;
	}
	if(inst->b->kind == CIR_VAL_CONST && inst->b->name[0] == '#') {
		long index = strtol(inst->b->name + 1, NULL, 10);
		long offset = index * (long)stride;
		if(offset == 0) {
			emit_line(emit, "%s := %s", inst->result->name, base);
		} else {
			emit_line(emit, "%s := %s + #%ld", inst->result->name, base, offset);
		}
		return;
	}
	const char *scaled = new_temp(emit);
	emit_line(emit, "%s := %s * #%u", scaled, inst->b->name, stride);
	emit_line(emit, "%s := %s + %s", inst->result->name, base, scaled);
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

static bool argument_is_address(const Emit *emit, const CirInst *inst,
								size_t index, const CirValue *value) {
	const CirFunction *callee =
		emit->module != NULL && inst->callee != NULL
			? find_function(emit->module, inst->callee)
			: NULL;
	if(callee != NULL && callee->sig != NULL &&
	   index < dq_len(callee->sig->func.params)) {
		Type *param = dq_at(callee->sig->func.params, index);
		return param->kind == TY_PTR || type_is_aggregate(param);
	}
	Type *pointee = value != NULL ? address_pointee(value) : NULL;
	return pointee != NULL && type_is_aggregate(pointee);
}

static const char *call_arg_text(Emit *emit, const CirInst *inst,
								 size_t index) {
	if(index >= dq_len(inst->args)) {
		emit->ok = false;
		return "#0";
	}
	CirValue *value = dq_at(inst->args, index);
	if(argument_is_address(emit, inst, index, value)) {
		return addr_text(emit, value);
	}
	return value_text(emit, value);
}

static bool value_is_used_in_function(const CirFunction *function,
									  const CirValue *target) {
	if(function == NULL || target == NULL) {
		return false;
	}
	dq_foreach(function->blocks, bi) {
		CirBlock *block = dq_at(function->blocks, bi);
		dq_foreach(block->insts, ji) {
			CirInst *inst = dq_at(block->insts, ji);
			if(inst->a == target || inst->b == target) {
				return true;
			}
			if(inst->op == CIR_CALL) {
				dq_foreach(inst->args, k) {
					if(dq_at(inst->args, k) == target) {
						return true;
					}
				}
			} else if(inst->op == CIR_PHI) {
				dq_foreach(inst->phi.values, k) {
					if(dq_at(inst->phi.values, k) == target) {
						return true;
					}
				}
			}
		}
	}
	return false;
}

static void emit_call(Emit *emit, const CirFunction *function,
					  const CirInst *inst) {
	if(inst->callee == NULL) {
		emit->ok = false;
		return;
	}
	if(inst->is_builtin) {
		if(strcmp(inst->callee, "read") == 0) {
			if(inst->result == NULL || !dq_empty(inst->args)) {
				emit->ok = false;
				return;
			}
			emit_line(emit, "READ %s", inst->result->name);
			return;
		}
		if(strcmp(inst->callee, "write") == 0) {
			if(dq_len(inst->args) != 1) {
				emit->ok = false;
				return;
			}
			emit_line(emit, "WRITE %s", arg_text(emit, dq_front(inst->args)));
			if(inst->result != NULL &&
			   value_is_used_in_function(function, inst->result)) {
				emit_line(emit, "%s := #0", inst->result->name);
			}
			return;
		}
		emit_unsupported(emit, "unknown builtin");
		return;
	}
	for(size_t i = dq_len(inst->args); i > 0; --i) {
		emit_line(emit, "ARG %s", call_arg_text(emit, inst, i - 1));
	}
	if(inst->result == NULL) {
		emit->ok = false;
		return;
	}
	emit_line(emit, "%s := CALL %s", inst->result->name, inst->callee);
}

static void emit_inst(Emit *emit, const CirFunction *function,
					  const CirInst *inst, const CirBlock *next_block) {
	switch(inst->op) {
	case CIR_ALLOCA:
		if(inst->result == NULL || inst->type == NULL) {
			emit->ok = false;
			return;
		}
		if(type_is_aggregate(inst->type)) {
			emit_line(emit, "DEC %s %u", inst->result->name, type_size(inst->type));
		}
		return;
	case CIR_LOAD:
		if(inst->result == NULL || inst->a == NULL) {
			emit->ok = false;
			return;
		}
		emit_line(emit, "%s := %s", inst->result->name, load_text(emit, inst->a));
		return;
	case CIR_STORE:
		if(inst->a == NULL || inst->b == NULL) {
			emit->ok = false;
			return;
		}
		emit_line(emit, "%s := %s", store_text(emit, inst->a), value_text(emit, inst->b));
		return;
	case CIR_GEP:
		emit_gep(emit, inst);
		return;
	case CIR_COPY:
		emit_copy(emit, inst);
		return;
	case CIR_BIN:
		if(inst->result == NULL || inst->a == NULL || inst->b == NULL) {
			emit->ok = false;
			return;
		}
		emit_line(emit, "%s := %s %s %s", inst->result->name, value_text(emit, inst->a), bin_text(inst->bin), value_text(emit, inst->b));
		return;
	case CIR_CALL:
		emit_call(emit, function, inst);
		return;
	case CIR_PHI:
		emit_unsupported(emit, "SSA phi reached MMC emitter");
		return;
	case CIR_BR:
		if(inst->true_block == NULL) {
			emit->ok = false;
			return;
		}
		if(inst->true_block != next_block) {
			emit_line(emit, "GOTO %s", inst->true_block->name);
		}
		return;
	case CIR_CONDBR:
		if(inst->a == NULL || inst->b == NULL ||
		   inst->true_block == NULL || inst->false_block == NULL) {
			emit->ok = false;
			return;
		}
		if(inst->false_block == next_block) {
			emit_line(emit, "IF %s %s %s GOTO %s", value_text(emit, inst->a), cmp_text(inst->cmp), value_text(emit, inst->b), inst->true_block->name);
		} else if(inst->true_block == next_block) {
			emit_line(emit, "IF %s %s %s GOTO %s", value_text(emit, inst->a), cmp_text(invert_cmp(inst->cmp)), value_text(emit, inst->b), inst->false_block->name);
		} else {
			emit_line(emit, "IF %s %s %s GOTO %s", value_text(emit, inst->a), cmp_text(inst->cmp), value_text(emit, inst->b), inst->true_block->name);
			emit_line(emit, "GOTO %s", inst->false_block->name);
		}
		return;
	case CIR_RET:
		emit_line(emit, "RETURN %s", inst->a != NULL ? value_text(emit, inst->a) : "#0");
		return;
	}
}

static void emit_globals(Emit *emit, const CirModule *module) {
	dq_foreach(module->globals, i) {
		CirGlobal *global = &dq_at(module->globals, i);
		if(type_is_aggregate(global->type)) {
			if(global->initializer != NULL) {
				emit_unsupported(
					emit, "non-zero aggregate global initializer");
				return;
			}
			emit_line(emit, "DEC %s %u", global->name, type_size(global->type));
		} else if(global->initializer != NULL) {
			if(global->initializer->kind != CIR_VAL_CONST) {
				emit_unsupported(emit,
								 "non-constant global initializer");
				return;
			}
			emit_line(emit, "%s := %s", global->name, global->initializer->name);
		} else {
			emit_line(emit, "%s := #0", global->name);
		}
	}
}

static bool block_needs_label(const CirFunction *function,
							  const CirBlock *target) {
	if(target == function->entry) {
		return false;
	}
	size_t count = dq_len(function->blocks);
	for(size_t i = 0; i < count; ++i) {
		CirBlock *block = dq_at(function->blocks, i);
		CirBlock *next_block =
			i + 1 < count ? dq_at(function->blocks, i + 1) : NULL;
		if(dq_empty(block->insts)) {
			continue;
		}
		CirInst *term = dq_back(block->insts);
		if(term->op == CIR_BR) {
			if(term->true_block == target && term->true_block != next_block) {
				return true;
			}
		} else if(term->op == CIR_CONDBR) {
			if(term->false_block == next_block) {
				if(term->true_block == target) {
					return true;
				}
			} else if(term->true_block == next_block) {
				if(term->false_block == target) {
					return true;
				}
			} else {
				if(term->true_block == target || term->false_block == target) {
					return true;
				}
			}
		}
	}
	return false;
}

static void emit_function(Emit *emit, const CirFunction *function,
						  const CirModule *module) {
	emit_line(emit, "FUNCTION %s :", function->name);
	dq_foreach(function->params, i) {
		CirValue *param = dq_at(function->params, i);
		emit_line(emit, "PARAM %s", param->name);
	}
	if(strcmp(function->name, "main") == 0) {
		emit_globals(emit, module);
	}
	size_t block_count = dq_len(function->blocks);
	for(size_t i = 0; i < block_count; ++i) {
		CirBlock *block = dq_at(function->blocks, i);
		CirBlock *next_block =
			i + 1 < block_count ? dq_at(function->blocks, i + 1) : NULL;
		if(block_needs_label(function, block)) {
			emit_line(emit, "LABEL %s :", block->name);
		}
		dq_foreach(block->insts, j) {
			emit_inst(emit, function, dq_at(block->insts, j), next_block);
		}
	}
}

bool cir_emit_mmc(FILE *out, const CirModule *module) {
	if(out == NULL || module == NULL) {
		return false;
	}
	Emit emit = {.out = out, .module = module, .ok = true};
	dq_foreach(module->values, i) {
		CirValue *v = dq_at(module->values, i);
		if(v != NULL && v->name != NULL) {
			strmap_put_handle(emit.used_names, v->name, (void *)1);
		}
	}
	if(module_has_scalar_float(module)) {
		emit_unsupported(&emit, "scalar float types are not supported");
		strmap_free_handle(emit.used_names);
		return false;
	}
	const CirFunction *main_function = NULL;
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
		if(strcmp(function->name, "main") == 0) {
			main_function = function;
			break;
		}
	}
	if(main_function != NULL) {
		emit_function(&emit, main_function, module);
	}
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
		if(function != main_function) {
			emit_function(&emit, function, module);
		}
	}
	strmap_free_handle(emit.used_names);
	dq_foreach(emit.owned, i) {
		free(dq_at(emit.owned, i));
	}
	dq_free_handle(emit.owned);
	return emit.ok;
}
