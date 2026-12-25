#include "mips.h"

#include "ir/types.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct Mips {
	FILE *out;
	const CirModule *module;
	DEQUE_T(char *) owned;
	unsigned next_label;
	bool ok;
} Mips;

typedef struct Frame {
	unsigned *offset;   // indexed by CirValue.id
	bool *has_slot;
	unsigned value_limit;
	unsigned cursor;
	unsigned out_size;
	unsigned frame_size;
} Frame;

#define MIPS_ARG_REGS 4u
#define MIPS_WORD_BYTES 4u
#define MIPS_FRAME_ALIGN 8u
#define MIPS_FRAME_SAVE_BYTES 8u
#define MIPS_FP_OFFSET 0u
#define MIPS_RA_OFFSET 4u
#define MIPS_IMM16_MIN (-32768)
#define MIPS_IMM16_MAX 32767
#define MIPS_DATA_ALIGN_LOG2 2
#define MIPS_NEWLINE_CHAR '\n'

enum {
	MIPS_SYSCALL_READ_INT = 5,
	MIPS_SYSCALL_WRITE_INT = 1,
	MIPS_SYSCALL_WRITE_CHAR = 11,
	MIPS_SYSCALL_EXIT = 10,
};

static const char *const arg_regs[MIPS_ARG_REGS] = {
	"$a0",
	"$a1",
	"$a2",
	"$a3",
};

static unsigned align_up(unsigned value, unsigned align) {
	return (value + align - 1u) & ~(align - 1u);
}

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

static void mips_unsupported(Mips *mips, const char *message) {
	if(mips->ok) {
		fprintf(stderr, "MIPS emitter: %s\n", message);
	}
	mips->ok = false;
}

static void *mips_alloc(Mips *mips, size_t size) {
	void *block = malloc(size);
	if(block == NULL) {
		abort();
	}
	dq_push_back_handle(mips->owned, block);
	return block;
}

static char *mips_format(Mips *mips, const char *format, ...) {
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
	char *text = mips_alloc(mips, (size_t)length + 1);
	vsnprintf(text, (size_t)length + 1, format, args);
	va_end(args);
	return text;
}

static void mips_line(Mips *mips, const char *format, ...) {
	if(!mips->ok) {
		return;
	}
	va_list args;
	va_start(args, format);
	if(vfprintf(mips->out, format, args) < 0) {
		mips->ok = false;
	}
	va_end(args);
	if(fputc('\n', mips->out) == EOF) {
		mips->ok = false;
	}
}

static const char *user_label(Mips *mips, const char *name) {
	if(strcmp(name, "main") == 0) {
		return "main";
	}
	return mips_format(mips, "cmm_%s", name);
}

static const char *block_label(Mips *mips, const CirFunction *function,
							   const CirBlock *block) {
	return mips_format(mips, ".Lcmm_f%u_b%u", function->id, block->id);
}

static unsigned slot_offset(Mips *mips, const Frame *frame,
							const CirValue *value) {
	if(value == NULL || value->id == 0 || value->id >= frame->value_limit ||
	   !frame->has_slot[value->id]) {
		mips_unsupported(mips, "missing value storage");
		return 0;
	}
	return frame->offset[value->id];
}

static void emit_load_word(Mips *mips, const char *dst, unsigned offset) {
	if(offset <= MIPS_IMM16_MAX) {
		mips_line(mips, "  lw %s, %u($sp)", dst, offset);
		return;
	}
	mips_line(mips, "  li $t8, %u", offset);
	mips_line(mips, "  addu $t8, $sp, $t8");
	mips_line(mips, "  lw %s, 0($t8)", dst);
}

static void emit_store_word(Mips *mips, const char *src, unsigned offset) {
	if(offset <= MIPS_IMM16_MAX) {
		mips_line(mips, "  sw %s, %u($sp)", src, offset);
		return;
	}
	mips_line(mips, "  li $t8, %u", offset);
	mips_line(mips, "  addu $t8, $sp, $t8");
	mips_line(mips, "  sw %s, 0($t8)", src);
}

static void emit_slot_address(Mips *mips, const char *dst, unsigned offset) {
	if(offset <= MIPS_IMM16_MAX) {
		mips_line(mips, "  addiu %s, $sp, %u", dst, offset);
		return;
	}
	mips_line(mips, "  li %s, %u", dst, offset);
	mips_line(mips, "  addu %s, $sp, %s", dst, dst);
}

