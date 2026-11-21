#include "lower.h"

#include "ast/ast_visitor.h"
#include "ir/types.h"
#include "utils/common.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	const void *key;
	CirValue *value;
} VarBinding;

typedef struct {
	FunDec *ast;
	CirFunction *cir;
} FunctionWork;

typedef struct {
	VarInfo *var;
	CirValue *slot;
	Exp *init;
	Type *type;
} GlobalWork;

typedef struct Lower {
	ASTVisitor base;
	const SemanticModule *semantic;
	CirModule *module;
	CirFunction *fn;
	CirBlock *cur;
	VarBinding *vars;
	DEQUE_T(GlobalWork) globals;
	DEQUE_T(CirInst *) entry_allocas;
	unsigned next_temp;
	unsigned next_storage;
	unsigned next_label;
	bool ok;
} Lower;

static const ASTVisitor lower_visitor;

static bool is_aggregate(const Type *type) {
	return type != NULL &&
		   (type->kind == TY_ARRAY || type->kind == TY_STRUCT);
}

static void lower_error(Lower *lower, const char *format, ...) {
	if(!lower->ok) {
		return;
	}
	fprintf(stderr, "Cannot translate: ");
	va_list args;
	va_start(args, format);
	vfprintf(stderr, format, args);
	va_end(args);
	fputc('\n', stderr);
	lower->ok = false;
}

static const char *new_temp_name(Lower *lower) {
	return cir_format(lower->module, "t%u", ++lower->next_temp);
}

static const char *new_storage_name(Lower *lower, const char *base) {
	if(base == NULL) {
		base = "v";
	}
	// The IR simulator requires READ/PARAM names to start with a letter.
	return cir_format(lower->module, "v_%s_%u", base, ++lower->next_storage);
}

static CirValue *new_temp(Lower *lower, Type *type) {
	return cir_value_new(lower->module, CIR_VAL_TEMP, new_temp_name(lower), type);
}

static CirValue *new_addr(Lower *lower, Type *type) {
	return cir_value_new(lower->module, CIR_VAL_ADDR, new_temp_name(lower), type);
}

static CirValue *new_const_int(Lower *lower, int value) {
	char *text = cir_format(lower->module, "#%d", value);
	return cir_value_new(lower->module, CIR_VAL_CONST, text, NULL);
}

static CirValue *new_slot(Lower *lower, const char *base, Type *type) {
	CirValue *slot = cir_value_new(lower->module, CIR_VAL_SLOT, new_storage_name(lower, base), type);
	CirInst *inst = cir_inst_new(lower->module, CIR_ALLOCA);
	inst->result = slot;
	inst->type = type;
	dq_push_back_handle(lower->entry_allocas, inst);
	return slot;
}

static void append(Lower *lower, CirInst *inst) {
	if(lower->cur == NULL) {
		lower_error(lower, "instruction emitted outside a block");
		return;
	}
	dq_push_back_handle(lower->cur->insts, inst);
}

static bool terminated(const Lower *lower) {
	if(lower->cur == NULL || dq_empty(lower->cur->insts)) {
		return false;
	}
	CirInst *last = dq_back(lower->cur->insts);
	return last->op == CIR_BR || last->op == CIR_CONDBR ||
		   last->op == CIR_RET;
}

static CirBlock *new_block(Lower *lower) {
	if(lower->fn == NULL) {
		lower_error(lower, "block emitted outside a function");
		return NULL;
	}
	const char *name = cir_format(lower->module, ".L%u", ++lower->next_label);
	return cir_block_new(lower->module, lower->fn, name);
}

static void emit_br(Lower *lower, CirBlock *target) {
	if(lower->cur == NULL || terminated(lower)) {
		return;
	}
	CirInst *inst = cir_inst_new(lower->module, CIR_BR);
	inst->true_block = target;
	append(lower, inst);
}

