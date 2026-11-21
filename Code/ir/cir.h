#pragma once

#include "ir/types.h"
#include "utils/common.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>

typedef struct CirModule CirModule;
typedef struct CirFunction CirFunction;
typedef struct CirBlock CirBlock;
typedef struct CirInst CirInst;
typedef struct CirValue CirValue;
typedef struct CirGlobal CirGlobal;

typedef enum {
	CIR_VAL_TEMP,    // scalar temporary
	CIR_VAL_ADDR,    // computed address
	CIR_VAL_CONST,   // literal, including #0
	CIR_VAL_SLOT,    // named scalar or aggregate storage
} CirValueKind;

struct CirValue {
	unsigned id;
	const char *name;
	Type *type;
	CirValueKind kind;
};

typedef enum {
	CIR_ALLOCA,
	CIR_LOAD,
	CIR_STORE,
	CIR_GEP,
	CIR_COPY,
	CIR_BIN,
	CIR_CALL,
	CIR_BR,
	CIR_CONDBR,
	CIR_RET,
} CirOp;

typedef enum {
	CIR_ADD,
	CIR_SUB,
	CIR_MUL,
	CIR_DIV,
} CirBinOp;

typedef enum {
	CIR_EQ,
	CIR_NE,
	CIR_LT,
	CIR_LE,
	CIR_GT,
	CIR_GE,
} CirCmp;

struct CirInst {
	CirOp op;
	CirValue *result;
	CirValue *a;
	CirValue *b;
	Type *type;
	CirBinOp bin;
	CirCmp cmp;
	const char *callee;
	DEQUE_T(CirValue *) args;
	CirBlock *true_block;
	CirBlock *false_block;
	int offset;
};

struct CirBlock {
	unsigned id;
	const char *name;
	DEQUE_T(CirInst *) insts;
};

struct CirFunction {
	unsigned id;
	const char *name;
	Type *ret;
	DEQUE_T(CirValue *) params;
	DEQUE_T(CirBlock *) blocks;
	CirBlock *entry;
};

struct CirGlobal {
	const char *name;
	Type *type;
	CirValue *slot;
};

struct CirModule {
	DEQUE_T(CirGlobal) globals;
	DEQUE_T(CirFunction *) functions;
	DEQUE_T(void *) owned;
	unsigned next_value;
	unsigned next_block;
	unsigned next_function;
};

CirModule *cir_module_new(void);
void cir_module_free(CirModule *module);

void *cir_alloc(CirModule *module, size_t size);
char *cir_strdup(CirModule *module, const char *text);
char *cir_format(CirModule *module, const char *format, ...);

CirFunction *cir_function_new(CirModule *module, const char *name, Type *ret);
CirBlock *cir_block_new(CirModule *module, CirFunction *function,
						const char *name);
CirValue *cir_value_new(CirModule *module, CirValueKind kind,
						const char *name, Type *type);
CirInst *cir_inst_new(CirModule *module, CirOp op);
CirGlobal *cir_global_new(CirModule *module, const char *name, Type *type,
						  CirValue *slot);

void cir_dump(FILE *out, const CirModule *module);
bool cir_verify(const CirModule *module, FILE *err);
