#include "semantic.h"

#include "ast/ast_visitor.h"
#include "ir/types.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "utils/common.h"

extern unsigned int cmm_error_count;
extern int cmm_last_error_line;

static const TypePolicy source_type_policy = {
	.strict_array_size = CMM_ENABLE_COMPARE_ARRAY_SIZE != 0,
	.nominal_structs = CMM_ENABLE_NOMINAL_STRUCTS != 0,
};

typedef struct ExprValue {
	Type *type;
	bool lvalue;
} ExprValue;

typedef struct Scope {
	struct Scope *parent;
	STRMAP_T(VarInfo *) vars;
	STRMAP_T(StructInfo *) structs;
} Scope;

typedef struct Arena {
	DEQUE_T(void *) blocks;
} Arena;

typedef struct {
	const void *key;
	ExprInfo *value;
} ExprEntry;

typedef struct {
	const void *key;
	VarInfo *value;
} VarEntry;

typedef struct {
	const void *key;
	FuncInfo *value;
} FuncEntry;

typedef struct {
	const void *key;
	StructInfo *value;
} StructEntry;

typedef struct {
	ExprEntry *exprs;
	VarEntry *var_decls;
	VarEntry *params;
	FuncEntry *functions;
	StructEntry *struct_defs;
} SemanticTables;

typedef struct Checker {
	Arena arena;
	TypeTable *types;
	Type *t_int;
	Type *t_float;
	STRMAP_T(FuncInfo *) funcs;
	Scope *global_scope;
	bool in_function;
	Type *current_return;
	SemanticTables tables;
} Checker;

typedef struct SemanticContext {
	ASTVisitor base;
	Checker *checker;
	Scope *scope;
	ExprValue value;
	Type *type;
	bool declaring;
} SemanticContext;

struct SemanticModule {
	Checker checker;
	Scope global;
};

static void semantic_error(int lineno, int type, const char *format, ...) {
	if(lineno == cmm_last_error_line) {
		return;
	}
	fprintf(ERR_STREAM, "Error type %d at Line %d: ", type, lineno);
	va_list args;
	va_start(args, format);
	vfprintf(ERR_STREAM, format, args);
	va_end(args);
	fputc('\n', ERR_STREAM);
	++cmm_error_count;
	cmm_last_error_line = lineno;
}

static void *arena_alloc(Arena *arena, size_t size) {
	void *block = calloc(1, size);
	if(block == NULL) {
		abort();
	}
	dq_push_back_handle(arena->blocks, block);
	return block;
}

static void arena_free(Arena *arena) {
	dq_foreach(arena->blocks, i) {
		free(dq_at(arena->blocks, i));
	}
	dq_free_handle(arena->blocks);
}

static ExprInfo *expr_info(Checker *c, Exp *exp) {
	ExprInfo *info = hm_get(c->tables.exprs, exp);
	if(info != NULL) {
		return info;
	}
	info = arena_alloc(&c->arena, sizeof *info);
	info->field_index = -1;
	hm_put_handle(c->tables.exprs, exp, info);
	return info;
}

static bool is_invalid_type(Type *type) {
	if(type == NULL) {
		return true;
	}
	if(type->kind == TY_ARRAY) {
		return is_invalid_type(type->elem);
	}
	return false;
}

static int array_rank(const Type *type) {
	int rank = 0;
	while(type != NULL && type->kind == TY_ARRAY) {
		++rank;
		type = type->elem;
	}
	return rank;
}

static void check_var_type_features(Type *type, int lineno, const char *name) {
	if(type == NULL) {
		return;
	}
	if(!CMM_ENABLE_STRUCT_VARS && type->kind == TY_STRUCT) {
		semantic_error(lineno, 20, "struct variable '%s' requires FEATURE_ENABLE_STRUCT_VARS=1", name);
	}
	if(!CMM_ENABLE_HIGH_DIM_ARRAYS && array_rank(type) > 1) {
		semantic_error(lineno, 20, "variable '%s' requires FEATURE_ENABLE_HIGH_DIM_ARRAYS=1", name);
	}
}