static void emit_condbr(Lower *lower, CirCmp cmp, CirValue *a, CirValue *b,
						CirBlock *if_true, CirBlock *if_false) {
	if(lower->cur == NULL || terminated(lower)) {
		return;
	}
	CirInst *inst = cir_inst_new(lower->module, CIR_CONDBR);
	inst->a = a;
	inst->b = b;
	inst->cmp = cmp;
	inst->true_block = if_true;
	inst->false_block = if_false;
	append(lower, inst);
}

static void emit_ret(Lower *lower, CirValue *value) {
	if(lower->cur == NULL || terminated(lower)) {
		return;
	}
	CirInst *inst = cir_inst_new(lower->module, CIR_RET);
	inst->a = value;
	append(lower, inst);
}

static CirValue *find_binding(Lower *lower, const VarInfo *var) {
	return var != NULL ? hm_get(lower->vars, var) : NULL;
}

static void bind_var(Lower *lower, const VarInfo *var, CirValue *value) {
	if(var == NULL) {
		return;
	}
	hm_put_handle(lower->vars, var, value);
}

static CirValue *bind_local(Lower *lower, const VarInfo *var) {
	CirValue *value = find_binding(lower, var);
	if(value != NULL) {
		return value;
	}
	if(var == NULL || var->type == NULL) {
		lower_error(lower, "missing local variable information");
		return NULL;
	}
	value = new_slot(lower, var->name, var->type);
	bind_var(lower, var, value);
	return value;
}

static CirValue *bind_param(Lower *lower, const ParamDec *param) {
	const VarInfo *var = semantic_param(lower->semantic, param);
	if(var == NULL || var->type == NULL) {
		lower_error(lower, "missing parameter information");
		return NULL;
	}
	CirValue *value = cir_value_new(
		lower->module,
		is_aggregate(var->type) ? CIR_VAL_ADDR : CIR_VAL_SLOT,
		new_storage_name(lower, var->name),
		var->type);
	dq_push_back_handle(lower->fn->params, value);
	bind_var(lower, var, value);
	return value;
}

static void bind_globals(Lower *lower) {
	dq_foreach(lower->globals, i) {
		GlobalWork *global = &dq_at(lower->globals, i);
		bind_var(lower, global->var, global->slot);
	}
}

static CirValue *name_address(Lower *lower, CirValue *value) {
	if(value == NULL) {
		return NULL;
	}
	if(value->kind == CIR_VAL_SLOT) {
		return value;
	}
	if(value->kind == CIR_VAL_ADDR) {
		return value;
	}
	lower_error(lower, "expression is not addressable");
	return NULL;
}

static CirValue *lower_load(Lower *lower, CirValue *address) {
	if(address == NULL) {
		return new_const_int(lower, 0);
	}
	CirValue *value = new_temp(lower, address->type);
	CirInst *inst = cir_inst_new(lower->module, CIR_LOAD);
	inst->result = value;
	inst->a = address;
	append(lower, inst);
	return value;
}

static void lower_store(Lower *lower, CirValue *address, CirValue *value,
						Type *type) {
	if(address == NULL || value == NULL) {
		lower_error(lower, "store with missing operand");
		return;
	}
	if(is_aggregate(type)) {
		CirInst *inst = cir_inst_new(lower->module, CIR_COPY);
		inst->a = address;
		inst->b = value;
		inst->type = type;
		append(lower, inst);
		return;
	}
	CirInst *inst = cir_inst_new(lower->module, CIR_STORE);
	inst->a = address;
	inst->b = value;
	inst->type = type;
	append(lower, inst);
}

static CirValue *lower_exp(Lower *lower, Exp *exp);
static CirValue *lower_lvalue_addr(Lower *lower, Exp *exp);
static void lower_cond(Lower *lower, Exp *exp, CirBlock *if_true,
					   CirBlock *if_false);

static CirValue *lower_value(Lower *lower, Exp *exp) {
	return lower_exp(lower, exp);
}

