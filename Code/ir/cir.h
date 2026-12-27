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
	CIR_VAL_TEMP,     // scalar temporary / SSA value
	CIR_VAL_PARAM,    // scalar function parameter value
	CIR_VAL_ADDR,     // computed address
	CIR_VAL_CONST,    // literal, including #0
	CIR_VAL_SLOT,     // named local storage
	CIR_VAL_GLOBAL,   // named global storage
} CirValueKind;

typedef enum {
	CIR_LINK_EXTERNAL,
	CIR_LINK_INTERNAL,
} CirLinkage;

struct CirValue {
	unsigned id;
	const char *name;
	Type *type;
	CirValueKind kind;
	union {
		Type *pointee;   // SLOT, ADDR, GLOBAL: storage/element type
		unsigned bits;   // CONST: literal payload
	};
};

typedef enum {
	CIR_ALLOCA,
	CIR_LOAD,
	CIR_STORE,
	CIR_GEP,
	CIR_COPY,
	CIR_BIN,
	CIR_CALL,
	CIR_PHI,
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
	union {
		struct {
			CirBinOp bin;   // CIR_BIN
		};
		struct {
			CirCmp cmp;              // CIR_CONDBR predicate
			CirBlock *true_block;    // CIR_BR / CIR_CONDBR
			CirBlock *false_block;   // CIR_CONDBR
		};
		struct {
			const char *callee;   // CIR_CALL
			bool is_builtin;
			DEQUE_T(CirValue *) args;
		};
		struct {
			int offset;         // CIR_GEP byte offset
			bool byte_offset;   // CIR_GEP adds raw byte offset (no stride scaling)
		};
		struct {
			DEQUE_T(CirValue *) values;   // CIR_PHI incoming values
			DEQUE_T(CirBlock *) blocks;   // CIR_PHI incoming blocks
		} phi;
	};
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
	Type *sig;
	CirLinkage linkage;
	DEQUE_T(CirValue *) params;
	DEQUE_T(CirBlock *) blocks;
	CirBlock *entry;
};

struct CirGlobal {
	const char *name;
	Type *type;
	CirValue *value;
	CirValue *initializer;
	CirLinkage linkage;
};

struct CirModule {
	TypeTable *types;
	TypePolicy policy;
	DEQUE_T(CirGlobal) globals;
	DEQUE_T(CirFunction *) functions;
	DEQUE_T(CirValue *) values;
	DEQUE_T(void *) owned;
	unsigned next_value;
	unsigned next_block;
	unsigned next_function;
	unsigned opt_level;
	bool ssa;   // module is in SSA form between mem2reg and out-of-SSA
};

CirModule *cir_module_new(TypeTable *types);
void cir_module_free(CirModule *module);

void *cir_alloc(CirModule *module, size_t size);
char *cir_strdup(CirModule *module, const char *text);
char *cir_format(CirModule *module, const char *format, ...);

CirFunction *cir_function_new(CirModule *module, const char *name, Type *ret,
							  Type *sig, CirLinkage linkage);
CirBlock *cir_block_new(CirModule *module, CirFunction *function,
						const char *name);
CirValue *cir_value_new(CirModule *module, CirValueKind kind,
						const char *name, Type *type, Type *pointee);
CirInst *cir_inst_new(CirModule *module, CirOp op);
CirGlobal *cir_global_new(CirModule *module, const char *name, Type *type,
						  CirValue *value, CirValue *initializer,
						  CirLinkage linkage);

void cir_dump(FILE *out, const CirModule *module);
bool cir_verify(const CirModule *module, FILE *err);
