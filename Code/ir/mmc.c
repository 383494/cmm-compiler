#include "mmc.h"

#include "ir/types.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct Emit {
	FILE *out;
	const CirModule *module;
	DEQUE_T(char *) owned;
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
	return emit_format(emit, "e%u", ++emit->next_temp);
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
	case CIR_VAL_CONST:
		break;
	}
	emit->ok = false;
	return "#0";
}

static const char *load_text(Emit *emit, const CirValue *value) {
	if(value == NULL) {
		emit->ok = false;
		return "#0";
	}
	if(value->kind == CIR_VAL_SLOT || value->kind == CIR_VAL_GLOBAL) {
		return value->name;
	}
	if(value->kind == CIR_VAL_ADDR || value->kind == CIR_VAL_TEMP) {
		return emit_format(emit, "*%s", value->name);
	}
	if(value->kind == CIR_VAL_PARAM) {
		return value->name;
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
	if(value->kind == CIR_VAL_ADDR || value->kind == CIR_VAL_TEMP) {
		return emit_format(emit, "*%s", value->name);
	}
	emit->ok = false;
	return "#0";
}


static const char *arg_text(Emit *emit, const CirValue *value) {
	Type *pointee = value != NULL ? address_pointee(value) : NULL;
	if(pointee != NULL && type_is_aggregate(pointee)) {
		return addr_text(emit, value);
	}
	return value != NULL ? value->name : "#0";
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
		return type_is_aggregate(
			dq_at(callee->sig->func.params, index));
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
	return value != NULL ? value->name : "#0";
}

static void emit_call(Emit *emit, const CirInst *inst) {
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
			if(inst->result != NULL) {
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

static void emit_inst(Emit *emit, const CirInst *inst) {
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
		emit_line(emit, "%s := %s", store_text(emit, inst->a), inst->b->name);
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
		emit_line(emit, "%s := %s %s %s", inst->result->name, inst->a->name, bin_text(inst->bin), inst->b->name);
		return;
	case CIR_CALL:
		emit_call(emit, inst);
		return;
	case CIR_PHI:
		emit_unsupported(emit, "SSA phi reached MMC emitter");
		return;
	case CIR_BR:
		if(inst->true_block == NULL) {
			emit->ok = false;
			return;
		}
		emit_line(emit, "GOTO %s", inst->true_block->name);
		return;
	case CIR_CONDBR:
		if(inst->a == NULL || inst->b == NULL ||
		   inst->true_block == NULL || inst->false_block == NULL) {
			emit->ok = false;
			return;
		}
		emit_line(emit, "IF %s %s %s GOTO %s", inst->a->name, cmp_text(inst->cmp), inst->b->name, inst->true_block->name);
		emit_line(emit, "GOTO %s", inst->false_block->name);
		return;
	case CIR_RET:
		emit_line(emit, "RETURN %s", inst->a != NULL ? inst->a->name : "#0");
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
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		if(block != function->entry) {
			emit_line(emit, "LABEL %s :", block->name);
		}
		dq_foreach(block->insts, j) {
			emit_inst(emit, dq_at(block->insts, j));
		}
	}
}

static bool emit_visit(Emit *emit, const CirFunction *function,
					   unsigned char *state,
					   DEQUE_T(const CirFunction *) *ordered) {
	if(function == NULL || function->id > emit->module->next_function) {
		emit->ok = false;
		return false;
	}
	if(state[function->id] == 2) {
		return true;
	}
	if(state[function->id] == 1) {
		emit_unsupported(emit,
						 "mutually recursive functions are unsupported");
		return false;
	}
	state[function->id] = 1;
	dq_foreach(function->blocks, bi) {
		CirBlock *block = dq_at(function->blocks, bi);
		dq_foreach(block->insts, ii) {
			CirInst *inst = dq_at(block->insts, ii);
			if(inst->op != CIR_CALL || inst->is_builtin) {
				continue;
			}
			if(inst->callee == NULL) {
				emit->ok = false;
				return false;
			}
			if(strcmp(inst->callee, function->name) == 0) {
				continue;
			}
			const CirFunction *callee =
				find_function(emit->module, inst->callee);
			if(callee == NULL) {
				emit_unsupported(emit, "call to undefined function");
				return false;
			}
			if(!emit_visit(emit, callee, state, ordered)) {
				return false;
			}
		}
	}
	state[function->id] = 2;
	dq_push_back_handle(*ordered, function);
	return true;
}

bool cir_emit_mmc(FILE *out, const CirModule *module) {
	if(out == NULL || module == NULL) {
		return false;
	}
	Emit emit = {.out = out, .module = module, .ok = true};
	if(module_has_scalar_float(module)) {
		emit_unsupported(&emit, "scalar float types are not supported");
		return false;
	}
	const CirFunction *main_function = find_function(module, "main");
	if(main_function == NULL) {
		emit_unsupported(&emit, "missing main function");
		return false;
	}
	unsigned char *state =
		calloc((size_t)module->next_function + 1, sizeof *state);
	if(state == NULL) {
		abort();
	}
	DEQUE_T(const CirFunction *) ordered = NULL;
	bool ordered_ok = true;
	dq_foreach(module->functions, i) {
		if(!emit_visit(&emit, dq_at(module->functions, i), state, &ordered)) {
			ordered_ok = false;
			break;
		}
	}
	if(ordered_ok) {
		dq_foreach(ordered, i) {
			emit_function(&emit, dq_at(ordered, i), module);
		}
	}
	free(state);
	dq_free_handle(ordered);
	dq_foreach(emit.owned, i) {
		free(dq_at(emit.owned, i));
	}
	dq_free_handle(emit.owned);
	return emit.ok;
}