static CirValue *lower_subscript_addr(Lower *lower, Exp *exp) {
	CirValue *base = lower_exp(lower, exp->lhs);
	if(base == NULL) {
		return NULL;
	}
	if(base->type == NULL || base->type->kind != TY_ARRAY) {
		lower_error(lower, "subscript applied to a non-array");
		return NULL;
	}
	CirValue *index = lower_value(lower, exp->rhs);
	CirValue *result = new_addr(lower, base->type->elem);
	CirInst *inst = cir_inst_new(lower->module, CIR_GEP);
	inst->result = result;
	inst->a = base;
	inst->b = index;
	inst->type = base->type->elem;
	inst->offset = 0;
	append(lower, inst);
	return result;
}

static CirValue *lower_member_addr(Lower *lower, Exp *exp) {
	CirValue *base = lower_exp(lower, exp->lhs);
	if(base == NULL) {
		return NULL;
	}
	if(base->type == NULL || base->type->kind != TY_STRUCT ||
	   base->type->struc == NULL) {
		lower_error(lower, "member access on a non-struct");
		return NULL;
	}
	const ExprInfo *info = semantic_expr_info(lower->semantic, exp);
	if(info == NULL || info->field_index < 0 ||
	   (size_t)info->field_index >= dq_len(base->type->struc->fields)) {
		lower_error(lower, "missing struct member information");
		return NULL;
	}
	StructField *field = &dq_at(base->type->struc->fields,
								(size_t)info->field_index);
	CirValue *result = new_addr(lower, field->type);
	CirInst *inst = cir_inst_new(lower->module, CIR_GEP);
	inst->result = result;
	inst->a = base;
	inst->b = NULL;
	inst->type = field->type;
	inst->offset = (int)field->offset;
	append(lower, inst);
	return result;
}

static CirValue *lower_lvalue_addr(Lower *lower, Exp *exp) {
	if(exp == NULL) {
		lower_error(lower, "missing assignment target");
		return NULL;
	}
	switch(exp->kind) {
	case EXP_ID: {
		const ExprInfo *info = semantic_expr_info(lower->semantic, exp);
		if(info == NULL || info->var == NULL) {
			lower_error(lower, "missing variable information");
			return NULL;
		}
		return name_address(lower, find_binding(lower, info->var));
	}
	case EXP_SUBSCRIPT:
		return name_address(lower, lower_subscript_addr(lower, exp));
	case EXP_MEMBER:
		return name_address(lower, lower_member_addr(lower, exp));
	default:
		lower_error(lower, "left operand of assignment is not an lvalue");
		return NULL;
	}
}

static void lower_bool_cond(Lower *lower, Exp *exp, CirBlock *if_true,
							CirBlock *if_false) {
	if(exp == NULL) {
		emit_br(lower, if_false);
		return;
	}
	switch(exp->kind) {
	case EXP_NOT:
		lower_cond(lower, exp->lhs, if_false, if_true);
		return;
	case EXP_AND: {
		CirBlock *middle = new_block(lower);
		lower_cond(lower, exp->lhs, middle, if_false);
		lower->cur = middle;
		lower_cond(lower, exp->rhs, if_true, if_false);
		return;
	}
	case EXP_OR: {
		CirBlock *middle = new_block(lower);
		lower_cond(lower, exp->lhs, if_true, middle);
		lower->cur = middle;
		lower_cond(lower, exp->rhs, if_true, if_false);
		return;
	}
	case EXP_EQ:
	case EXP_NE:
	case EXP_LT:
	case EXP_LE:
	case EXP_GT:
	case EXP_GE: {
		CirValue *lhs = lower_value(lower, exp->lhs);
		CirValue *rhs = lower_value(lower, exp->rhs);
		CirCmp cmp = CIR_EQ;
		switch(exp->kind) {
		case EXP_EQ:
			cmp = CIR_EQ;
			break;
		case EXP_NE:
			cmp = CIR_NE;
			break;
		case EXP_LT:
			cmp = CIR_LT;
			break;
		case EXP_LE:
			cmp = CIR_LE;
			break;
		case EXP_GT:
			cmp = CIR_GT;
			break;
		case EXP_GE:
			cmp = CIR_GE;
			break;
		default:
			break;
		}
		emit_condbr(lower, cmp, lhs, rhs, if_true, if_false);
		return;
	}
	default: {
		CirValue *value = lower_value(lower, exp);
		emit_condbr(lower, CIR_NE, value, new_const_int(lower, 0), if_true, if_false);
		return;
	}
	}
}