static void check_param_type_features(Type *type, int lineno, const char *name) {
	if(type == NULL) {
		return;
	}
	if(!CMM_ENABLE_ARRAY_PARAMS && type->kind == TY_ARRAY) {
		semantic_error(lineno, 20, "array parameter '%s' requires FEATURE_ENABLE_ARRAY_PARAMS=1", name);
	}
	if(!CMM_ENABLE_STRUCT_VAR_PARAMS && type->kind == TY_STRUCT) {
		semantic_error(lineno, 20, "struct parameter '%s' requires FEATURE_ENABLE_STRUCT_VAR_PARAMS=1", name);
	}
	if(!CMM_ENABLE_HIGH_DIM_ARRAYS && array_rank(type) > 1) {
		semantic_error(lineno, 20, "parameter '%s' requires FEATURE_ENABLE_HIGH_DIM_ARRAYS=1", name);
	}
}

static void check_field_type_features(Type *type, int lineno, const char *name) {
	if(!CMM_ENABLE_HIGH_DIM_ARRAYS && array_rank(type) > 1) {
		semantic_error(lineno, 20, "field '%s' requires FEATURE_ENABLE_HIGH_DIM_ARRAYS=1", name);
	}
}

static VarInfo *find_var(Scope *scope, const char *name) {
#if CMM_ENABLE_NESTED_SCOPES
	for(; scope != NULL; scope = scope->parent) {
		VarInfo *var = strmap_get(scope->vars, name);
		if(var != NULL) {
			return var;
		}
	}
	return NULL;
#else
	if(scope == NULL) {
		return NULL;
	}
	return strmap_get(scope->vars, name);
#endif
}

static StructInfo *find_struct(Scope *scope, const char *name) {
#if CMM_ENABLE_NESTED_SCOPES
	for(; scope != NULL; scope = scope->parent) {
		StructInfo *info = strmap_get(scope->structs, name);
		if(info != NULL) {
			return info;
		}
	}
	return NULL;
#else
	if(scope == NULL) {
		return NULL;
	}
	return strmap_get(scope->structs, name);
#endif
}

static StructField *find_field(StructInfo *info, const char *name) {
	dq_foreach(info->fields, i) {
		StructField *field = &dq_at(info->fields, i);
		if(strcmp(field->name, name) == 0) {
			return field;
		}
	}
	return NULL;
}

static Scope *enter_scope(SemanticContext *ctx, Scope *storage) {
#if CMM_ENABLE_NESTED_SCOPES
	*storage = (Scope){.parent = ctx->scope};
	return storage;
#else
	(void)storage;
	return ctx->scope;
#endif
}

static void leave_scope(Scope *scope, Scope *storage) {
	(void)scope;
#if CMM_ENABLE_NESTED_SCOPES
	strmap_free_handle(storage->vars);
	strmap_free_handle(storage->structs);
#else
	(void)storage;
#endif
}

static StructInfo *new_struct_info(Checker *c, const char *tag) {
	return struct_info_new(c->types, tag);
}

static Type *array_type(Checker *c, Type *elem, int length) {
	return type_array(c->types, elem, length);
}

static Type *make_var_type(Checker *c, Type *base, DEQUE_T(int) dims,
						   size_t index) {
	if(index >= dq_len(dims)) {
		return base;
	}
	return array_type(c, make_var_type(c, base, dims, index + 1), dq_at(dims, index));
}

static VarInfo *define_var(Checker *c, Scope *scope, const char *name,
						   Type *type, VarStorage storage, int lineno) {
	if(strmap_has(scope->vars, name)) {
		semantic_error(lineno, 3, "redefinition of variable '%s'", name);
		return NULL;
	}
	if(find_struct(scope, name) != NULL) {
		semantic_error(lineno, 3, "variable '%s' conflicts with a previously defined struct", name);
	}
	VarInfo *info = arena_alloc(&c->arena, sizeof *info);
	info->name = name;
	info->type = type;
	info->storage = storage;
	strmap_put_handle(scope->vars, name, info);
	return info;
}

static void register_struct(Checker *c, Scope *scope, StructInfo *info,
							int lineno) {
	(void)c;
	if(info->tag == NULL) {
		return;
	}
	StructInfo *previous = find_struct(scope, info->tag);
	VarInfo *variable = find_var(scope, info->tag);
	if(previous != NULL) {
		semantic_error(lineno, 16, "struct name '%s' conflicts with a previous definition", info->tag);
		return;
	}
	if(variable != NULL) {
		semantic_error(lineno, 16, "struct name '%s' conflicts with a previous variable", info->tag);
	}
	strmap_put_handle(scope->structs, info->tag, info);
}