static void emit_add_imm(Mips *mips, const char *dst, const char *src,
						 long imm) {
	if(imm == 0) {
		if(strcmp(dst, src) != 0) {
			mips_line(mips, "  move %s, %s", dst, src);
		}
		return;
	}
	if(imm >= MIPS_IMM16_MIN && imm <= MIPS_IMM16_MAX) {
		mips_line(mips, "  addiu %s, %s, %ld", dst, src, imm);
		return;
	}
	mips_line(mips, "  li $t8, %ld", imm);
	mips_line(mips, "  addu %s, %s, $t8", dst, src);
}

static void emit_load_scalar(Mips *mips, const Frame *frame,
							 const CirValue *value, const char *dst) {
	if(value == NULL) {
		mips_unsupported(mips, "missing scalar operand");
		return;
	}
	switch(value->kind) {
	case CIR_VAL_CONST:
		if(value->type != NULL && value->type->kind == TY_FLOAT) {
			mips_unsupported(mips, "scalar float types are not supported");
			return;
		}
		mips_line(mips, "  li %s, %d", dst, (int)value->bits);
		return;
	case CIR_VAL_TEMP:
	case CIR_VAL_PARAM:
	case CIR_VAL_SLOT:
		emit_load_word(mips, dst, slot_offset(mips, frame, value));
		return;
	case CIR_VAL_GLOBAL:
		mips_line(mips, "  la $t9, %s", user_label(mips, value->name));
		return;
	case CIR_VAL_ADDR:
		mips_unsupported(mips, "address value used as scalar");
		return;
	}
	mips_unsupported(mips, "unsupported scalar operand");
}
static void emit_load_address(Mips *mips, const Frame *frame,
							  const CirValue *value, const char *dst) {
	if(value == NULL) {
		mips_unsupported(mips, "missing address operand");
		return;
	}
	switch(value->kind) {
	case CIR_VAL_SLOT:
		emit_slot_address(mips, dst, slot_offset(mips, frame, value));
		return;
	case CIR_VAL_GLOBAL:
		mips_line(mips, "  la %s, %s", dst, user_label(mips, value->name));
		return;
	case CIR_VAL_ADDR:
	case CIR_VAL_TEMP:
		emit_load_word(mips, dst, slot_offset(mips, frame, value));
		return;
	case CIR_VAL_PARAM:
	case CIR_VAL_CONST:
		mips_unsupported(mips, "constant or parameter used as address");
		return;
	}
	mips_unsupported(mips, "unsupported address operand");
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

static bool argument_is_address(const Mips *mips, const CirInst *inst,
								size_t index, const CirValue *value) {
	const CirFunction *callee =
		mips->module != NULL && inst->callee != NULL
			? find_function(mips->module, inst->callee)
			: NULL;
	if(callee != NULL && callee->sig != NULL &&
	   index < dq_len(callee->sig->func.params)) {
		return type_is_aggregate(
			dq_at(callee->sig->func.params, index));
	}
	Type *pointee = value != NULL ? address_pointee(value) : NULL;
	return pointee != NULL && type_is_aggregate(pointee);
}

static void emit_load_arg(Mips *mips, const Frame *frame,
						  const CirValue *value, const char *dst,
						  bool as_address) {
	if(as_address) {
		emit_load_address(mips, frame, value, dst);
	} else {
		emit_load_scalar(mips, frame, value, dst);
	}
}

static void frame_assign(Mips *mips, Frame *frame, const CirValue *value,
						 unsigned size) {
	if(value == NULL) {
		return;
	}
	if(value->id == 0 || value->id >= frame->value_limit) {
		mips_unsupported(mips, "invalid value identifier");
		return;
	}
	if(frame->has_slot[value->id]) {
		mips_unsupported(mips, "duplicate value storage");
		return;
	}
	unsigned rounded = align_up(size, MIPS_WORD_BYTES);
	if(rounded == 0) {
		rounded = MIPS_WORD_BYTES;
	}
	frame->has_slot[value->id] = true;
	frame->offset[value->id] = frame->cursor;
	frame->cursor += rounded;
}

static unsigned outgoing_size(const CirFunction *function) {
	unsigned out_size = 0;
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->op != CIR_CALL || inst->is_builtin) {
				continue;
			}
			size_t count = dq_len(inst->args);
			if(count > MIPS_ARG_REGS) {
				unsigned bytes = (unsigned)(count - MIPS_ARG_REGS) * MIPS_WORD_BYTES;
				if(bytes > out_size) {
					out_size = bytes;
				}
			}
		}
	}
	return align_up(out_size, MIPS_WORD_BYTES);
}