static void lower_cond(Lower *lower, Exp *exp, CirBlock *if_true,
					   CirBlock *if_false) {
	lower_bool_cond(lower, exp, if_true, if_false);
}

static CirValue *lower_bool_value(Lower *lower, Exp *exp) {
	const ExprInfo *info = semantic_expr_info(lower->semantic, exp);
	Type *type = info != NULL ? info->type : NULL;
	CirValue *slot = new_slot(lower, "b", type);
	CirBlock *if_true = new_block(lower);
	CirBlock *if_false = new_block(lower);
	CirBlock *end = new_block(lower);

	lower_cond(lower, exp, if_true, if_false);
	lower->cur = if_true;
	lower_store(lower, slot, new_const_int(lower, 1), type);
	emit_br(lower, end);
	lower->cur = if_false;
	lower_store(lower, slot, new_const_int(lower, 0), type);
	emit_br(lower, end);
	lower->cur = end;
	return lower_load(lower, slot);
}

static CirValue *lower_call(Lower *lower, Exp *exp) {
	const ExprInfo *expr_info = semantic_expr_info(lower->semantic, exp);
	FuncInfo *func = expr_info != NULL ? expr_info->func : NULL;
	if(func == NULL) {
		lower_error(lower, "missing function information");
		return new_const_int(lower, 0);
	}
	if(strcmp(func->name, "read") == 0) {
		CirValue *result = new_temp(lower, func->ret);
		CirInst *inst = cir_inst_new(lower->module, CIR_CALL);
		inst->result = result;
		inst->callee = cir_strdup(lower->module, func->name);
		append(lower, inst);
		return result;
	}
	if(strcmp(func->name, "write") == 0) {
		CirValue *argument = new_const_int(lower, 0);
		if(!dq_empty(exp->args)) {
			argument = lower_value(lower, dq_front(exp->args));
		}
		CirInst *inst = cir_inst_new(lower->module, CIR_CALL);
		inst->callee = cir_strdup(lower->module, func->name);
		dq_push_back_handle(inst->args, argument);
		append(lower, inst);
		return new_const_int(lower, 0);
	}
	if(is_aggregate(func->ret)) {
		lower_error(lower, "aggregate return values are not supported");
		return new_const_int(lower, 0);
	}

	CirInst *inst = cir_inst_new(lower->module, CIR_CALL);
	inst->callee = cir_strdup(lower->module, func->name);
	dq_foreach(exp->args, i) {
		CirValue *argument = lower_exp(lower, dq_at(exp->args, i));
		if(argument == NULL) {
			argument = new_const_int(lower, 0);
		}
		dq_push_back_handle(inst->args, argument);
	}
	inst->result = new_temp(lower, func->ret);
	append(lower, inst);
	return inst->result;
}