static ExprValue error_value(void) {
	return (ExprValue){.type = NULL, .lvalue = false};
}

static ExprValue expr_value(Type *type, bool lvalue) {
	return (ExprValue){.type = type, .lvalue = lvalue};
}

static ExprValue check_exp(SemanticContext *ctx, Exp *exp) {
	if(exp == NULL) {
		return error_value();
	}
	VISIT(exp, ctx);
	return ctx->value;
}

static Type *resolve_spec(SemanticContext *ctx, BaseSpecifier *spec) {
	if(spec == NULL) {
		return NULL;
	}
	bool declaring = ctx->declaring;
	ctx->declaring = false;
	VISIT(spec, ctx);
	ctx->declaring = declaring;
	return ctx->type;
}

static void declare_spec(SemanticContext *ctx, BaseSpecifier *spec) {
	if(spec == NULL) {
		return;
	}
	bool declaring = ctx->declaring;
	ctx->declaring = true;
	VISIT(spec, ctx);
	ctx->declaring = declaring;
}

static void check_stmt(SemanticContext *ctx, BaseStmt *stmt) {
	VISIT(stmt, ctx);
}

static bool numeric_operands(SemanticContext *ctx, Exp *exp,
							 Type **operand_type) {
	ExprValue lhs = check_exp(ctx, exp->lhs);
	ExprValue rhs = check_exp(ctx, exp->rhs);
	if(is_invalid_type(lhs.type) || is_invalid_type(rhs.type)) {
		return false;
	}
	if(!type_is_numeric(lhs.type) || !type_is_numeric(rhs.type) ||
	   lhs.type->kind != rhs.type->kind) {
		semantic_error(exp->super.lineno, 7, "invalid operand types for operator");
		return false;
	}
	*operand_type = lhs.type;
	return true;
}

static bool integer_operands(SemanticContext *ctx, Exp *exp) {
	ExprValue lhs = check_exp(ctx, exp->lhs);
	ExprValue rhs = check_exp(ctx, exp->rhs);
	if(is_invalid_type(lhs.type) || is_invalid_type(rhs.type)) {
		return false;
	}
	if(lhs.type->kind != TY_INT || rhs.type->kind != TY_INT) {
		semantic_error(exp->super.lineno, 7, "logical operands must have type int");
		return false;
	}
	return true;
}

static void check_condition(SemanticContext *ctx, Exp *cond) {
	Type *type = check_exp(ctx, cond).type;
	if(is_invalid_type(type)) {
		return;
	}
	if(type->kind != TY_INT) {
		semantic_error(cond->super.lineno, 7, "condition must have type int");
	}
}

static void check_compst_body(SemanticContext *ctx, CompSt *comp) {
	dq_foreach(comp->defs, i) {
		BaseDef *def = dq_at(comp->defs, i);
		VISIT(def, ctx);
	}
	dq_foreach(comp->stmts, i) {
		check_stmt(ctx, dq_at(comp->stmts, i));
	}
}

static void sem_visit_Program(ASTVisitor *base, Program *this) {
	SemanticContext *ctx = (SemanticContext *)base;
	dq_foreach(this->ext_defs, i) {
		BaseDef *def = dq_at(this->ext_defs, i);
		VISIT(def, ctx);
	}
}

static void sem_visit_SpecDef(ASTVisitor *base, SpecDef *this) {
	SemanticContext *ctx = (SemanticContext *)base;
	declare_spec(ctx, this->super.spec);
}

