#include "emit.h"

#include "ir/types.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct Emit {
	FILE *out;
	DEQUE_T(char *) owned;
	unsigned next_temp;
	bool ok;
} Emit;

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
		return emit_format(emit, "&%s", value->name);
	case CIR_VAL_ADDR:
	case CIR_VAL_TEMP:
		return value->name;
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
	if(value->kind == CIR_VAL_SLOT) {
		return value->name;
	}
	if(value->kind == CIR_VAL_ADDR || value->kind == CIR_VAL_TEMP) {
		return emit_format(emit, "*%s", value->name);
	}
	return value->name;
}

static const char *store_text(Emit *emit, const CirValue *value) {
	if(value == NULL) {
		emit->ok = false;
		return "#0";
	}
	if(value->kind == CIR_VAL_SLOT) {
		return value->name;
	}
	if(value->kind == CIR_VAL_ADDR || value->kind == CIR_VAL_TEMP) {
		return emit_format(emit, "*%s", value->name);
	}
	emit->ok = false;
	return "#0";
}

static const char *arg_text(Emit *emit, const CirValue *value) {
	if(value != NULL && value->type != NULL &&
	   (value->type->kind == TY_ARRAY || value->type->kind == TY_STRUCT)) {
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
		if(offset == 0 && inst->b->kind == CIR_VAL_SLOT) {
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
		if(offset == 0 && inst->a->kind == CIR_VAL_SLOT) {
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

static void emit_call(Emit *emit, const CirInst *inst) {
	if(inst->callee == NULL) {
		emit->ok = false;
		return;
	}
	if(strcmp(inst->callee, "read") == 0) {
		if(inst->result == NULL) {
			emit->ok = false;
			return;
		}
		emit_line(emit, "READ %s", inst->result->name);
		return;
	}
	if(strcmp(inst->callee, "write") == 0) {
		if(dq_empty(inst->args)) {
			emit->ok = false;
			return;
		}
		emit_line(emit, "WRITE %s", arg_text(emit, dq_front(inst->args)));
		return;
	}
	for(size_t i = dq_len(inst->args); i > 0; --i) {
		emit_line(emit, "ARG %s", arg_text(emit, dq_at(inst->args, i - 1)));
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
		if(inst->type->kind == TY_ARRAY || inst->type->kind == TY_STRUCT) {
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

static void emit_function(Emit *emit, const CirFunction *function) {
	emit_line(emit, "FUNCTION %s :", function->name);
	dq_foreach(function->params, i) {
		CirValue *param = dq_at(function->params, i);
		emit_line(emit, "PARAM %s", param->name);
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

bool cir_emit_mmc(FILE *out, const CirModule *module) {
	if(out == NULL || module == NULL) {
		return false;
	}
	Emit emit = {.out = out, .ok = true};
	const CirFunction *main_function = NULL;
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
		if(strcmp(function->name, "main") == 0) {
			main_function = function;
			break;
		}
	}
	if(main_function != NULL) {
		emit_function(&emit, main_function);
	}
	dq_foreach(module->functions, i) {
		CirFunction *function = dq_at(module->functions, i);
		if(function != main_function) {
			emit_function(&emit, function);
		}
	}
	dq_foreach(emit.owned, i) {
		free(dq_at(emit.owned, i));
	}
	dq_free_handle(emit.owned);
	return emit.ok;
}
