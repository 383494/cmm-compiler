#include "llvm.h"

#include "ir/types.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct Llvm {
	FILE *out;
	DEQUE_T(char *) owned;
	unsigned next_temp;
	bool ok;
} Llvm;

static void llvm_error(Llvm *llvm, const char *message) {
	if(llvm->ok) {
		fprintf(stderr, "LLVM emitter: %s\n", message);
	}
	llvm->ok = false;
}

static void *llvm_alloc(Llvm *llvm, size_t size) {
	void *block = malloc(size);
	if(block == NULL) {
		abort();
	}
	dq_push_back_handle(llvm->owned, block);
	return block;
}

static char *llvm_format(Llvm *llvm, const char *format, ...) {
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
	char *text = llvm_alloc(llvm, (size_t)length + 1);
	vsnprintf(text, (size_t)length + 1, format, args);
	va_end(args);
	return text;
}

static void llvm_line(Llvm *llvm, const char *format, ...) {
	if(!llvm->ok) {
		return;
	}
	va_list args;
	va_start(args, format);
	if(vfprintf(llvm->out, format, args) < 0) {
		llvm->ok = false;
	}
	va_end(args);
	if(fputc('\n', llvm->out) == EOF) {
		llvm->ok = false;
	}
}

static const char *llvm_temp(Llvm *llvm) {
	return llvm_format(llvm, "c%u", ++llvm->next_temp);
}

static const char *llvm_block(Llvm *llvm, const CirBlock *block) {
	return llvm_format(llvm, "bb%u", block->id);
}

static const char *llvm_type(Llvm *llvm, const Type *type) {
	if(type == NULL) {
		return "void";
	}
	switch(type->kind) {
	case TY_VOID:
		return "void";
	case TY_INT:
		return "i32";
	case TY_FLOAT:
		return "float";
	case TY_PTR:
		return "ptr";
	case TY_ARRAY:
		return llvm_format(llvm, "[%d x %s]", type->length, llvm_type(llvm, type->elem));
	case TY_STRUCT: {
		char *text = llvm_format(llvm, "{");
		bool first = true;
		if(type->struc != NULL) {
			dq_foreach(type->struc->fields, i) {
				StructField *field = &dq_at(type->struc->fields, i);
				const char *field_type = llvm_type(llvm, field->type);
				text = llvm_format(llvm, "%s%s%s", text, first ? " " : ", ", field_type);
				first = false;
			}
		}
		return llvm_format(llvm, "%s%s}", text, first ? "" : " ");
	}
	case TY_FUNC: {
		char *text = llvm_format(llvm, "%s (", llvm_type(llvm, type->func.ret));
		bool first = true;
		dq_foreach(type->func.params, i) {
			Type *param = dq_at(type->func.params, i);
			text = llvm_format(llvm, "%s%s%s", text, first ? "" : ", ", llvm_type(llvm, param));
			first = false;
		}
		return llvm_format(llvm, "%s)", text);
	}
	}
	return "void";
}

static const char *const_text(Llvm *llvm, const CirValue *value) {
	if(value->type == NULL) {
		return "0";
	}
	if(value->type->kind == TY_FLOAT) {
		uint32_t bits = value->bits;
		float number;
		memcpy(&number, &bits, sizeof number);
		double widened = number;
		uint64_t wide_bits;
		memcpy(&wide_bits, &widened, sizeof wide_bits);
		return llvm_format(llvm, "0x%016llX", (unsigned long long)wide_bits);
	}
	return llvm_format(llvm, "%d", (int32_t)value->bits);
}

static const char *value_ref(Llvm *llvm, const CirValue *value) {
	if(value == NULL) {
		llvm_error(llvm, "missing value");
		return "null";
	}
	switch(value->kind) {
	case CIR_VAL_CONST:
		return const_text(llvm, value);
	case CIR_VAL_GLOBAL:
		return llvm_format(llvm, "@%s", value->name);
	case CIR_VAL_PARAM:
		return llvm_format(llvm, "%%a%u", value->id);
	case CIR_VAL_TEMP:
	case CIR_VAL_ADDR:
	case CIR_VAL_SLOT:
		return llvm_format(llvm, "%%v%u", value->id);
	}
	llvm_error(llvm, "unknown value kind");
	return "null";
}