static void sem_visit_VarInitDefs(ASTVisitor *base, VarInitDefs *this) {
	SemanticContext *ctx = (SemanticContext *)base;
	Checker *c = ctx->checker;
	Type *base_type = resolve_spec(ctx, this->super.spec);
	dq_foreach(this->var_decs, i) {
		UntypedVarDef *var = dq_at(this->var_decs, i);
		Type *type = make_var_type(c, base_type, var->dims, 0);
		check_var_type_features(type, var->super.lineno, var->name);
		VarStorage storage = c->in_function ? VAR_LOCAL : VAR_GLOBAL;
		VarInfo *info = define_var(c, ctx->scope, var->name, type, storage, var->super.lineno);
		if(info != NULL) {
			hm_put_handle(c->tables.var_decls, var, info);
		}
		if(var->opt_init == NULL) {
			continue;
		}
		Type *init = check_exp(ctx, var->opt_init).type;
		if(is_invalid_type(type) || is_invalid_type(init)) {
			continue;
		}
		if(type->kind == TY_ARRAY || !types_compat(type, init, source_type_policy)) {
			semantic_error(var->super.lineno, 5, "type mismatch in initialization of '%s'", var->name);
		}
	}
}

static bool function_signature_equal(FuncInfo *info, Type *ret,
									 DEQUE_T(Type *) params) {
	if(!types_compat(info->ret, ret, source_type_policy)) {
		return false;
	}
	if(dq_len(info->param_types) != dq_len(params)) {
		return false;
	}
	dq_foreach(params, i) {
		if(!types_compat(dq_at(info->param_types, i), dq_at(params, i), source_type_policy)) {
			return false;
		}
	}
	return true;
}

static void sem_visit_FunDec(ASTVisitor *base, FunDec *this) {
	SemanticContext *ctx = (SemanticContext *)base;
	Checker *c = ctx->checker;
	Type *ret = resolve_spec(ctx, this->super.spec);

	DEQUE_T(Type *) params = NULL;
	dq_foreach(this->params, i) {
		ParamDec *param = dq_at(this->params, i);
		Type *base_type = resolve_spec(ctx, param->spec);
		Type *type = make_var_type(c, base_type, param->var_dec->dims, 0);
		check_param_type_features(type, param->var_dec->super.lineno, param->var_dec->name);
		dq_push_back_handle(params, type);
	}

#if CMM_ENABLE_FUNCTION_DECLARATIONS
	bool is_declaration = this->opt_body == NULL;
#else
	bool is_declaration = false;
#endif

	FuncInfo *info = strmap_get(c->funcs, this->name);
	if(info == NULL) {
		info = arena_alloc(&c->arena, sizeof *info);
		info->name = this->name;
		info->ret = ret;
		info->param_types = params;
		params = NULL;
		info->defined = !is_declaration;
		info->decl_line = is_declaration ? this->super.super.lineno : 0;
		strmap_put_handle(c->funcs, this->name, info);
	} else {
		if(!is_declaration && info->defined) {
			semantic_error(this->super.super.lineno, 4, "redefinition of function '%s'", this->name);
		} else if(!function_signature_equal(info, ret, params)) {
			if(!is_declaration) {
				semantic_error(this->super.super.lineno, 19, "definition of function '%s' conflicts with its declaration", this->name);
			} else if(info->defined) {
				semantic_error(this->super.super.lineno, 19, "declaration of function '%s' conflicts with its definition", this->name);
			} else {
				semantic_error(this->super.super.lineno, 19, "conflicting declarations of function '%s'", this->name);
			}
		}
		if(!is_declaration) {
			info->defined = true;
		} else if(info->decl_line == 0) {
			info->decl_line = this->super.super.lineno;
		}
		dq_free_handle(params);
		params = NULL;
	}
	hm_put_handle(c->tables.functions, this, info);

	if(this->opt_body != NULL) {
		Scope scope_storage;
		Scope *scope = enter_scope(ctx, &scope_storage);
		dq_foreach(this->params, i) {
			ParamDec *param = dq_at(this->params, i);
			Type *type;
			if(i < dq_len(info->param_types)) {
				type = dq_at(info->param_types, i);
			} else {
				Type *base_type = resolve_spec(ctx, param->spec);
				type = make_var_type(c, base_type, param->var_dec->dims, 0);
			}
			VarInfo *info = define_var(c, scope, param->var_dec->name, type, VAR_PARAM, param->var_dec->super.lineno);
			if(info != NULL) {
				hm_put_handle(c->tables.params, param, info);
			}
		}

		Type *previous_return = c->current_return;
		bool previous_in_function = c->in_function;
		c->current_return = ret;
		c->in_function = true;
		SemanticContext body = *ctx;
		body.scope = scope;
		check_compst_body(&body, this->opt_body);
		c->in_function = previous_in_function;
		c->current_return = previous_return;
		leave_scope(scope, &scope_storage);
	}
}