static CirValue *lower_exp(Lower *lower, Exp *exp) {
	if(exp == NULL) {
		return new_const_int(lower, 0);
	}
	const ExprInfo *info = semantic_expr_info(lower->semantic, exp);
	Type *type = info != NULL ? info->type : NULL;

	switch(exp->kind) {
	case EXP_ID: {
		VarInfo *var = info != NULL ? info->var : NULL;
		CirValue *value = name_address(lower, find_binding(lower, var));
		if(value == NULL) {
			lower_error(lower, "missing variable '%s'", var != NULL ? var->name : "?");
			return new_const_int(lower, 0);
		}
		return is_aggregate(type) ? value : lower_load(lower, value);
	}
	case EXP_INT:
		return new_const_int(lower, exp->int_val);
	case EXP_FLOAT:
		return new_const_int(lower, (int)exp->float_val);
	case EXP_ASSIGN: {
		CirValue *address = lower_lvalue_addr(lower, exp->lhs);
		CirValue *value = lower_exp(lower, exp->rhs);
		lower_store(lower, address, value, type);
		return is_aggregate(type) ? address : value;
	}
	case EXP_ADD:
	case EXP_SUB:
	case EXP_MUL:
	case EXP_DIV: {
		CirValue *lhs = lower_value(lower, exp->lhs);
		CirValue *rhs = lower_value(lower, exp->rhs);
		CirValue *result = new_temp(lower, type);
		CirInst *inst = cir_inst_new(lower->module, CIR_BIN);
		inst->result = result;
		inst->a = lhs;
		inst->b = rhs;
		inst->type = type;
		switch(exp->kind) {
		case EXP_ADD:
			inst->bin = CIR_ADD;
			break;
		case EXP_SUB:
			inst->bin = CIR_SUB;
			break;
		case EXP_MUL:
			inst->bin = CIR_MUL;
			break;
		default:
			inst->bin = CIR_DIV;
			break;
		}
		append(lower, inst);
		return result;
	}
	case EXP_NEG: {
		CirValue *operand = lower_value(lower, exp->lhs);
		if(operand != NULL && operand->kind == CIR_VAL_CONST) {
			long value = strtol(operand->name + 1, NULL, 10);
			return new_const_int(lower, (int)-value);
		}
		CirValue *result = new_temp(lower, type);
		CirInst *inst = cir_inst_new(lower->module, CIR_BIN);
		inst->result = result;
		inst->a = new_const_int(lower, 0);
		inst->b = operand;
		inst->type = type;
		inst->bin = CIR_SUB;
		append(lower, inst);
		return result;
	}
	case EXP_NOT:
	case EXP_AND:
	case EXP_OR:
	case EXP_EQ:
	case EXP_NE:
	case EXP_LT:
	case EXP_LE:
	case EXP_GT:
	case EXP_GE:
		return lower_bool_value(lower, exp);
	case EXP_CALL_EXPR:
		return lower_call(lower, exp);
	case EXP_SUBSCRIPT: {
		CirValue *address = lower_subscript_addr(lower, exp);
		if(address == NULL) {
			return new_const_int(lower, 0);
		}
		return is_aggregate(type) ? address : lower_load(lower, address);
	}
	case EXP_MEMBER: {
		CirValue *address = lower_member_addr(lower, exp);
		if(address == NULL) {
			return new_const_int(lower, 0);
		}
		return is_aggregate(type) ? address : lower_load(lower, address);
	}
	default:
		lower_error(lower, "unsupported expression kind %d", (int)exp->kind);
		return new_const_int(lower, 0);
	}
}

static void lower_compst(Lower *lower, CompSt *comp);

static void lower_var_init_defs(Lower *lower, VarInitDefs *defs) {
	dq_foreach(defs->var_decs, i) {
		UntypedVarDef *var = dq_at(defs->var_decs, i);
		const VarInfo *info = semantic_var_decl(lower->semantic, var);
		if(info == NULL) {
			lower_error(lower, "missing declaration information for '%s'", var->name);
			continue;
		}
		CirValue *slot = bind_local(lower, info);
		if(slot == NULL) {
			continue;
		}
		if(var->opt_init != NULL) {
			CirValue *value = lower_exp(lower, var->opt_init);
			lower_store(lower, slot, value, info->type);
		}
	}
}

static void lower_compst(Lower *lower, CompSt *comp) {
	dq_foreach(comp->defs, i) {
		if(terminated(lower)) {
			return;
		}
		BaseDef *def = dq_at(comp->defs, i);
		if(def != NULL) {
			VISIT(def, &lower->base);
		}
	}
	dq_foreach(comp->stmts, i) {
		if(terminated(lower)) {
			return;
		}
		BaseStmt *stmt = dq_at(comp->stmts, i);
		if(stmt != NULL) {
			VISIT(stmt, &lower->base);
		}
	}
}