static const char *typed_ref(Llvm *llvm, const CirValue *value) {
	return llvm_format(llvm, "%s %s", llvm_type(llvm, value->type), value_ref(llvm, value));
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

static const char *bin_text(CirBinOp op, bool is_float) {
	switch(op) {
	case CIR_ADD:
		return is_float ? "fadd" : "add";
	case CIR_SUB:
		return is_float ? "fsub" : "sub";
	case CIR_MUL:
		return is_float ? "fmul" : "mul";
	case CIR_DIV:
		return is_float ? "fdiv" : "sdiv";
	}
	return NULL;
}

static const char *cmp_text(CirCmp cmp, bool is_float) {
	switch(cmp) {
	case CIR_EQ:
		return is_float ? "oeq" : "eq";
	case CIR_NE:
		return is_float ? "one" : "ne";
	case CIR_LT:
		return is_float ? "olt" : "slt";
	case CIR_LE:
		return is_float ? "ole" : "sle";
	case CIR_GT:
		return is_float ? "ogt" : "sgt";
	case CIR_GE:
		return is_float ? "oge" : "sge";
	}
	return NULL;
}

static const char *param_type(Llvm *llvm, const CirValue *param) {
	if(param->kind == CIR_VAL_ADDR) {
		return "ptr";
	}
	if(param->kind == CIR_VAL_SLOT) {
		return llvm_type(llvm, param->pointee);
	}
	return llvm_type(llvm, param->type);
}

static const char *param_name(Llvm *llvm, const CirValue *param) {
	if(param->kind == CIR_VAL_ADDR) {
		return llvm_format(llvm, "%%v%u", param->id);
	}
	return llvm_format(llvm, "%%a%u", param->id);
}

static void emit_param_storage(Llvm *llvm, const CirFunction *function) {
	dq_foreach(function->params, i) {
		CirValue *param = dq_at(function->params, i);
		if(param->kind != CIR_VAL_SLOT) {
			continue;
		}
		const char *type = llvm_type(llvm, param->pointee);
		llvm_line(llvm, "  %%v%u = alloca %s", param->id, type);
		llvm_line(llvm, "  store %s %%a%u, ptr %%v%u", type, param->id, param->id);
	}
}

static void emit_builtin_call(Llvm *llvm, const CirInst *inst) {
	if(inst->callee == NULL) {
		llvm_error(llvm, "call without callee");
		return;
	}
	if(strcmp(inst->callee, "read") == 0) {
		if(!dq_empty(inst->args) || inst->result == NULL) {
			llvm_error(llvm, "malformed read call");
			return;
		}
		llvm_line(llvm, "  %s = call i32 @cmm_read()", value_ref(llvm, inst->result));
		return;
	}
	if(strcmp(inst->callee, "write") == 0) {
		if(dq_len(inst->args) != 1) {
			llvm_error(llvm, "malformed write call");
			return;
		}
		const char *argument = typed_ref(llvm, dq_front(inst->args));
		if(inst->result != NULL) {
			llvm_line(llvm, "  %s = call i32 @cmm_write(%s)", value_ref(llvm, inst->result), argument);
		} else {
			llvm_line(llvm, "  call i32 @cmm_write(%s)", argument);
		}
		return;
	}
	llvm_error(llvm, "unknown builtin");
}

static void emit_call(Llvm *llvm, const CirModule *module,
					  const CirInst *inst) {
	if(inst->callee == NULL) {
		llvm_error(llvm, "call without callee");
		return;
	}
	if(inst->is_builtin) {
		emit_builtin_call(llvm, inst);
		return;
	}
	const CirFunction *callee = find_function(module, inst->callee);
	if(callee == NULL) {
		llvm_error(llvm, "call to undefined function");
		return;
	}
	const char *ret_type = llvm_type(llvm, callee->ret);
	char *arguments = llvm_format(llvm, "");
	dq_foreach(inst->args, i) {
		const char *argument = typed_ref(llvm, dq_at(inst->args, i));
		arguments = llvm_format(llvm, "%s%s%s", arguments, i == 0 ? "" : ", ", argument);
	}
	if(inst->result != NULL) {
		llvm_line(llvm, "  %s = call %s @%s(%s)", value_ref(llvm, inst->result), ret_type, inst->callee, arguments);
	} else {
		llvm_line(llvm, "  call %s @%s(%s)", ret_type, inst->callee, arguments);
	}
}

static void emit_phi(Llvm *llvm, const CirInst *inst) {
	if(inst->result == NULL || inst->type == NULL ||
	   dq_len(inst->phi.values) != dq_len(inst->phi.blocks)) {
		llvm_error(llvm, "malformed phi");
		return;
	}
	char *line = llvm_format(llvm, "  %s = phi %s", value_ref(llvm, inst->result), llvm_type(llvm, inst->type));
	dq_foreach(inst->phi.values, i) {
		CirValue *value = dq_at(inst->phi.values, i);
		CirBlock *block = dq_at(inst->phi.blocks, i);
		if(value == NULL || block == NULL) {
			llvm_error(llvm, "malformed phi incoming");
			return;
		}
		line = llvm_format(llvm, "%s%s [ %s, %%%s ]", line, i == 0 ? "" : ", ", value_ref(llvm, value), llvm_block(llvm, block));
	}
	llvm_line(llvm, "%s", line);
}

static void emit_inst(Llvm *llvm, const CirModule *module,
					  const CirFunction *function, const CirInst *inst) {
	switch(inst->op) {
	case CIR_ALLOCA:
		if(inst->result == NULL || inst->type == NULL) {
			llvm_error(llvm, "malformed alloca");
			return;
		}
		llvm_line(llvm, "  %s = alloca %s", value_ref(llvm, inst->result), llvm_type(llvm, inst->type));
		return;
	case CIR_LOAD:
		if(inst->result == NULL || inst->a == NULL || inst->type == NULL) {
			llvm_error(llvm, "malformed load");
			return;
		}
		llvm_line(llvm, "  %s = load %s, ptr %s", value_ref(llvm, inst->result), llvm_type(llvm, inst->type), value_ref(llvm, inst->a));
		return;
	case CIR_STORE:
		if(inst->a == NULL || inst->b == NULL || inst->type == NULL) {
			llvm_error(llvm, "malformed store");
			return;
		}
		llvm_line(llvm, "  store %s, ptr %s", typed_ref(llvm, inst->b), value_ref(llvm, inst->a));
		return;
	case CIR_GEP: {
		if(inst->result == NULL || inst->a == NULL || inst->type == NULL) {
			llvm_error(llvm, "malformed gep");
			return;
		}
		const char *result = value_ref(llvm, inst->result);
		const char *base = value_ref(llvm, inst->a);
		if(inst->b != NULL) {
			llvm_line(llvm, "  %s = getelementptr %s, ptr %s, i32 %s", result, llvm_type(llvm, inst->type), base, value_ref(llvm, inst->b));
		} else {
			llvm_line(llvm, "  %s = getelementptr i8, ptr %s, i32 %d", result, base, inst->offset);
		}
		return;
	}
	case CIR_COPY:
		if(inst->a == NULL || inst->b == NULL || inst->type == NULL) {
			llvm_error(llvm, "malformed copy");
			return;
		}
		llvm_line(llvm,
				  "  call void @llvm.memcpy.p0.p0.i32(ptr %s, ptr %s, "
				  "i32 %u, i1 false)",
				  value_ref(llvm, inst->a),
				  value_ref(llvm, inst->b),
				  type_size(inst->type));
		return;
	case CIR_BIN: {
		if(inst->result == NULL || inst->a == NULL || inst->b == NULL ||
		   inst->type == NULL) {
			llvm_error(llvm, "malformed binary operation");
			return;
		}
		bool is_float = inst->type->kind == TY_FLOAT;
		const char *op = bin_text(inst->bin, is_float);
		if(op == NULL) {
			llvm_error(llvm, "unknown binary operator");
			return;
		}
		llvm_line(llvm, "  %s = %s %s %s, %s", value_ref(llvm, inst->result), op, llvm_type(llvm, inst->type), value_ref(llvm, inst->a), value_ref(llvm, inst->b));
		return;
	}
	case CIR_CALL:
		emit_call(llvm, module, inst);
		return;
	case CIR_PHI:
		emit_phi(llvm, inst);
		return;
	case CIR_BR:
		if(inst->true_block == NULL) {
			llvm_error(llvm, "malformed branch");
			return;
		}
		llvm_line(llvm, "  br label %%%s", llvm_block(llvm, inst->true_block));
		return;
	case CIR_CONDBR: {
		if(inst->a == NULL || inst->b == NULL || inst->true_block == NULL ||
		   inst->false_block == NULL || inst->a->type == NULL) {
			llvm_error(llvm, "malformed conditional branch");
			return;
		}
		bool is_float = inst->a->type->kind == TY_FLOAT;
		const char *predicate = cmp_text(inst->cmp, is_float);
		if(predicate == NULL) {
			llvm_error(llvm, "unknown comparison");
			return;
		}
		const char *temp = llvm_temp(llvm);
		llvm_line(llvm, "  %%%s = %s %s %s %s, %s", temp, is_float ? "fcmp" : "icmp", predicate, llvm_type(llvm, inst->a->type), value_ref(llvm, inst->a), value_ref(llvm, inst->b));
		llvm_line(llvm, "  br i1 %%%s, label %%%s, label %%%s", temp, llvm_block(llvm, inst->true_block), llvm_block(llvm, inst->false_block));
		return;
	}
	case CIR_RET:
		if(function->ret != NULL && function->ret->kind == TY_VOID) {
			llvm_line(llvm, "  ret void");
		} else if(inst->a != NULL) {
			llvm_line(llvm, "  ret %s", typed_ref(llvm, inst->a));
		} else {
			llvm_error(llvm, "return without value in a non-void function");
		}
		return;
	}
}

static void emit_function(Llvm *llvm, const CirModule *module,
						  const CirFunction *function) {
	bool is_main = strcmp(function->name, "main") == 0;
	const char *linkage =
		(is_main || function->linkage == CIR_LINK_EXTERNAL) ? "" : "internal ";
	const char *ret_type = llvm_type(llvm, function->ret);
	char *params = llvm_format(llvm, "");
	dq_foreach(function->params, i) {
		CirValue *param = dq_at(function->params, i);
		params = llvm_format(llvm, "%s%s%s %s", params, i == 0 ? "" : ", ", param_type(llvm, param), param_name(llvm, param));
	}
	llvm_line(llvm, "define %s%s @%s(%s) {", linkage, ret_type, function->name, params);
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		llvm_line(llvm, "%s:", llvm_block(llvm, block));
		if(block == function->entry) {
			emit_param_storage(llvm, function);
		}
		dq_foreach(block->insts, j) {
			emit_inst(llvm, module, function, dq_at(block->insts, j));
		}
	}
	llvm_line(llvm, "}");
}