static void sem_visit_TypeSpecifier(ASTVisitor *base, TypeSpecifier *this) {
	SemanticContext *ctx = (SemanticContext *)base;
	if(strcmp(this->type, "int") == 0) {
		ctx->type = ctx->checker->t_int;
	} else if(strcmp(this->type, "float") == 0) {
		ctx->type = ctx->checker->t_float;
	} else {
		ctx->type = NULL;
	}
}

static void sem_visit_StructDeclSpecifier(ASTVisitor *base,
										  StructDeclSpecifier *this) {
	SemanticContext *ctx = (SemanticContext *)base;
	if(ctx->declaring) {
		ctx->type = NULL;
		return;
	}
	StructInfo *info = find_struct(ctx->scope, this->tag);
	if(info == NULL) {
		semantic_error(this->super.super.lineno, 17, "undefined struct '%s'", this->tag);
		ctx->type = NULL;
		return;
	}
	ctx->type = info->type;
}

static void sem_visit_StructDefSpecifier(ASTVisitor *base,
										 StructDefSpecifier *this) {
	SemanticContext *ctx = (SemanticContext *)base;
	Checker *c = ctx->checker;
	StructInfo *info = new_struct_info(c, this->opt_tag);
	dq_foreach(this->defs, i) {
		VarInitDefs *vars = (VarInitDefs *)dq_at(this->defs, i);
		if(vars == NULL) {
			continue;
		}
		Type *field_base = resolve_spec(ctx, vars->super.spec);
		dq_foreach(vars->var_decs, j) {
			UntypedVarDef *var = dq_at(vars->var_decs, j);
			if(var->opt_init != NULL) {
				semantic_error(var->super.lineno, 15, "initializer is not allowed in a struct definition");
			}
			Type *field_type = make_var_type(c, field_base, var->dims, 0);
			if(find_field(info, var->name) != NULL) {
				semantic_error(var->super.lineno, 15, "duplicate field '%s' in struct definition", var->name);
				continue;
			}
			check_field_type_features(field_type, var->super.lineno, var->name);
			StructField field = {.name = var->name, .type = field_type};
			dq_push_back_handle(info->fields, field);
		}
	}
	struct_info_finish(info);
	hm_put_handle(c->tables.struct_defs, this, info);
	register_struct(c, ctx->scope, info, this->super.super.lineno);
	ctx->type = info->type;
}

static void sem_visit_ExpStmt(ASTVisitor *base, ExpStmt *this) {
	SemanticContext *ctx = (SemanticContext *)base;
	(void)check_exp(ctx, this->exp);
}

static void sem_visit_ReturnStmt(ASTVisitor *base, ReturnStmt *this) {
	SemanticContext *ctx = (SemanticContext *)base;
	Checker *c = ctx->checker;
	Type *actual = check_exp(ctx, this->exp).type;
	if(c->current_return == NULL || is_invalid_type(actual) ||
	   is_invalid_type(c->current_return)) {
		return;
	}
	if(!types_compat(actual, c->current_return, source_type_policy)) {
		semantic_error(this->super.super.lineno, 8, "return type does not match function return type");
	}
}

static void sem_visit_CompSt(ASTVisitor *base, CompSt *this) {
	SemanticContext *ctx = (SemanticContext *)base;
	Scope child_storage;
	Scope *child = enter_scope(ctx, &child_storage);
	SemanticContext inner = *ctx;
	inner.scope = child;
	check_compst_body(&inner, this);
	leave_scope(child, &child_storage);
}

static void sem_visit_IfStmt(ASTVisitor *base, IfStmt *this) {
	SemanticContext *ctx = (SemanticContext *)base;
	check_condition(ctx, this->cond);
	check_stmt(ctx, this->then);
	check_stmt(ctx, this->opt_else);
}

static void sem_visit_WhileStmt(ASTVisitor *base, WhileStmt *this) {
	SemanticContext *ctx = (SemanticContext *)base;
	check_condition(ctx, this->cond);
	check_stmt(ctx, this->body);
}