static bool frame_build(Mips *mips, Frame *frame, const CirModule *module,
						const CirFunction *function) {
	memset(frame, 0, sizeof *frame);
	frame->value_limit = module->next_value + 1;
	frame->offset = calloc(frame->value_limit, sizeof *frame->offset);
	frame->has_slot = calloc(frame->value_limit, sizeof *frame->has_slot);
	if(frame->offset == NULL || frame->has_slot == NULL) {
		free(frame->offset);
		free(frame->has_slot);
		mips_unsupported(mips, "out of memory");
		return false;
	}
	frame->out_size = outgoing_size(function);
	frame->cursor = frame->out_size;
	dq_foreach(function->params, i) {
		CirValue *param = dq_at(function->params, i);
		unsigned size = MIPS_WORD_BYTES;
		if(param->kind == CIR_VAL_SLOT && param->pointee != NULL) {
			size = type_size(param->pointee);
		}
		frame_assign(mips, frame, param, size);
	}
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		dq_foreach(block->insts, j) {
			CirInst *inst = dq_at(block->insts, j);
			if(inst->result == NULL) {
				continue;
			}
			unsigned size = MIPS_WORD_BYTES;
			if(inst->op == CIR_ALLOCA && inst->type != NULL) {
				size = type_size(inst->type);
			}
			frame_assign(mips, frame, inst->result, size);
		}
	}
	frame->frame_size = align_up(frame->cursor, MIPS_FRAME_ALIGN);
	if(!mips->ok) {
		free(frame->offset);
		free(frame->has_slot);
		frame->offset = NULL;
		frame->has_slot = NULL;
		return false;
	}
	return true;
}

static void emit_copy(Mips *mips, const Frame *frame, const CirInst *inst) {
	if(inst->a == NULL || inst->b == NULL || inst->type == NULL) {
		mips_unsupported(mips, "malformed copy");
		return;
	}
	unsigned size = type_size(inst->type);
	if(size == 0 || size % MIPS_WORD_BYTES != 0) {
		mips_unsupported(mips, "unsupported copy size");
		return;
	}
	emit_load_address(mips, frame, inst->a, "$t0");
	emit_load_address(mips, frame, inst->b, "$t1");
	unsigned id = ++mips->next_label;
	const char *loop = mips_format(mips, ".Lcmm_copy_%u", id);
	const char *done = mips_format(mips, ".Lcmm_copy_done_%u", id);
	mips_line(mips, "  move $t2, $t0");
	mips_line(mips, "  move $t3, $t1");
	mips_line(mips, "  li $t4, %u", size);
	mips_line(mips, "%s:", loop);
	mips_line(mips, "  beq $t4, $zero, %s", done);
	mips_line(mips, "  lw $t5, 0($t3)");
	mips_line(mips, "  sw $t5, 0($t2)");
	mips_line(mips, "  addiu $t2, $t2, %u", MIPS_WORD_BYTES);
	mips_line(mips, "  addiu $t3, $t3, %u", MIPS_WORD_BYTES);
	mips_line(mips, "  addiu $t4, $t4, -%u", MIPS_WORD_BYTES);
	mips_line(mips, "  j %s", loop);
	mips_line(mips, "%s:", done);
}