static void emit_global(Llvm *llvm, const CirGlobal *global) {
	const char *linkage =
		global->linkage == CIR_LINK_INTERNAL ? "internal " : "";
	const char *initializer = "zeroinitializer";
	if(global->initializer != NULL) {
		if(global->initializer->kind != CIR_VAL_CONST ||
		   global->type == NULL ||
		   (global->type->kind != TY_INT &&
			global->type->kind != TY_FLOAT)) {
			llvm_error(llvm, "unsupported global initializer");
			return;
		}
		initializer = const_text(llvm, global->initializer);
	}
	llvm_line(llvm, "@%s = %sglobal %s %s", global->name, linkage, llvm_type(llvm, global->type), initializer);
}

bool cir_emit_llvm(FILE *out, const CirModule *module) {
	if(out == NULL || module == NULL) {
		return false;
	}
	Llvm llvm = {.out = out, .ok = true};
	llvm_line(&llvm,
			  "declare void @llvm.memcpy.p0.p0.i32(ptr, ptr, i32, i1)");
	llvm_line(&llvm, "declare i32 @cmm_read()");
	llvm_line(&llvm, "declare i32 @cmm_write(i32)");
	dq_foreach(module->globals, i) {
		emit_global(&llvm, &dq_at(module->globals, i));
	}
	dq_foreach(module->functions, i) {
		emit_function(&llvm, module, dq_at(module->functions, i));
	}
	dq_foreach(llvm.owned, i) {
		free(dq_at(llvm.owned, i));
	}
	dq_free_handle(llvm.owned);
	return llvm.ok;
}