static ExprValue check_exp_ID(Exp *this, SemanticContext *ctx) {
	VarInfo *var = find_var(ctx->scope, this->name);
	if(var == NULL) {
		semantic_error(this->super.lineno, 1, "undefined variable '%s'", this->name);
		return expr_value(NULL, true);
	}
	expr_info(ctx->checker, this)->var = var;
	return expr_value(var->type, true);
}

static ExprValue check_exp_INT(Exp *this, SemanticContext *ctx) {
	(void)this;
	return expr_value(ctx->checker->t_int, false);
}

static ExprValue check_exp_FLOAT(Exp *this, SemanticContext *ctx) {
	(void)this;
	return expr_value(ctx->checker->t_float, false);
}

static ExprValue check_exp_ASSIGN(Exp *this, SemanticContext *ctx) {
	ExprValue lhs = check_exp(ctx, this->lhs);
	ExprValue rhs = check_exp(ctx, this->rhs);
	if(!lhs.lvalue) {
		semantic_error(this->super.lineno, 6, "left operand of assignment is not an lvalue");
		return expr_value(is_invalid_type(lhs.type) ? NULL : lhs.type, false);
	}
	if(is_invalid_type(lhs.type) || is_invalid_type(rhs.type)) {
		return error_value();
	}
	if(lhs.type->kind == TY_ARRAY || !types_compat(lhs.type, rhs.type, source_type_policy)) {
		semantic_error(this->super.lineno, 5, "type mismatch in assignment");
		return error_value();
	}
	return expr_value(lhs.type, false);
}

static ExprValue check_exp_AND(Exp *this, SemanticContext *ctx) {
	if(!integer_operands(ctx, this)) {
		return error_value();
	}
	return expr_value(ctx->checker->t_int, false);
}

static ExprValue check_exp_OR(Exp *this, SemanticContext *ctx) {
	if(!integer_operands(ctx, this)) {
		return error_value();
	}
	return expr_value(ctx->checker->t_int, false);
}

static ExprValue check_numeric_binary(Exp *this, SemanticContext *ctx) {
	Type *operand = NULL;
	if(!numeric_operands(ctx, this, &operand)) {
		return error_value();
	}
	return expr_value(operand, false);
}

static ExprValue check_exp_ADD(Exp *this, SemanticContext *ctx) {
	return check_numeric_binary(this, ctx);
}

static ExprValue check_exp_SUB(Exp *this, SemanticContext *ctx) {
	return check_numeric_binary(this, ctx);
}

static ExprValue check_exp_MUL(Exp *this, SemanticContext *ctx) {
	return check_numeric_binary(this, ctx);
}

static ExprValue check_exp_DIV(Exp *this, SemanticContext *ctx) {
	return check_numeric_binary(this, ctx);
}

static ExprValue check_relational(Exp *this, SemanticContext *ctx) {
	Type *operand = NULL;
	if(!numeric_operands(ctx, this, &operand)) {
		return error_value();
	}
	return expr_value(ctx->checker->t_int, false);
}

static ExprValue check_exp_EQ(Exp *this, SemanticContext *ctx) {
	return check_relational(this, ctx);
}

static ExprValue check_exp_NE(Exp *this, SemanticContext *ctx) {
	return check_relational(this, ctx);
}

static ExprValue check_exp_LT(Exp *this, SemanticContext *ctx) {
	return check_relational(this, ctx);
}

static ExprValue check_exp_LE(Exp *this, SemanticContext *ctx) {
	return check_relational(this, ctx);
}

static ExprValue check_exp_GT(Exp *this, SemanticContext *ctx) {
	return check_relational(this, ctx);
}

static ExprValue check_exp_GE(Exp *this, SemanticContext *ctx) {
	return check_relational(this, ctx);
}

static ExprValue check_exp_NEG(Exp *this, SemanticContext *ctx) {
	ExprValue operand = check_exp(ctx, this->lhs);
	if(is_invalid_type(operand.type)) {
		return error_value();
	}
	if(!type_is_numeric(operand.type)) {
		semantic_error(this->super.lineno, 7, "invalid operand type for unary '-'");
		return error_value();
	}
	return expr_value(operand.type, false);
}

static ExprValue check_exp_NOT(Exp *this, SemanticContext *ctx) {
	ExprValue operand = check_exp(ctx, this->lhs);
	if(is_invalid_type(operand.type)) {
		return error_value();
	}
	if(operand.type->kind != TY_INT) {
		semantic_error(this->super.lineno, 7, "operand of '!' must have type int");
		return error_value();
	}
	return expr_value(ctx->checker->t_int, false);
}