static void emit_gep(Mips *mips, const Frame *frame, const CirInst *inst) {
	if(inst->result == NULL || inst->a == NULL || inst->type == NULL) {
		mips_unsupported(mips, "malformed gep");
		return;
	}
	emit_load_address(mips, frame, inst->a, "$t0");
	if(inst->b == NULL) {
		emit_add_imm(mips, "$t0", "$t0", inst->offset);
		emit_store_word(mips, "$t0", slot_offset(mips, frame, inst->result));
		return;
	}
	unsigned stride = type_size(inst->type);
	if(stride == 0) {
		mips_unsupported(mips, "zero-sized array element");
		return;
	}
	if(inst->b->kind == CIR_VAL_CONST) {
		long offset = (long)(int)inst->b->bits * (long)stride;
		emit_add_imm(mips, "$t0", "$t0", offset);
		emit_store_word(mips, "$t0", slot_offset(mips, frame, inst->result));
		return;
	}
	emit_load_scalar(mips, frame, inst->b, "$t1");
	mips_line(mips, "  li $t2, %u", stride);
	mips_line(mips, "  mult $t1, $t2");
	mips_line(mips, "  mflo $t2");
	mips_line(mips, "  addu $t0, $t0, $t2");
	emit_store_word(mips, "$t0", slot_offset(mips, frame, inst->result));
}

static void emit_call(Mips *mips, const Frame *frame, const CirInst *inst) {
	if(inst->callee == NULL) {
		mips_unsupported(mips, "call without a callee");
		return;
	}
	if(inst->is_builtin) {
		if(strcmp(inst->callee, "read") == 0) {
			if(!dq_empty(inst->args)) {
				mips_unsupported(mips, "malformed read call");
				return;
			}
			mips_line(mips, "  li $v0, %d", MIPS_SYSCALL_READ_INT);
			mips_line(mips, "  syscall");
			if(inst->result != NULL) {
				emit_store_word(mips, "$v0", slot_offset(mips, frame, inst->result));
			}
			return;
		}
		if(strcmp(inst->callee, "write") == 0) {
			if(dq_len(inst->args) != 1) {
				mips_unsupported(mips, "malformed write call");
				return;
			}
			emit_load_scalar(mips, frame, dq_front(inst->args), "$a0");
			mips_line(mips, "  li $v0, %d", MIPS_SYSCALL_WRITE_INT);
			mips_line(mips, "  syscall");
			mips_line(mips, "  li $a0, %d", MIPS_NEWLINE_CHAR);
			mips_line(mips, "  li $v0, %d", MIPS_SYSCALL_WRITE_CHAR);
			mips_line(mips, "  syscall");
			if(inst->result != NULL) {
				emit_store_word(mips, "$zero", slot_offset(mips, frame, inst->result));
			}
			return;
		}
		mips_unsupported(mips, "unknown builtin");
		return;
	}
	size_t count = dq_len(inst->args);
	for(size_t i = 0; i < count; ++i) {
		CirValue *argument = dq_at(inst->args, i);
		bool as_address = argument_is_address(mips, inst, i, argument);
		if(i < MIPS_ARG_REGS) {
			emit_load_arg(mips, frame, argument, arg_regs[i], as_address);
		} else {
			emit_load_arg(mips, frame, argument, "$t0", as_address);
			unsigned offset = (unsigned)(i - MIPS_ARG_REGS) * MIPS_WORD_BYTES;
			if(offset <= MIPS_IMM16_MAX) {
				mips_line(mips, "  sw $t0, %u($sp)", offset);
			} else {
				mips_line(mips, "  li $t8, %u", offset);
				mips_line(mips, "  addu $t8, $sp, $t8");
				mips_line(mips, "  sw $t0, 0($t8)");
			}
		}
	}
	mips_line(mips, "  jal %s", user_label(mips, inst->callee));
	if(inst->result != NULL) {
		emit_store_word(mips, "$v0", slot_offset(mips, frame, inst->result));
	}
}

static void emit_epilogue(Mips *mips) {
	mips_line(mips, "  move $sp, $fp");
	mips_line(mips, "  lw $ra, %u($sp)", MIPS_RA_OFFSET);
	mips_line(mips, "  lw $fp, %u($sp)", MIPS_FP_OFFSET);
	mips_line(mips, "  addiu $sp, $sp, %u", MIPS_FRAME_SAVE_BYTES);
	mips_line(mips, "  jr $ra");
}