static void lower_visit_SpecDef(ASTVisitor *base, SpecDef *this) {
	(void)base;
	(void)this;
}

static void lower_visit_VarInitDefs(ASTVisitor *base, VarInitDefs *this) {
	Lower *lower = (Lower *)base;
	lower_var_init_defs(lower, this);
}

static void lower_visit_ExpStmt(ASTVisitor *base, ExpStmt *this) {
	Lower *lower = (Lower *)base;
	(void)lower_exp(lower, this->exp);
}

static void lower_visit_ReturnStmt(ASTVisitor *base, ReturnStmt *this) {
	Lower *lower = (Lower *)base;
	CirValue *value = new_const_int(lower, 0);
	if(this->exp != NULL) {
		const ExprInfo *info = semantic_expr_info(lower->semantic, this->exp);
		if(info != NULL && is_aggregate(info->type)) {
			lower_error(lower, "aggregate return values are not supported");
			return;
		}
		value = lower_value(lower, this->exp);
	}
	emit_ret(lower, value);
}

static void lower_visit_CompSt(ASTVisitor *base, CompSt *this) {
	Lower *lower = (Lower *)base;
	lower_compst(lower, this);
}

static void lower_visit_IfStmt(ASTVisitor *base, IfStmt *this) {
	Lower *lower = (Lower *)base;
	CirBlock *if_true = new_block(lower);
	CirBlock *if_false = this->opt_else != NULL ? new_block(lower) : NULL;
	CirBlock *end = new_block(lower);
	lower_cond(lower, this->cond, if_true, if_false != NULL ? if_false : end);
	lower->cur = if_true;
	VISIT(this->then, &lower->base);
	emit_br(lower, end);
	if(if_false != NULL) {
		lower->cur = if_false;
		VISIT(this->opt_else, &lower->base);
		emit_br(lower, end);
	}
	lower->cur = end;
}

static void lower_visit_WhileStmt(ASTVisitor *base, WhileStmt *this) {
	Lower *lower = (Lower *)base;
	CirBlock *condition = new_block(lower);
	CirBlock *body = new_block(lower);
	CirBlock *end = new_block(lower);
	emit_br(lower, condition);
	lower->cur = condition;
	lower_cond(lower, this->cond, body, end);
	lower->cur = body;
	VISIT(this->body, &lower->base);
	emit_br(lower, condition);
	lower->cur = end;
}

static void lower_visit_FunDec(ASTVisitor *base, FunDec *this) {
	(void)base;
	(void)this;
}

static const ASTVisitor lower_visitor = {
	.visit_Program = NULL,
	.visit_SpecDef = lower_visit_SpecDef,
	.visit_VarInitDefs = lower_visit_VarInitDefs,
	.visit_FunDec = lower_visit_FunDec,
	.visit_ExpStmt = lower_visit_ExpStmt,
	.visit_ReturnStmt = lower_visit_ReturnStmt,
	.visit_CompSt = lower_visit_CompSt,
	.visit_IfStmt = lower_visit_IfStmt,
	.visit_WhileStmt = lower_visit_WhileStmt,
};

static void flush_entry_allocas(Lower *lower) {
	for(size_t i = dq_len(lower->entry_allocas); i > 0; --i) {
		dq_push_front_handle(lower->fn->entry->insts,
							 dq_at(lower->entry_allocas, i - 1));
	}
	dq_free_handle(lower->entry_allocas);
	lower->entry_allocas = NULL;
}

