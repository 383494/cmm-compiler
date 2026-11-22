#pragma once

#include "ast/ast_defs.h"
#include "ir/types.h"

typedef struct Type Type;
typedef struct TypeTable TypeTable;
typedef struct StructInfo StructInfo;
typedef struct VarInfo VarInfo;
typedef struct FuncInfo FuncInfo;
typedef struct SemanticModule SemanticModule;

typedef enum {
	VAR_GLOBAL,
	VAR_LOCAL,
	VAR_PARAM,
} VarStorage;

struct VarInfo {
	const char *name;
	Type *type;
	VarStorage storage;
};

struct FuncInfo {
	const char *name;
	Type *ret;
	DEQUE_T(Type *) param_types;
	bool defined;
	bool is_builtin;
	int decl_line;
};

typedef struct {
	Type *type;
	bool lvalue;
	VarInfo *var;
	FuncInfo *func;
	int field_index;
} ExprInfo;

// AST should not have syntax errors. The returned module owns the type table,
// global symbols, and semantic side tables and must be freed with
// semantic_module_free().
SemanticModule *semantic_analyze(Program *program);
void semantic_module_free(SemanticModule *module);

// Transfers ownership of the type table to the caller. Semantic tables remain
// valid as long as the caller keeps the table alive.
TypeTable *semantic_take_types(SemanticModule *module);
TypePolicy semantic_type_policy(const SemanticModule *module);

const ExprInfo *semantic_expr_info(const SemanticModule *module,
								   const Exp *exp);
const VarInfo *semantic_var_decl(const SemanticModule *module,
								 const UntypedVarDef *var);
const VarInfo *semantic_param(const SemanticModule *module,
							  const ParamDec *param);
const FuncInfo *semantic_function(const SemanticModule *module,
								  const FunDec *func);
const StructInfo *semantic_struct_def(const SemanticModule *module,
									  const StructDefSpecifier *spec);