static void emit_inst(Mips *mips, const Frame *frame,
					  const CirFunction *function, const CirInst *inst) {
	switch(inst->op) {
	case CIR_ALLOCA:
		return;
	case CIR_LOAD:
		if(inst->result == NULL || inst->a == NULL) {
			mips_unsupported(mips, "malformed load");
			return;
		}
		emit_load_address(mips, frame, inst->a, "$t0");
		mips_line(mips, "  lw $t1, 0($t0)");
		emit_store_word(mips, "$t1", slot_offset(mips, frame, inst->result));
		return;
	case CIR_STORE:
		if(inst->a == NULL || inst->b == NULL) {
			mips_unsupported(mips, "malformed store");
			return;
		}
		emit_load_address(mips, frame, inst->a, "$t0");
		emit_load_scalar(mips, frame, inst->b, "$t1");
		mips_line(mips, "  sw $t1, 0($t0)");
		return;
	case CIR_GEP:
		emit_gep(mips, frame, inst);
		return;
	case CIR_COPY:
		emit_copy(mips, frame, inst);
		return;
	case CIR_BIN:
		if(inst->result == NULL || inst->a == NULL || inst->b == NULL) {
			mips_unsupported(mips, "malformed binary operation");
			return;
		}
		emit_load_scalar(mips, frame, inst->a, "$t0");
		emit_load_scalar(mips, frame, inst->b, "$t1");
		switch(inst->bin) {
		case CIR_ADD:
			mips_line(mips, "  addu $t2, $t0, $t1");
			break;
		case CIR_SUB:
			mips_line(mips, "  subu $t2, $t0, $t1");
			break;
		case CIR_MUL:
			mips_line(mips, "  mult $t0, $t1");
			mips_line(mips, "  mflo $t2");
			break;
		case CIR_DIV:
			mips_line(mips, "  div $t0, $t1");
			mips_line(mips, "  mflo $t2");
			break;
		}
		emit_store_word(mips, "$t2", slot_offset(mips, frame, inst->result));
		return;
	case CIR_CALL:
		emit_call(mips, frame, inst);
		return;
	case CIR_PHI:
		mips_unsupported(mips, "SSA phi reached MIPS emitter");
		return;
	case CIR_BR:
		if(inst->true_block == NULL) {
			mips_unsupported(mips, "malformed branch");
			return;
		}
		mips_line(mips, "  j %s", block_label(mips, function, inst->true_block));
		return;
	case CIR_CONDBR:
		if(inst->a == NULL || inst->b == NULL || inst->true_block == NULL ||
		   inst->false_block == NULL) {
			mips_unsupported(mips, "malformed conditional branch");
			return;
		}
		emit_load_scalar(mips, frame, inst->a, "$t0");
		emit_load_scalar(mips, frame, inst->b, "$t1");
		{
			const char *if_true =
				block_label(mips, function, inst->true_block);
			const char *if_false =
				block_label(mips, function, inst->false_block);
			switch(inst->cmp) {
			case CIR_EQ:
				mips_line(mips, "  beq $t0, $t1, %s", if_true);
				mips_line(mips, "  j %s", if_false);
				break;
			case CIR_NE:
				mips_line(mips, "  bne $t0, $t1, %s", if_true);
				mips_line(mips, "  j %s", if_false);
				break;
			case CIR_LT:
				mips_line(mips, "  slt $t2, $t0, $t1");
				mips_line(mips, "  bne $t2, $zero, %s", if_true);
				mips_line(mips, "  j %s", if_false);
				break;
			case CIR_LE:
				mips_line(mips, "  slt $t2, $t1, $t0");
				mips_line(mips, "  beq $t2, $zero, %s", if_true);
				mips_line(mips, "  j %s", if_false);
				break;
			case CIR_GT:
				mips_line(mips, "  slt $t2, $t1, $t0");
				mips_line(mips, "  bne $t2, $zero, %s", if_true);
				mips_line(mips, "  j %s", if_false);
				break;
			case CIR_GE:
				mips_line(mips, "  slt $t2, $t0, $t1");
				mips_line(mips, "  beq $t2, $zero, %s", if_true);
				mips_line(mips, "  j %s", if_false);
				break;
			}
		}
		return;
	case CIR_RET:
		if(strcmp(function->name, "main") == 0) {
			mips_line(mips, "  li $v0, %d", MIPS_SYSCALL_EXIT);
			mips_line(mips, "  syscall");
			return;
		}
		if(inst->a != NULL) {
			emit_load_scalar(mips, frame, inst->a, "$v0");
		} else {
			mips_line(mips, "  li $v0, 0");
		}
		emit_epilogue(mips);
		return;
	}
}