static void lower_function(Lower *lower, FunDec *ast, CirFunction *function) {
	lower->fn = function;
	lower->cur = function->entry;
	lower->vars = NULL;
	lower->entry_allocas = NULL;

	bind_globals(lower);

	dq_foreach(ast->params, i) {
		bind_param(lower, dq_at(ast->params, i));
	}

	if(strcmp(ast->name, "main") == 0) {
		dq_foreach(lower->globals, i) {
			GlobalWork *global = &dq_at(lower->globals, i);
			CirInst *alloca = cir_inst_new(lower->module, CIR_ALLOCA);
			alloca->result = global->slot;
			alloca->type = global->type;
			dq_push_back_handle(lower->entry_allocas, alloca);
			if(global->init != NULL) {
				CirValue *value = lower_exp(lower, global->init);
				lower_store(lower, global->slot, value, global->type);
			} else if(!is_aggregate(global->type)) {
				lower_store(lower, global->slot, new_const_int(lower, 0), global->type);
			}
		}
	}

	lower_compst(lower, ast->opt_body);
	if(!terminated(lower)) {
		emit_ret(lower, new_const_int(lower, 0));
	}
	flush_entry_allocas(lower);
	hm_free_handle(lower->vars);
	dq_free_handle(lower->entry_allocas);
	lower->vars = NULL;
	lower->fn = NULL;
	lower->cur = NULL;
}

CirModule *cir_lower(const SemanticModule *semantic, Program *program) {
	if(semantic == NULL || program == NULL) {
		return NULL;
	}
	CirModule *module = cir_module_new();
	Lower lower = {
		.base = lower_visitor,
		.semantic = semantic,
		.module = module,
		.ok = true,
	};

	// Global slots exist before any function body so calls in initializers and
	// ordinary functions see stable addresses.
	dq_foreach(program->ext_defs, i) {
		BaseDef *def = dq_at(program->ext_defs, i);
		if(def == NULL) {
			continue;
		}
		if(def->super.accept != VarInitDefs_accept) {
			continue;
		}
		VarInitDefs *defs = (VarInitDefs *)def;
		dq_foreach(defs->var_decs, j) {
			UntypedVarDef *var = dq_at(defs->var_decs, j);
			const VarInfo *info = semantic_var_decl(semantic, var);
			if(info == NULL || info->storage != VAR_GLOBAL) {
				continue;
			}
			CirValue *slot = cir_value_new(
				module, CIR_VAL_SLOT, new_storage_name(&lower, info->name), info->type);
			GlobalWork global = {
				.var = (VarInfo *)info,
				.slot = slot,
				.init = var->opt_init,
				.type = info->type,
			};
			dq_push_back_handle(lower.globals, global);
			cir_global_new(module, slot->name, info->type, slot);
		}
	}

	DEQUE_T(FunctionWork) work = NULL;
	dq_foreach(program->ext_defs, i) {
		BaseDef *def = dq_at(program->ext_defs, i);
		if(def == NULL) {
			continue;
		}
		if(def->super.accept != FunDec_accept) {
			continue;
		}
		FunDec *function = (FunDec *)def;
		if(function->opt_body == NULL) {
			continue;
		}
		FuncInfo *info = (FuncInfo *)semantic_function(semantic, function);
		if(info == NULL) {
			lower_error(&lower, "missing function information for '%s'", function->name);
			continue;
		}
		CirFunction *cir = cir_function_new(module, function->name, info->ret);
		CirBlock *entry = cir_block_new(module, cir, ".entry");
		cir->entry = entry;
		FunctionWork item = {.ast = function, .cir = cir};
		dq_push_back_handle(work, item);
	}

	// main first: its prelude establishes every global address in the MMC
	// target before another function's symbols are parsed.
	for(int pass = 0; pass < 2; ++pass) {
		dq_foreach(work, i) {
			FunctionWork *item = &dq_at(work, i);
			bool is_main = strcmp(item->ast->name, "main") == 0;
			if((pass == 0) != is_main) {
				continue;
			}
			lower_function(&lower, item->ast, item->cir);
		}
	}

	dq_free_handle(work);
	dq_free_handle(lower.globals);
	if(!lower.ok) {
		cir_module_free(module);
		return NULL;
	}
	return module;
}