static ExprValue check_exp_CALL_EXPR(Exp *this, SemanticContext *ctx) {
	Checker *c = ctx->checker;
	DEQUE_T(Type *) arg_types = NULL;
	dq_foreach(this->args, i) {
		ExprValue arg = check_exp(ctx, dq_at(this->args, i));
		dq_push_back_handle(arg_types, arg.type);
	}

	FuncInfo *func = strmap_get(c->funcs, this->name);
	if(func == NULL) {
		if(find_var(ctx->scope, this->name) != NULL) {
			semantic_error(this->super.lineno, 11, "'%s' is not a function", this->name);
		} else {
			semantic_error(this->super.lineno, 2, "undefined function '%s'", this->name);
		}
		dq_free_handle(arg_types);
		return error_value();
	}

	bool mismatch = dq_len(arg_types) != dq_len(func->param_types);
	size_t count = dq_len(arg_types);
	if(dq_len(func->param_types) < count) {
		count = dq_len(func->param_types);
	}
	for(size_t i = 0; i < count; ++i) {
		Type *actual = dq_at(arg_types, i);
		Type *expected = dq_at(func->param_types, i);
		if(!is_invalid_type(actual) && !is_invalid_type(expected) &&
		   !types_compat(actual, expected, source_type_policy)) {
			mismatch = true;
		}
	}
	if(mismatch) {
		semantic_error(this->super.lineno, 9, "argument count or type mismatch in call to '%s'", this->name);
	}
	expr_info(ctx->checker, this)->func = func;
	dq_free_handle(arg_types);
	return expr_value(func->ret, false);
}

static ExprValue check_exp_SUBSCRIPT(Exp *this, SemanticContext *ctx) {
	ExprValue base = check_exp(ctx, this->lhs);
	ExprValue index = check_exp(ctx, this->rhs);
	if(is_invalid_type(base.type)) {
		return expr_value(NULL, true);
	}
	if(base.type->kind != TY_ARRAY) {
		semantic_error(this->super.lineno, 10, "subscript operator applied to a non-array");
		return expr_value(NULL, true);
	}
	if(!is_invalid_type(index.type) && index.type->kind != TY_INT) {
		semantic_error(this->super.lineno, 12, "array subscript is not an integer");
	}
	return expr_value(base.type->elem, base.lvalue);
}

static ExprValue check_exp_MEMBER(Exp *this, SemanticContext *ctx) {
	ExprValue base = check_exp(ctx, this->lhs);
	if(is_invalid_type(base.type)) {
		return expr_value(NULL, true);
	}
	if(base.type->kind != TY_STRUCT) {
		semantic_error(this->super.lineno, 13, "member access on a non-struct");
		return expr_value(NULL, true);
	}
	StructField *field = find_field(base.type->struc, this->name);
	if(field == NULL) {
		semantic_error(this->super.lineno, 14, "struct has no field named '%s'", this->name);
		return expr_value(NULL, true);
	}
	dq_foreach(base.type->struc->fields, i) {
		if(&dq_at(base.type->struc->fields, i) == field) {
			expr_info(ctx->checker, this)->field_index = (int)i;
			break;
		}
	}
	return expr_value(field->type, base.lvalue);
}

static void sem_visit_Exp(ASTVisitor *base, Exp *this) {
	SemanticContext *ctx = (SemanticContext *)base;
	switch(this->kind) {
#define EXP_CASE(name)                            \
	case EXP_##name:                              \
		ctx->value = check_exp_##name(this, ctx); \
		break;
		APPLY(EXP_CASE, EXP_KINDS)
#undef EXP_CASE
	default:
		ctx->value = error_value();
		break;
	}
	ExprInfo *info = expr_info(ctx->checker, this);
	info->type = ctx->value.type;
	info->lvalue = ctx->value.lvalue;
}