static void emit_global(Mips *mips, const CirGlobal *global) {
	if(global->type == NULL) {
		mips_unsupported(mips, "global without a type");
		return;
	}
	if(type_is_aggregate(global->type)) {
		if(global->initializer != NULL) {
			mips_unsupported(mips, "non-zero aggregate global initializer");
			return;
		}
		mips_line(mips, ".align %u", MIPS_DATA_ALIGN_LOG2);
		mips_line(mips, "%s:", user_label(mips, global->name));
		mips_line(mips, "  .space %u", type_size(global->type));
		return;
	}
	long initializer = 0;
	if(global->initializer != NULL) {
		if(global->initializer->kind != CIR_VAL_CONST ||
		   global->initializer->type == NULL ||
		   global->initializer->type->kind != TY_INT) {
			mips_unsupported(mips, "non-constant global initializer");
			return;
		}
		initializer = (int)global->initializer->bits;
	}
	mips_line(mips, ".align %u", MIPS_DATA_ALIGN_LOG2);
	mips_line(mips, "%s:", user_label(mips, global->name));
	mips_line(mips, "  .word %ld", initializer);
}

static void emit_function(Mips *mips, const CirModule *module,
						  const CirFunction *function) {
	Frame frame;
	if(!frame_build(mips, &frame, module, function)) {
		return;
	}
	mips_line(mips, "%s:", user_label(mips, function->name));
	mips_line(mips, "  addiu $sp, $sp, -%u", MIPS_FRAME_SAVE_BYTES);
	mips_line(mips, "  sw $ra, %u($sp)", MIPS_RA_OFFSET);
	mips_line(mips, "  sw $fp, %u($sp)", MIPS_FP_OFFSET);
	mips_line(mips, "  move $fp, $sp");
	if(frame.frame_size != 0) {
		if(frame.frame_size <= (unsigned)MIPS_IMM16_MAX) {
			mips_line(mips, "  addiu $sp, $sp, -%u", frame.frame_size);
		} else {
			mips_line(mips, "  li $t0, %u", frame.frame_size);
			mips_line(mips, "  subu $sp, $sp, $t0");
		}
	}
	dq_foreach(function->params, i) {
		CirValue *param = dq_at(function->params, i);
		const char *source;
		if(i < MIPS_ARG_REGS) {
			source = arg_regs[i];
		} else {
			unsigned offset = MIPS_FRAME_SAVE_BYTES +
							  (unsigned)(i - MIPS_ARG_REGS) * MIPS_WORD_BYTES;
			if(offset <= MIPS_IMM16_MAX) {
				mips_line(mips, "  lw $t0, %u($fp)", offset);
			} else {
				mips_line(mips, "  li $t8, %u", offset);
				mips_line(mips, "  addu $t8, $fp, $t8");
				mips_line(mips, "  lw $t0, 0($t8)");
			}
			source = "$t0";
		}
		emit_store_word(mips, source, slot_offset(mips, &frame, param));
	}
	dq_foreach(function->blocks, i) {
		CirBlock *block = dq_at(function->blocks, i);
		mips_line(mips, "%s:", block_label(mips, function, block));
		dq_foreach(block->insts, j) {
			emit_inst(mips, &frame, function, dq_at(block->insts, j));
		}
	}
	free(frame.offset);
	free(frame.has_slot);
}

bool cir_emit_mips(FILE *out, const CirModule *module) {
	if(out == NULL || module == NULL) {
		return false;
	}
	Mips mips = {.out = out, .module = module, .ok = true};
	if(module_has_scalar_float(module)) {
		mips_unsupported(&mips, "scalar float types are not supported");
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
	if(main_function == NULL) {
		mips_unsupported(&mips, "missing main function");
		return false;
	}
	if(!dq_empty(module->globals)) {
		mips_line(&mips, ".data");
		dq_foreach(module->globals, i) {
			emit_global(&mips, &dq_at(module->globals, i));
		}
	}
	mips_line(&mips, ".text");
	dq_foreach(module->functions, i) {
		emit_function(&mips, module, dq_at(module->functions, i));
	}
	dq_foreach(mips.owned, i) {
		free(dq_at(mips.owned, i));
	}
	dq_free_handle(mips.owned);
	return mips.ok;
}