static const ASTVisitor sem_visitor = {
	.visit_Program = sem_visit_Program,
	.visit_SpecDef = sem_visit_SpecDef,
	.visit_VarInitDefs = sem_visit_VarInitDefs,
	.visit_FunDec = sem_visit_FunDec,
	.visit_TypeSpecifier = sem_visit_TypeSpecifier,
	.visit_StructDeclSpecifier = sem_visit_StructDeclSpecifier,
	.visit_StructDefSpecifier = sem_visit_StructDefSpecifier,
	.visit_ExpStmt = sem_visit_ExpStmt,
	.visit_ReturnStmt = sem_visit_ReturnStmt,
	.visit_CompSt = sem_visit_CompSt,
	.visit_IfStmt = sem_visit_IfStmt,
	.visit_WhileStmt = sem_visit_WhileStmt,
	.visit_Exp = sem_visit_Exp,
};

static void define_builtin(Checker *c, const char *name, int param_count) {
	FuncInfo *info = arena_alloc(&c->arena, sizeof *info);
	info->name = name;
	info->ret = c->t_int;
	info->defined = true;
	info->is_builtin = true;
	info->decl_line = 0;
	for(int i = 0; i < param_count; ++i) {
		dq_push_back_handle(info->param_types, c->t_int);
	}
	strmap_put_handle(c->funcs, name, info);
}

SemanticModule *semantic_analyze(Program *program) {
	if(program == NULL) {
		return NULL;
	}

	SemanticModule *module = calloc(1, sizeof *module);
	if(module == NULL) {
		abort();
	}
	Checker *checker = &module->checker;
	checker->types = type_table_create();
	checker->t_int = type_int(checker->types);
	checker->t_float = type_float(checker->types);
	checker->global_scope = &module->global;

	define_builtin(checker, "read", 0);
	define_builtin(checker, "write", 1);

	SemanticContext ctx = {
		.base = sem_visitor,
		.checker = checker,
		.scope = &module->global,
	};
	VISIT(program, &ctx.base);

#if CMM_ENABLE_FUNCTION_DECLARATIONS
	// diagnostic order is ignored
	strmap_foreach(checker->funcs, entry) {
		FuncInfo *info = entry->value;
		if(info->decl_line != 0 && !info->defined) {
			semantic_error(info->decl_line, 18, "function '%s' declared but not defined", info->name);
		}
	}
#endif

	return module;
}

TypeTable *semantic_take_types(SemanticModule *module) {
	if(module == NULL) {
		return NULL;
	}
	TypeTable *types = module->checker.types;
	module->checker.types = NULL;
	return types;
}

TypePolicy semantic_type_policy(const SemanticModule *module) {
	(void)module;
	return source_type_policy;
}

const ExprInfo *semantic_expr_info(const SemanticModule *module,
								   const Exp *exp) {
	if(module == NULL) {
		return NULL;
	}
	return hm_get(module->checker.tables.exprs, exp);
}

const VarInfo *semantic_var_decl(const SemanticModule *module,
								 const UntypedVarDef *var) {
	if(module == NULL) {
		return NULL;
	}
	return hm_get(module->checker.tables.var_decls, var);
}

const VarInfo *semantic_param(const SemanticModule *module,
							  const ParamDec *param) {
	if(module == NULL) {
		return NULL;
	}
	return hm_get(module->checker.tables.params, param);
}

const FuncInfo *semantic_function(const SemanticModule *module,
								  const FunDec *func) {
	if(module == NULL) {
		return NULL;
	}
	return hm_get(module->checker.tables.functions, func);
}

const StructInfo *semantic_struct_def(const SemanticModule *module,
									  const StructDefSpecifier *spec) {
	if(module == NULL) {
		return NULL;
	}
	return hm_get(module->checker.tables.struct_defs, spec);
}

void semantic_module_free(SemanticModule *module) {
	if(module == NULL) {
		return;
	}
	Checker *checker = &module->checker;
	strmap_foreach(checker->funcs, entry) {
		FuncInfo *info = entry->value;
		dq_free_handle(info->param_types);
	}
	strmap_free_handle(module->global.vars);
	strmap_free_handle(module->global.structs);
	strmap_free_handle(checker->funcs);
	hm_free_handle(checker->tables.exprs);
	hm_free_handle(checker->tables.var_decls);
	hm_free_handle(checker->tables.params);
	hm_free_handle(checker->tables.functions);
	hm_free_handle(checker->tables.struct_defs);
	arena_free(&checker->arena);
	type_table_destroy(checker->types);
	free(module);
}
