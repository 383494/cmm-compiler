#include "mmc.h"

#include "ir/types.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
	OP_CONST,
	OP_NAME,
	OP_ADDR,
	OP_DEREF,
} OperandKind;

typedef struct Operand {
	OperandKind kind;
	const char *name;
	int value;
} Operand;

typedef enum {
	RAW_LABEL,
	RAW_DEC,
	RAW_READ,
	RAW_WRITE,
	RAW_ARG,
	RAW_RETURN,
	RAW_GOTO,
	RAW_IF,
	RAW_ASSIGN,
	RAW_CALL,
} RawOp;

typedef struct RawInst {
	RawOp op;
	int line;
	const char *label;    // LABEL / GOTO / IF target
	const char *name;     // DEC, READ, ASSIGN lhs, CALL result
	const char *callee;   // CALL
	bool lhs_deref;
	bool has_bin;
	char bin_op;
	Operand a;
	Operand b;
	const char *cmp;
	int dec_size;
	DEQUE_T(Operand) args;   // CALL args in source parameter order
} RawInst;

typedef struct RawFunction {
	const char *name;
	int line;
	DEQUE_T(const char *) params;
	DEQUE_T(RawInst) insts;
} RawFunction;

typedef struct NameUse {
	const char *name;
	int first_func;
	bool shared;
	bool has_dec;
	unsigned dec_size;
	int dec_line;
	bool has_param;
	int param_func;
	int param_line;
	int line;
} NameUse;

typedef enum {
	SYM_UNKNOWN,
	SYM_INT,
	SYM_PTR,
	SYM_AGG,
} SymKind;

typedef struct PtrExpr {
	CirValue *base;    // address value: SLOT, GLOBAL, or ADDR
	CirValue *index;   // i32 element index, or NULL
	int offset;        // byte offset
} PtrExpr;

typedef struct Sym {
	const char *name;
	SymKind kind;
	bool is_global;
	bool is_param;
	bool is_agg;
	unsigned dec_size;
	int func_index;
	CirValue *storage;
	PtrExpr *ptr;
} Sym;

typedef struct FuncInfo {
	RawFunction *raw;
	int index;
	CirFunction *cir;
	DEQUE_T(Sym *) params;
	STRMAP_T(Sym *) syms;
	STRMAP_T(CirBlock *) labels;
} FuncInfo;

typedef struct Trans {
	CirModule *module;
	FILE *err;
	bool ok;
	unsigned next_temp;
	unsigned next_block;
	Type *agg_param_type;
	DEQUE_T(RawFunction) raw_funcs;
	DEQUE_T(FuncInfo *) funcs;
	STRMAP_T(FuncInfo *) func_by_name;
	STRMAP_T(int) labels_global;
	STRMAP_T(NameUse *) uses;
	STRMAP_T(Sym *) globals;
	STRMAP_T(int) used_names;
} Trans;

static void trans_cleanup(Trans *t, bool keep_module) {
	dq_foreach(t->raw_funcs, i) {
		RawFunction *f = &dq_at(t->raw_funcs, i);
		dq_foreach(f->insts, j) {
			RawInst *inst = &dq_at(f->insts, j);
			dq_free_handle(inst->args);
		}
		dq_free_handle(f->insts);
		dq_free_handle(f->params);
	}
	dq_free_handle(t->raw_funcs);
	dq_foreach(t->funcs, i) {
		FuncInfo *fi = dq_at(t->funcs, i);
		dq_free_handle(fi->params);
		strmap_free_handle(fi->syms);
		strmap_free_handle(fi->labels);
	}
	dq_free_handle(t->funcs);
	strmap_free_handle(t->func_by_name);
	strmap_free_handle(t->labels_global);
	strmap_free_handle(t->uses);
	strmap_free_handle(t->globals);
	strmap_free_handle(t->used_names);
	if(t->module != NULL && !keep_module) {
		cir_module_free(t->module);
	}
}

static bool fail(Trans *t, int line, const char *format, ...)
	__attribute__((format(printf, 3, 4)));
static bool fail(Trans *t, int line, const char *format, ...) {
	if(!t->ok) {
		return false;
	}
	t->ok = false;
	if(t->err != NULL) {
		if(line > 0) {
			fprintf(t->err, "MMC translator: line %d: ", line);
		} else {
			fprintf(t->err, "MMC translator: ");
		}
		va_list args;
		va_start(args, format);
		vfprintf(t->err, format, args);
		va_end(args);
		fputc('\n', t->err);
	}
	return false;
}

static bool is_name(const char *text) {
	if(text == NULL || text[0] == '\0' ||
	   !(isalpha((unsigned char)text[0]) || text[0] == '_')) {
		return false;
	}
	for(const char *p = text + 1; *p != '\0'; ++p) {
		if(!(isalnum((unsigned char)*p) || *p == '_')) {
			return false;
		}
	}
	return true;
}

static bool is_label(const char *text) {
	if(text == NULL || text[0] == '\0' ||
	   !(isalpha((unsigned char)text[0]) || text[0] == '_' ||
		 text[0] == '.')) {
		return false;
	}
	for(const char *p = text + 1; *p != '\0'; ++p) {
		if(!(isalnum((unsigned char)*p) || *p == '_' || *p == '.')) {
			return false;
		}
	}
	return true;
}

static bool parse_int_token(const char *text, int *value) {
	if(text == NULL || text[0] == '\0') {
		return false;
	}
	errno = 0;
	char *end = NULL;
	long parsed = strtol(text, &end, 10);
	if(errno != 0 || end == text || *end != '\0' ||
	   parsed < INT_MIN || parsed > INT_MAX) {
		return false;
	}
	*value = (int)parsed;
	return true;
}

static const char *dup_string(Trans *t, const char *text) {
	return cir_strdup(t->module, text);
}

static bool parse_operand(Trans *t, const char *token, int line, Operand *out) {
	memset(out, 0, sizeof *out);
	if(token == NULL || token[0] == '\0') {
		return fail(t, line, "missing operand");
	}
	if(token[0] == '#') {
		int value = 0;
		if(!parse_int_token(token + 1, &value)) {
			return fail(t, line, "malformed constant '%s'", token);
		}
		out->kind = OP_CONST;
		out->value = value;
		return true;
	}
	if(token[0] == '&' || token[0] == '*') {
		const char *name = token + 1;
		if(!is_name(name)) {
			return fail(t, line, "malformed operand '%s'", token);
		}
		out->kind = token[0] == '&' ? OP_ADDR : OP_DEREF;
		out->name = dup_string(t, name);
		return true;
	}
	if(!is_name(token)) {
		return fail(t, line, "malformed operand '%s'", token);
	}
	out->kind = OP_NAME;
	out->name = dup_string(t, token);
	return true;
}

static bool add_label_info(Trans *t, const char *name, int line) {
	if(strmap_has(t->labels_global, name)) {
		return fail(t, line, "duplicate label or function '%s'", name);
	}
	strmap_put_handle(t->labels_global, name, (void *)1);
	return true;
}

static bool parse_parameters(Trans *t, int cur_func, const char *name, int line) {
	if(cur_func < 0) {
		return fail(t, line, "PARAM outside a function");
	}
	RawFunction *fn = &dq_at(t->raw_funcs, (size_t)cur_func);
	if(dq_len(fn->insts) != 0) {
		return fail(t, line, "PARAM after function body instructions");
	}
	for(size_t i = 0; i < dq_len(fn->params); ++i) {
		if(strcmp(dq_at(fn->params, i), name) == 0) {
			return fail(t, line, "duplicate parameter '%s'", name);
		}
	}
	dq_push_back_handle(fn->params, name);
	return true;
}

static bool parse_mmc_lines(Trans *t, FILE *in) {
	char *line = NULL;
	size_t capacity = 0;
	ssize_t length = 0;
	int line_number = 0;
	int cur_func = -1;

	while((length = getline(&line, &capacity, in)) >= 0) {
		(void)length;
		++line_number;
		char *tokens[8];
		size_t count = 0;
		char *p = line;
		while(*p != '\0') {
			while(*p != '\0' && isspace((unsigned char)*p)) {
				*p++ = '\0';
			}
			if(*p == '\0') {
				break;
			}
			if(count == sizeof tokens / sizeof tokens[0]) {
				free(line);
				return fail(t, line_number, "too many tokens");
			}
			tokens[count++] = p;
			while(*p != '\0' && !isspace((unsigned char)*p)) {
				++p;
			}
		}
		if(count == 0) {
			continue;
		}
		const char *head = tokens[0];

		if(strcmp(head, "FUNCTION") == 0 || strcmp(head, "LABEL") == 0) {
			bool is_function = strcmp(head, "FUNCTION") == 0;
			if(count != 3 || strcmp(tokens[2], ":") != 0) {
				free(line);
				return fail(t, line_number, "expected '%s name :'", head);
			}
			const char *name = tokens[1];
			if(is_function ? !is_name(name) : !is_label(name)) {
				free(line);
				return fail(t, line_number, "invalid %s name '%s'", is_function ? "function" : "label", name);
			}
			if(is_function) {
				int new_index = (int)dq_len(t->raw_funcs);
				if(!add_label_info(t, dup_string(t, name), line_number)) {
					free(line);
					return false;
				}
				RawFunction fn;
				memset(&fn, 0, sizeof fn);
				fn.name = dup_string(t, name);
				fn.line = line_number;
				dq_push_back_handle(t->raw_funcs, fn);
				cur_func = new_index;
			} else {
				if(cur_func < 0) {
					free(line);
					return fail(t, line_number, "LABEL outside a function");
				}
				if(!add_label_info(t, dup_string(t, name), line_number)) {
					free(line);
					return false;
				}
				RawInst inst;
				memset(&inst, 0, sizeof inst);
				inst.op = RAW_LABEL;
				inst.line = line_number;
				inst.label = dup_string(t, name);
				RawFunction *fn = &dq_at(t->raw_funcs, (size_t)cur_func);
				dq_push_back_handle(fn->insts, inst);
			}
			continue;
		}

		if(cur_func < 0) {
			free(line);
			return fail(t, line_number, "instruction outside a function");
		}
		RawFunction *fn = &dq_at(t->raw_funcs, (size_t)cur_func);

		if(strcmp(head, "PARAM") == 0) {
			if(count != 2 || !is_name(tokens[1])) {
				free(line);
				return fail(t, line_number, "expected 'PARAM variable'");
			}
			if(!parse_parameters(t, cur_func, dup_string(t, tokens[1]), line_number)) {
				free(line);
				return false;
			}
			continue;
		}

		RawInst inst;
		memset(&inst, 0, sizeof inst);
		inst.line = line_number;

		if(strcmp(head, "GOTO") == 0) {
			if(count != 2 || !is_label(tokens[1])) {
				free(line);
				return fail(t, line_number, "expected 'GOTO label'");
			}
			inst.op = RAW_GOTO;
			inst.label = dup_string(t, tokens[1]);
		} else if(strcmp(head, "READ") == 0) {
			if(count != 2 || !is_name(tokens[1])) {
				free(line);
				return fail(t, line_number, "expected 'READ variable'");
			}
			inst.op = RAW_READ;
			inst.name = dup_string(t, tokens[1]);
		} else if(strcmp(head, "WRITE") == 0 ||
				  strcmp(head, "ARG") == 0 ||
				  strcmp(head, "RETURN") == 0) {
			if(count != 2) {
				free(line);
				return fail(t, line_number, "expected '%s operand'", head);
			}
			if(!parse_operand(t, tokens[1], line_number, &inst.a)) {
				free(line);
				return false;
			}
			inst.op = strcmp(head, "WRITE") == 0
						  ? RAW_WRITE
						  : (strcmp(head, "ARG") == 0 ? RAW_ARG
													  : RAW_RETURN);
		} else if(strcmp(head, "DEC") == 0) {
			if(count != 3 || !is_name(tokens[1])) {
				free(line);
				return fail(t, line_number, "expected 'DEC name size'");
			}
			int size = 0;
			if(!parse_int_token(tokens[2], &size) || size < 0 ||
			   size % 4 != 0) {
				free(line);
				return fail(t, line_number, "DEC size must be a non-negative multiple of 4");
			}
			inst.op = RAW_DEC;
			inst.name = dup_string(t, tokens[1]);
			inst.dec_size = size;
		} else if(strcmp(head, "IF") == 0) {
			if(count != 6 || strcmp(tokens[4], "GOTO") != 0 ||
			   (strcmp(tokens[2], "==") != 0 &&
				strcmp(tokens[2], "!=") != 0 &&
				strcmp(tokens[2], "<") != 0 &&
				strcmp(tokens[2], "<=") != 0 &&
				strcmp(tokens[2], ">") != 0 &&
				strcmp(tokens[2], ">=") != 0)) {
				free(line);
				return fail(t, line_number, "expected 'IF x relop y GOTO label'");
			}
			inst.op = RAW_IF;
			if(!parse_operand(t, tokens[1], line_number, &inst.a) ||
			   !parse_operand(t, tokens[3], line_number, &inst.b)) {
				free(line);
				return false;
			}
			if(!is_label(tokens[5])) {
				free(line);
				return fail(t, line_number, "invalid label '%s'", tokens[5]);
			}
			inst.cmp = dup_string(t, tokens[2]);
			inst.label = dup_string(t, tokens[5]);
		} else {
			if(count < 3 || strcmp(tokens[1], ":=") != 0) {
				free(line);
				return fail(t, line_number, "malformed instruction");
			}
			const char *lhs = tokens[0];
			if(lhs[0] == '*') {
				if(!is_name(lhs + 1)) {
					free(line);
					return fail(t, line_number, "invalid assignment target '%s'", lhs);
				}
				inst.lhs_deref = true;
				inst.name = dup_string(t, lhs + 1);
			} else {
				if(!is_name(lhs)) {
					free(line);
					return fail(t, line_number, "invalid assignment target '%s'", lhs);
				}
				inst.name = dup_string(t, lhs);
			}
			size_t rhs_count = count - 2;
			if(rhs_count == 2 && strcmp(tokens[2], "CALL") == 0) {
				if(!is_name(tokens[3])) {
					free(line);
					return fail(t, line_number, "invalid callee '%s'", tokens[3]);
				}
				if(inst.lhs_deref) {
					free(line);
					return fail(t, line_number, "CALL result must be a variable");
				}
				inst.op = RAW_CALL;
				inst.callee = dup_string(t, tokens[3]);
			} else if(rhs_count == 1) {
				inst.op = RAW_ASSIGN;
				if(!parse_operand(t, tokens[2], line_number, &inst.a)) {
					free(line);
					return false;
				}
			} else if(rhs_count == 3 &&
					  strlen(tokens[3]) == 1 &&
					  strchr("+-*/", tokens[3][0]) != NULL) {
				inst.op = RAW_ASSIGN;
				inst.has_bin = true;
				inst.bin_op = tokens[3][0];
				if(!parse_operand(t, tokens[2], line_number, &inst.a) ||
				   !parse_operand(t, tokens[4], line_number, &inst.b)) {
					free(line);
					return false;
				}
			} else {
				free(line);
				return fail(t, line_number, "malformed assignment right-hand side");
			}
		}
		dq_push_back_handle(fn->insts, inst);
	}

	free(line);
	if(!t->ok) {
		return false;
	}
	if(dq_empty(t->raw_funcs)) {
		return fail(t, 0, "no FUNCTION in input");
	}
	return true;
}

static bool build_func_infos(Trans *t) {
	dq_foreach(t->raw_funcs, i) {
		FuncInfo *fi = cir_alloc(t->module, sizeof *fi);
		fi->raw = &dq_at(t->raw_funcs, i);
		fi->index = (int)i;
		dq_push_back_handle(t->funcs, fi);
		strmap_put_handle(t->func_by_name, fi->raw->name, fi);
	}
	return true;
}

static bool resolve_call_args(Trans *t) {
	dq_foreach(t->funcs, i) {
		FuncInfo *fi = dq_at(t->funcs, i);
		DEQUE_T(Operand) pending = NULL;
		dq_foreach(fi->raw->insts, j) {
			RawInst *inst = &dq_at(fi->raw->insts, j);
			if(inst->op == RAW_ARG) {
				dq_push_back_handle(pending, inst->a);
				continue;
			}
			if(inst->op != RAW_CALL) {
				continue;
			}
			FuncInfo *callee = strmap_get(t->func_by_name, inst->callee);
			if(callee == NULL) {
				dq_free_handle(pending);
				return fail(t, inst->line, "undefined function '%s'", inst->callee);
			}
			if(callee->index > fi->index) {
				dq_free_handle(pending);
				return fail(t, inst->line, "function '%s' is called before its definition", inst->callee);
			}
			size_t wanted = dq_len(callee->raw->params);
			if(dq_len(pending) < wanted) {
				dq_free_handle(pending);
				return fail(t, inst->line, "not enough ARG instructions for call to '%s'", inst->callee);
			}
			for(size_t k = 0; k < wanted; ++k) {
				Operand arg = dq_at(pending, dq_len(pending) - 1 - k);
				dq_push_back_handle(inst->args, arg);
			}
			for(size_t k = 0; k < wanted; ++k) {
				(void)dq_pop_back(pending);
			}
		}
		if(!dq_empty(pending)) {
			dq_free_handle(pending);
			return fail(t, fi->raw->line, "ARG without a matching CALL");
		}
		dq_free_handle(pending);
	}
	return true;
}

static NameUse *note_name(Trans *t, const char *name, int func_index, int line) {
	if(name == NULL) {
		return NULL;
	}
	strmap_put_handle(t->used_names, name, (void *)1);
	NameUse *use = strmap_get(t->uses, name);
	if(use == NULL) {
		use = cir_alloc(t->module, sizeof *use);
		use->name = name;
		use->first_func = func_index;
		use->line = line;
		use->param_func = -1;
		use->dec_line = line;
		use->param_line = line;
		strmap_put_handle(t->uses, name, use);
		return use;
	}
	if(func_index >= 0 && use->first_func != func_index) {
		use->shared = true;
	}
	return use;
}

static void note_operand_use(Trans *t, const Operand *op, int func_index,
							 int line) {
	if(op->kind != OP_CONST) {
		note_name(t, op->name, func_index, line);
	}
}

static bool scan_uses(Trans *t) {
	dq_foreach(t->funcs, i) {
		FuncInfo *fi = dq_at(t->funcs, i);
		int func_index = fi->index;
		dq_foreach(fi->raw->params, p) {
			const char *name = dq_at(fi->raw->params, p);
			NameUse *use = note_name(t, name, func_index, fi->raw->line);
			if(use->has_param && use->param_func != func_index) {
				return fail(t, fi->raw->line, "parameter '%s' is reused in another function", name);
			}
			use->has_param = true;
			use->param_func = func_index;
			use->param_line = fi->raw->line;
		}
		dq_foreach(fi->raw->insts, j) {
			RawInst *inst = &dq_at(fi->raw->insts, j);
			switch(inst->op) {
			case RAW_DEC: {
				NameUse *use = note_name(t, inst->name, func_index, inst->line);
				if(use->has_dec && use->dec_size != (unsigned)inst->dec_size) {
					return fail(t, inst->line, "conflicting DEC size for '%s'", inst->name);
				}
				if(!use->has_dec) {
					use->has_dec = true;
					use->dec_size = (unsigned)inst->dec_size;
					use->dec_line = inst->line;
				}
				break;
			}
			case RAW_READ:
				note_name(t, inst->name, func_index, inst->line);
				break;
			case RAW_WRITE:
			case RAW_RETURN:
			case RAW_ARG:
				note_operand_use(t, &inst->a, func_index, inst->line);
				break;
			case RAW_IF:
				note_operand_use(t, &inst->a, func_index, inst->line);
				note_operand_use(t, &inst->b, func_index, inst->line);
				break;
			case RAW_ASSIGN:
				note_name(t, inst->name, func_index, inst->line);
				note_operand_use(t, &inst->a, func_index, inst->line);
				if(inst->has_bin) {
					note_operand_use(t, &inst->b, func_index, inst->line);
				}
				break;
			case RAW_CALL:
				note_name(t, inst->name, func_index, inst->line);
				dq_foreach(inst->args, k) {
					note_operand_use(t, &dq_at(inst->args, k), func_index, inst->line);
				}
				break;
			case RAW_LABEL:
			case RAW_GOTO:
				break;
			}
		}
	}
	return true;
}

static Sym *create_sym(Trans *t, const char *name, bool is_global,
					   int func_index) {
	Sym *sym = cir_alloc(t->module, sizeof *sym);
	sym->name = name;
	sym->is_global = is_global;
	sym->func_index = func_index;
	sym->kind = SYM_UNKNOWN;
	return sym;
}

static bool setup_globals(Trans *t) {
	strmap_foreach(t->uses, entry) {
		NameUse *use = entry->value;
		if(!use->shared) {
			continue;
		}
		if(use->has_param) {
			return fail(t, use->param_line, "parameter '%s' is also used outside its function", use->name);
		}
		if(use->has_dec && use->dec_size == 0) {
			return fail(t, use->dec_line, "zero-size global '%s'", use->name);
		}
		Sym *sym = create_sym(t, use->name, true, -1);
		if(use->has_dec) {
			sym->kind = SYM_AGG;
			sym->is_agg = true;
			sym->dec_size = use->dec_size;
		} else {
			sym->kind = SYM_INT;
		}
		strmap_put_handle(t->globals, sym->name, sym);
	}
	return true;
}

static Sym *find_sym(Trans *t, FuncInfo *fi, const char *name) {
	Sym *sym = strmap_get(t->globals, name);
	if(sym != NULL) {
		return sym;
	}
	return fi != NULL ? strmap_get(fi->syms, name) : NULL;
}

static Sym *get_or_create_sym(Trans *t, FuncInfo *fi, const char *name) {
	Sym *sym = find_sym(t, fi, name);
	if(sym != NULL) {
		return sym;
	}
	sym = create_sym(t, name, false, fi->index);
	strmap_put_handle(fi->syms, name, sym);
	return sym;
}

static bool setup_locals(Trans *t) {
	dq_foreach(t->funcs, i) {
		FuncInfo *fi = dq_at(t->funcs, i);
		dq_foreach(fi->raw->params, p) {
			const char *name = dq_at(fi->raw->params, p);
			Sym *sym = get_or_create_sym(t, fi, name);
			if(sym->is_global) {
				return fail(t, fi->raw->line, "parameter '%s' collides with a global", name);
			}
			if(sym->is_param || sym->is_agg) {
				return fail(t, fi->raw->line, "conflicting declaration for '%s'", name);
			}
			sym->is_param = true;
			dq_push_back_handle(fi->params, sym);
		}
		dq_foreach(fi->raw->insts, j) {
			RawInst *inst = &dq_at(fi->raw->insts, j);
			switch(inst->op) {
			case RAW_DEC: {
				Sym *sym = get_or_create_sym(t, fi, inst->name);
				if(sym->is_global) {
					break;
				}
				if(sym->is_param) {
					return fail(t, inst->line, "parameter '%s' cannot also be DEC", inst->name);
				}
				if(sym->is_agg && sym->dec_size != (unsigned)inst->dec_size) {
					return fail(t, inst->line, "conflicting DEC size for '%s'", inst->name);
				}
				sym->is_agg = true;
				sym->kind = SYM_AGG;
				sym->dec_size = (unsigned)inst->dec_size;
				break;
			}
			case RAW_READ:
				get_or_create_sym(t, fi, inst->name);
				break;
			case RAW_WRITE:
			case RAW_RETURN:
			case RAW_ARG:
				if(inst->a.kind != OP_CONST) {
					get_or_create_sym(t, fi, inst->a.name);
				}
				break;
			case RAW_IF:
				if(inst->a.kind != OP_CONST) {
					get_or_create_sym(t, fi, inst->a.name);
				}
				if(inst->b.kind != OP_CONST) {
					get_or_create_sym(t, fi, inst->b.name);
				}
				break;
			case RAW_ASSIGN:
				get_or_create_sym(t, fi, inst->name);
				if(inst->a.kind != OP_CONST) {
					get_or_create_sym(t, fi, inst->a.name);
				}
				if(inst->has_bin && inst->b.kind != OP_CONST) {
					get_or_create_sym(t, fi, inst->b.name);
				}
				break;
			case RAW_CALL:
				get_or_create_sym(t, fi, inst->name);
				dq_foreach(inst->args, k) {
					Operand *arg = &dq_at(inst->args, k);
					if(arg->kind != OP_CONST) {
						get_or_create_sym(t, fi, arg->name);
					}
				}
				break;
			case RAW_LABEL:
			case RAW_GOTO:
				break;
			}
		}
	}
	return true;
}

typedef struct ValKind {
	bool known;
	SymKind kind;
	Sym *sym;
} ValKind;

static const char *kind_text(SymKind kind) {
	switch(kind) {
	case SYM_UNKNOWN:
		return "unknown";
	case SYM_INT:
		return "integer";
	case SYM_PTR:
		return "pointer";
	case SYM_AGG:
		return "aggregate";
	}
	return "unknown";
}

static bool require_sym_kind(Trans *t, Sym *sym, SymKind kind, int line,
							 bool *changed) {
	if(sym == NULL) {
		return fail(t, line, "missing symbol");
	}
	if(sym->kind == SYM_UNKNOWN) {
		sym->kind = kind;
		*changed = true;
		return true;
	}
	if(sym->kind == kind) {
		return true;
	}
	return fail(t, line, "'%s' has conflicting types (%s vs %s)", sym->name, kind_text(sym->kind), kind_text(kind));
}

static ValKind operand_kind(Trans *t, FuncInfo *fi, const Operand *op,
							int line, bool *changed) {
	ValKind result = {0};
	switch(op->kind) {
	case OP_CONST:
		result.known = true;
		result.kind = SYM_INT;
		return result;
	case OP_ADDR: {
		Sym *sym = find_sym(t, fi, op->name);
		if(sym == NULL) {
			fail(t, line, "undefined variable '%s'", op->name);
			return result;
		}
		result.known = true;
		result.kind = SYM_PTR;
		result.sym = sym;
		return result;
	}
	case OP_DEREF: {
		Sym *sym = find_sym(t, fi, op->name);
		if(sym == NULL) {
			fail(t, line, "undefined variable '%s'", op->name);
			return result;
		}
		if(!require_sym_kind(t, sym, SYM_PTR, line, changed)) {
			return result;
		}
		if(sym->is_agg) {
			fail(t, line, "dereference of aggregate '%s'", sym->name);
			return result;
		}
		result.known = true;
		result.kind = SYM_INT;
		return result;
	}
	case OP_NAME: {
		Sym *sym = find_sym(t, fi, op->name);
		if(sym == NULL) {
			fail(t, line, "undefined variable '%s'", op->name);
			return result;
		}
		if(sym->kind == SYM_UNKNOWN) {
			result.known = false;
			result.sym = sym;
			return result;
		}
		result.sym = sym;
		result.known = true;
		result.kind = sym->kind == SYM_AGG ? SYM_INT : sym->kind;
		return result;
	}
	}
	return result;
}

static bool require_int_operand(Trans *t, FuncInfo *fi, const Operand *op,
								int line, bool *changed) {
	ValKind value = operand_kind(t, fi, op, line, changed);
	if(!t->ok) {
		return false;
	}
	if(value.known) {
		if(value.kind != SYM_INT) {
			return fail(t, line, "expected an integer operand");
		}
		return true;
	}
	if(value.sym == NULL) {
		return fail(t, line, "expected an integer operand");
	}
	return require_sym_kind(t, value.sym, SYM_INT, line, changed);
}

static bool set_value_target(Trans *t, Sym *target, SymKind kind, int line,
							 bool *changed) {
	if(target->is_agg) {
		if(kind == SYM_INT) {
			return true;
		}
		return fail(t, line, "cannot store a %s in aggregate '%s'", kind_text(kind), target->name);
	}
	if(target->kind == SYM_UNKNOWN) {
		target->kind = kind;
		*changed = true;
		return true;
	}
	if(target->kind == kind) {
		return true;
	}
	return fail(t, line, "conflicting types for '%s'", target->name);
}

static bool infer_plus(Trans *t, FuncInfo *fi, Sym *target, RawInst *inst,
					   bool *changed) {
	ValKind left = operand_kind(t, fi, &inst->a, inst->line, changed);
	if(!t->ok) {
		return false;
	}
	ValKind right = operand_kind(t, fi, &inst->b, inst->line, changed);
	if(!t->ok) {
		return false;
	}
	bool left_ptr = left.known && left.kind == SYM_PTR;
	bool right_ptr = right.known && right.kind == SYM_PTR;
	if(left_ptr && right_ptr) {
		return fail(t, inst->line, "cannot add two pointers");
	}
	if(left_ptr) {
		if(!require_int_operand(t, fi, &inst->b, inst->line, changed)) {
			return false;
		}
		return set_value_target(t, target, SYM_PTR, inst->line, changed);
	}
	if(right_ptr) {
		if(!require_int_operand(t, fi, &inst->a, inst->line, changed)) {
			return false;
		}
		return set_value_target(t, target, SYM_PTR, inst->line, changed);
	}
	bool left_int = left.known && left.kind == SYM_INT;
	bool right_int = right.known && right.kind == SYM_INT;
	if(left_int && right_int) {
		return set_value_target(t, target, SYM_INT, inst->line, changed);
	}
	if(target->kind == SYM_PTR) {
		if(left_int && !right.known && right.sym != NULL) {
			return require_sym_kind(t, right.sym, SYM_PTR, inst->line, changed);
		}
		if(right_int && !left.known && left.sym != NULL) {
			return require_sym_kind(t, left.sym, SYM_PTR, inst->line, changed);
		}
		if(left.known && right.known) {
			return fail(t, inst->line, "pointer result without a pointer operand");
		}
	}
	return true;
}

static bool infer_assignment(Trans *t, FuncInfo *fi, RawInst *inst,
							 bool *changed) {
	Sym *target = find_sym(t, fi, inst->name);
	if(target == NULL) {
		return fail(t, inst->line, "undefined variable '%s'", inst->name);
	}
	if(inst->lhs_deref) {
		if(!require_sym_kind(t, target, SYM_PTR, inst->line, changed)) {
			return false;
		}
		if(target->is_agg) {
			return fail(t, inst->line, "dereference of aggregate '%s'", target->name);
		}
		if(inst->has_bin) {
			if(!require_int_operand(t, fi, &inst->a, inst->line, changed) ||
			   !require_int_operand(t, fi, &inst->b, inst->line, changed)) {
				return false;
			}
			return true;
		}
		return require_int_operand(t, fi, &inst->a, inst->line, changed);
	}
	if(inst->has_bin) {
		if(inst->bin_op == '+') {
			return infer_plus(t, fi, target, inst, changed);
		}
		if(!require_int_operand(t, fi, &inst->a, inst->line, changed) ||
		   !require_int_operand(t, fi, &inst->b, inst->line, changed)) {
			return false;
		}
		return set_value_target(t, target, SYM_INT, inst->line, changed);
	}
	if(target->is_agg) {
		return require_int_operand(t, fi, &inst->a, inst->line, changed);
	}
	ValKind rhs = operand_kind(t, fi, &inst->a, inst->line, changed);
	if(!t->ok) {
		return false;
	}
	if(rhs.known) {
		if(rhs.kind == SYM_AGG) {
			return fail(t, inst->line, "unexpected aggregate operand");
		}
		return set_value_target(t, target, rhs.kind, inst->line, changed);
	}
	if(target->kind == SYM_INT || target->kind == SYM_PTR) {
		if(rhs.sym == NULL) {
			return fail(t, inst->line, "missing source symbol");
		}
		return require_sym_kind(t, rhs.sym, target->kind, inst->line, changed);
	}
	return true;
}

static bool infer_call(Trans *t, FuncInfo *fi, RawInst *inst,
					   bool *changed) {
	Sym *target = find_sym(t, fi, inst->name);
	if(target == NULL) {
		return fail(t, inst->line, "undefined variable '%s'", inst->name);
	}
	if(!set_value_target(t, target, SYM_INT, inst->line, changed)) {
		return false;
	}
	FuncInfo *callee = strmap_get(t->func_by_name, inst->callee);
	if(callee == NULL) {
		return fail(t, inst->line, "undefined function '%s'", inst->callee);
	}
	if(dq_len(inst->args) != dq_len(callee->params)) {
		return fail(t, inst->line, "call arity mismatch for '%s'", inst->callee);
	}
	dq_foreach(inst->args, k) {
		Operand *arg = &dq_at(inst->args, k);
		Sym *param = dq_at(callee->params, k);
		ValKind value = operand_kind(t, fi, arg, inst->line, changed);
		if(!t->ok) {
			return false;
		}
		if(param->kind == SYM_UNKNOWN) {
			if(value.known) {
				if(value.kind == SYM_AGG) {
					return fail(t, inst->line, "unexpected aggregate call argument");
				}
				if(!require_sym_kind(t, param, value.kind, inst->line, changed)) {
					return false;
				}
			}
			continue;
		}
		if(value.known) {
			if(value.kind != param->kind) {
				return fail(t, inst->line, "argument type mismatch for call to '%s'", inst->callee);
			}
		} else if(value.sym != NULL) {
			if(!require_sym_kind(t, value.sym, param->kind, inst->line, changed)) {
				return false;
			}
		}
	}
	return true;
}

static bool infer_types(Trans *t) {
	bool defaults_done = false;
	for(;;) {
		bool changed = false;
		dq_foreach(t->funcs, i) {
			FuncInfo *fi = dq_at(t->funcs, i);
			dq_foreach(fi->raw->insts, j) {
				RawInst *inst = &dq_at(fi->raw->insts, j);
				switch(inst->op) {
				case RAW_READ: {
					Sym *sym = find_sym(t, fi, inst->name);
					if(sym == NULL) {
						return fail(t, inst->line, "undefined variable '%s'", inst->name);
					}
					if(sym->kind == SYM_PTR) {
						return fail(t, inst->line, "READ target '%s' is a pointer", sym->name);
					}
					if(!sym->is_agg && sym->kind == SYM_UNKNOWN) {
						sym->kind = SYM_INT;
						changed = true;
					}
					break;
				}
				case RAW_WRITE:
				case RAW_RETURN:
					if(!require_int_operand(t, fi, &inst->a, inst->line, &changed)) {
						return false;
					}
					break;
				case RAW_IF:
					if(!require_int_operand(t, fi, &inst->a, inst->line, &changed) ||
					   !require_int_operand(t, fi, &inst->b, inst->line, &changed)) {
						return false;
					}
					break;
				case RAW_ASSIGN:
					if(!infer_assignment(t, fi, inst, &changed)) {
						return false;
					}
					break;
				case RAW_CALL:
					if(!infer_call(t, fi, inst, &changed)) {
						return false;
					}
					break;
				case RAW_LABEL:
				case RAW_GOTO:
				case RAW_DEC:
				case RAW_ARG:
					break;
				}
				if(!t->ok) {
					return false;
				}
			}
		}
		if(changed) {
			continue;
		}
		if(!defaults_done) {
			defaults_done = true;
			bool set_any = false;
			dq_foreach(t->funcs, i) {
				FuncInfo *fi = dq_at(t->funcs, i);
				strmap_foreach(fi->syms, entry) {
					Sym *sym = entry->value;
					if(sym->kind == SYM_UNKNOWN) {
						sym->kind = SYM_INT;
						set_any = true;
					}
				}
			}
			if(set_any) {
				continue;
			}
		}
		break;
	}
	return true;
}

static unsigned compute_param_words(Trans *t) {
	unsigned long long bytes = 0;
	dq_foreach(t->funcs, i) {
		FuncInfo *fi = dq_at(t->funcs, i);
		dq_foreach(fi->raw->insts, j) {
			RawInst *inst = &dq_at(fi->raw->insts, j);
			if(inst->op == RAW_DEC && inst->dec_size > 0) {
				bytes += (unsigned long long)inst->dec_size;
			}
			if(inst->op == RAW_ASSIGN && inst->has_bin &&
			   inst->bin_op == '+') {
				if(inst->a.kind == OP_CONST && inst->a.value > 0) {
					bytes += (unsigned long long)inst->a.value;
				}
				if(inst->b.kind == OP_CONST && inst->b.value > 0) {
					bytes += (unsigned long long)inst->b.value;
				}
			}
		}
	}
	const unsigned long long max_bytes = 64ULL * 1024 * 1024;
	if(bytes > max_bytes) {
		bytes = max_bytes;
	}
	unsigned words = (unsigned)((bytes + 3) / 4);
	if(words == 0) {
		words = 1;
	}
	return words;
}

static const char *new_temp_name(Trans *t) {
	for(;;) {
		const char *name = cir_format(t->module, "cir_t%u", ++t->next_temp);
		if(!strmap_has(t->used_names, name) &&
		   !strmap_has(t->labels_global, name)) {
			strmap_put_handle(t->used_names, name, (void *)1);
			return name;
		}
	}
}

static const char *new_block_name(Trans *t) {
	for(;;) {
		const char *name = cir_format(t->module, ".cir%u", ++t->next_block);
		if(!strmap_has(t->labels_global, name)) {
			return name;
		}
	}
}

static CirValue *new_temp(Trans *t, Type *type) {
	return cir_value_new(t->module, CIR_VAL_TEMP, new_temp_name(t), type, NULL);
}

static CirValue *new_addr(Trans *t, Type *pointee) {
	return cir_value_new(t->module, CIR_VAL_ADDR, new_temp_name(t), type_ptr(t->module->types), pointee);
}

static CirValue *new_const_int(Trans *t, int value) {
	CirValue *constant = cir_value_new(
		t->module, CIR_VAL_CONST, cir_format(t->module, "#%d", value), type_int(t->module->types), NULL);
	constant->bits = (unsigned)value;
	return constant;
}

static void append_inst(Trans *t, CirBlock *block, CirInst *inst) {
	(void)t;
	dq_push_back_handle(block->insts, inst);
}

static bool block_terminated(const CirBlock *block) {
	if(dq_empty(block->insts)) {
		return false;
	}
	CirOp op = dq_back(block->insts)->op;
	return op == CIR_BR || op == CIR_CONDBR || op == CIR_RET;
}

static bool prune_unreachable_blocks(CirModule *module,
									 CirFunction *function,
									 const CirBlock *required) {
	bool *reachable = calloc((size_t)module->next_block + 1, sizeof *reachable);
	if(reachable == NULL) {
		abort();
	}
	DEQUE_T(CirBlock *) work = NULL;
	if(function->entry != NULL) {
		reachable[function->entry->id] = true;
		dq_push_back_handle(work, function->entry);
	}
	while(!dq_empty(work)) {
		CirBlock *block = dq_pop_back(work);
		if(dq_empty(block->insts)) {
			continue;
		}
		CirInst *term = dq_back(block->insts);
		CirBlock *successors[2] = {NULL, NULL};
		if(term->op == CIR_BR) {
			successors[0] = term->true_block;
		} else if(term->op == CIR_CONDBR) {
			successors[0] = term->true_block;
			successors[1] = term->false_block;
		}
		for(size_t i = 0; i < 2; ++i) {
			CirBlock *successor = successors[i];
			if(successor == NULL || successor->id > module->next_block ||
			   reachable[successor->id]) {
				continue;
			}
			reachable[successor->id] = true;
			dq_push_back_handle(work, successor);
		}
	}
	bool required_reachable =
		required != NULL && required->id <= module->next_block &&
		reachable[required->id];
	if(!required_reachable) {
		DEQUE_T(CirBlock *) kept = NULL;
		dq_foreach(function->blocks, i) {
			CirBlock *block = dq_at(function->blocks, i);
			if(reachable[block->id]) {
				dq_push_back_handle(kept, block);
				continue;
			}
			dq_foreach(block->insts, j) {
				CirInst *inst = dq_at(block->insts, j);
				if(inst->op == CIR_CALL) {
					dq_free_handle(inst->args);
				} else if(inst->op == CIR_PHI) {
					dq_free_handle(inst->phi.values);
					dq_free_handle(inst->phi.blocks);
				}
			}
			dq_free_handle(block->insts);
		}
		dq_free_handle(function->blocks);
		function->blocks = kept;
	}
	dq_free_handle(work);
	free(reachable);
	return required_reachable;
}

static CirBlock *make_entry_block(Trans *t, FuncInfo *fi) {
	for(;;) {
		const char *name = cir_format(t->module, ".entry%u", ++t->next_block);
		if(!strmap_has(t->labels_global, name)) {
			return cir_block_new(t->module, fi->cir, name);
		}
	}
}

static CirInst *emit_br(Trans *t, CirBlock *block, CirBlock *target) {
	CirInst *inst = cir_inst_new(t->module, CIR_BR);
	inst->true_block = target;
	append_inst(t, block, inst);
	return inst;
}

static CirInst *emit_condbr(Trans *t, CirBlock *block, CirCmp cmp,
							CirValue *a, CirValue *b, CirBlock *if_true,
							CirBlock *if_false) {
	CirInst *inst = cir_inst_new(t->module, CIR_CONDBR);
	inst->cmp = cmp;
	inst->a = a;
	inst->b = b;
	inst->true_block = if_true;
	inst->false_block = if_false;
	append_inst(t, block, inst);
	return inst;
}

static bool parse_cmp(const char *text, CirCmp *out) {
	if(strcmp(text, "==") == 0) {
		*out = CIR_EQ;
	} else if(strcmp(text, "!=") == 0) {
		*out = CIR_NE;
	} else if(strcmp(text, "<") == 0) {
		*out = CIR_LT;
	} else if(strcmp(text, "<=") == 0) {
		*out = CIR_LE;
	} else if(strcmp(text, ">") == 0) {
		*out = CIR_GT;
	} else if(strcmp(text, ">=") == 0) {
		*out = CIR_GE;
	} else {
		return false;
	}
	return true;
}

static bool parse_bin(char text, CirBinOp *out) {
	switch(text) {
	case '+':
		*out = CIR_ADD;
		return true;
	case '-':
		*out = CIR_SUB;
		return true;
	case '*':
		*out = CIR_MUL;
		return true;
	case '/':
		*out = CIR_DIV;
		return true;
	default:
		return false;
	}
}

static CirValue *emit_load_scalar(Trans *t, CirBlock *cur, CirValue *address,
								  int line) {
	if(address == NULL || address->pointee != type_int(t->module->types)) {
		fail(t, line, "load through a non-integer address");
		return NULL;
	}
	CirValue *result = new_temp(t, type_int(t->module->types));
	CirInst *inst = cir_inst_new(t->module, CIR_LOAD);
	inst->result = result;
	inst->a = address;
	inst->type = type_int(t->module->types);
	append_inst(t, cur, inst);
	return result;
}

static void emit_store(Trans *t, CirBlock *cur, CirValue *address,
					   CirValue *value, int line) {
	if(address == NULL || value == NULL ||
	   address->pointee != type_int(t->module->types) ||
	   value->type != type_int(t->module->types)) {
		fail(t, line, "store through a non-integer address");
		return;
	}
	CirInst *inst = cir_inst_new(t->module, CIR_STORE);
	inst->a = address;
	inst->b = value;
	inst->type = type_int(t->module->types);
	append_inst(t, cur, inst);
}

static PtrExpr *new_ptr_expr(Trans *t, CirValue *base, CirValue *index,
							 int offset) {
	PtrExpr *expr = cir_alloc(t->module, sizeof *expr);
	expr->base = base;
	expr->index = index;
	expr->offset = offset;
	return expr;
}

static CirValue *materialize_addr(Trans *t, CirBlock *cur, PtrExpr *expr,
								  int line) {
	if(expr == NULL || expr->base == NULL) {
		fail(t, line, "missing pointer value");
		return NULL;
	}
	Type *pointee = expr->base->pointee;
	if(pointee == NULL) {
		fail(t, line, "pointer has no pointee type");
		return NULL;
	}
	if(pointee->kind == TY_INT) {
		if(expr->index != NULL || expr->offset != 0) {
			fail(t, line, "offset into scalar object");
			return NULL;
		}
		return expr->base;
	}
	if(pointee->kind != TY_ARRAY ||
	   pointee->elem != type_int(t->module->types)) {
		fail(t, line, "unsupported pointer target type");
		return NULL;
	}
	CirValue *result = new_addr(t, type_int(t->module->types));
	CirInst *inst = cir_inst_new(t->module, CIR_GEP);
	inst->result = result;
	inst->a = expr->base;
	inst->type = type_int(t->module->types);
	if(expr->index == NULL) {
		if(expr->offset >= 0) {
			inst->b = NULL;
			inst->offset = expr->offset;
		} else {
			if(expr->offset % 4 != 0) {
				fail(t, line, "unaligned negative pointer offset");
				return NULL;
			}
			inst->b = new_const_int(t, expr->offset / 4);
			inst->offset = 0;
		}
	} else {
		CirValue *index = expr->index;
		if(expr->offset != 0) {
			if(expr->offset % 4 != 0) {
				fail(t, line, "unaligned pointer offset with index");
				return NULL;
			}
			CirValue *sum = new_temp(t, type_int(t->module->types));
			CirInst *add = cir_inst_new(t->module, CIR_BIN);
			add->result = sum;
			add->a = index;
			add->b = new_const_int(t, expr->offset / 4);
			add->bin = CIR_ADD;
			add->type = type_int(t->module->types);
			append_inst(t, cur, add);
			index = sum;
		}
		inst->b = index;
		inst->offset = 0;
	}
	append_inst(t, cur, inst);
	return result;
}

static bool operand_is_pointer(Trans *t, FuncInfo *fi, const Operand *op) {
	if(op->kind != OP_NAME) {
		return false;
	}
	Sym *sym = find_sym(t, fi, op->name);
	return sym != NULL && sym->kind == SYM_PTR;
}

static PtrExpr *ptr_from_operand(Trans *t, FuncInfo *fi, CirBlock *cur,
								 const Operand *op, int line) {
	if(op->kind == OP_ADDR) {
		Sym *sym = find_sym(t, fi, op->name);
		if(sym == NULL) {
			fail(t, line, "undefined variable '%s'", op->name);
			return NULL;
		}
		if(sym->kind == SYM_PTR) {
			fail(t, line, "address of pointer variable '%s' is unsupported", op->name);
			return NULL;
		}
		if(sym->storage == NULL) {
			fail(t, line, "variable '%s' has no storage", op->name);
			return NULL;
		}
		return new_ptr_expr(t, sym->storage, NULL, 0);
	}
	if(op->kind == OP_NAME) {
		Sym *sym = find_sym(t, fi, op->name);
		if(sym == NULL) {
			fail(t, line, "undefined variable '%s'", op->name);
			return NULL;
		}
		if(sym->kind != SYM_PTR || sym->ptr == NULL) {
			fail(t, line, "'%s' is not a defined pointer value", op->name);
			return NULL;
		}
		return new_ptr_expr(t, sym->ptr->base, sym->ptr->index, sym->ptr->offset);
	}
	(void)cur;
	fail(t, line, "expected a pointer operand");
	return NULL;
}

static CirValue *emit_scalar(Trans *t, FuncInfo *fi, CirBlock *cur,
							 const Operand *op, int line) {
	switch(op->kind) {
	case OP_CONST:
		return new_const_int(t, op->value);
	case OP_DEREF: {
		Sym *sym = find_sym(t, fi, op->name);
		if(sym == NULL || sym->kind != SYM_PTR || sym->ptr == NULL) {
			fail(t, line, "undefined pointer '%s'", op->name);
			return NULL;
		}
		CirValue *address = materialize_addr(t, cur, sym->ptr, line);
		if(address == NULL) {
			return NULL;
		}
		return emit_load_scalar(t, cur, address, line);
	}
	case OP_NAME: {
		Sym *sym = find_sym(t, fi, op->name);
		if(sym == NULL) {
			fail(t, line, "undefined variable '%s'", op->name);
			return NULL;
		}
		if(sym->kind == SYM_PTR) {
			fail(t, line, "pointer '%s' used as an integer", op->name);
			return NULL;
		}
		if(sym->storage == NULL) {
			fail(t, line, "variable '%s' has no storage", op->name);
			return NULL;
		}
		if(sym->kind == SYM_AGG) {
			PtrExpr *base = new_ptr_expr(t, sym->storage, NULL, 0);
			CirValue *address = materialize_addr(t, cur, base, line);
			if(address == NULL) {
				return NULL;
			}
			return emit_load_scalar(t, cur, address, line);
		}
		return emit_load_scalar(t, cur, sym->storage, line);
	}
	case OP_ADDR:
		fail(t, line, "address operand used as an integer");
		return NULL;
	}
	return NULL;
}

static void emit_scalar_target(Trans *t, FuncInfo *fi, CirBlock *cur,
							   const char *name, bool deref, CirValue *value,
							   int line) {
	if(deref) {
		Sym *sym = find_sym(t, fi, name);
		if(sym == NULL || sym->kind != SYM_PTR || sym->ptr == NULL) {
			fail(t, line, "undefined pointer '%s'", name);
			return;
		}
		CirValue *address = materialize_addr(t, cur, sym->ptr, line);
		if(address != NULL) {
			emit_store(t, cur, address, value, line);
		}
		return;
	}
	Sym *sym = find_sym(t, fi, name);
	if(sym == NULL) {
		fail(t, line, "undefined variable '%s'", name);
		return;
	}
	if(sym->kind == SYM_PTR) {
		fail(t, line, "pointer '%s' assigned from an integer", name);
		return;
	}
	if(sym->storage == NULL) {
		fail(t, line, "variable '%s' has no storage", name);
		return;
	}
	if(sym->kind == SYM_AGG) {
		PtrExpr *base = new_ptr_expr(t, sym->storage, NULL, 0);
		CirValue *address = materialize_addr(t, cur, base, line);
		if(address != NULL) {
			emit_store(t, cur, address, value, line);
		}
		return;
	}
	emit_store(t, cur, sym->storage, value, line);
}

static PtrExpr *eval_pointer_rhs(Trans *t, FuncInfo *fi, CirBlock *cur,
								 RawInst *inst) {
	if(inst->has_bin) {
		if(inst->bin_op != '+') {
			fail(t, inst->line, "unsupported pointer arithmetic");
			return NULL;
		}
		bool left_ptr = operand_is_pointer(t, fi, &inst->a) ||
						(inst->a.kind == OP_ADDR);
		bool right_ptr = operand_is_pointer(t, fi, &inst->b) ||
						 (inst->b.kind == OP_ADDR);
		if(left_ptr == right_ptr) {
			fail(t, inst->line, "malformed pointer addition");
			return NULL;
		}
		const Operand *base_op = left_ptr ? &inst->a : &inst->b;
		const Operand *offset_op = left_ptr ? &inst->b : &inst->a;
		PtrExpr *base = ptr_from_operand(t, fi, cur, base_op, inst->line);
		if(base == NULL) {
			return NULL;
		}
		if(offset_op->kind == OP_CONST) {
			long long offset = (long long)base->offset + offset_op->value;
			if(offset < INT_MIN || offset > INT_MAX) {
				fail(t, inst->line, "pointer offset overflow");
				return NULL;
			}
			base->offset = (int)offset;
			return base;
		}
		CirValue *offset_value = emit_scalar(t, fi, cur, offset_op, inst->line);
		if(offset_value == NULL) {
			return NULL;
		}
		CirValue *index = new_temp(t, type_int(t->module->types));
		CirInst *div = cir_inst_new(t->module, CIR_BIN);
		div->result = index;
		div->a = offset_value;
		div->b = new_const_int(t, 4);
		div->bin = CIR_DIV;
		div->type = type_int(t->module->types);
		append_inst(t, cur, div);
		if(base->index != NULL) {
			CirValue *sum = new_temp(t, type_int(t->module->types));
			CirInst *add = cir_inst_new(t->module, CIR_BIN);
			add->result = sum;
			add->a = base->index;
			add->b = index;
			add->bin = CIR_ADD;
			add->type = type_int(t->module->types);
			append_inst(t, cur, add);
			base->index = sum;
		} else {
			base->index = index;
		}
		return base;
	}
	if(inst->a.kind == OP_CONST || inst->a.kind == OP_DEREF) {
		fail(t, inst->line, "expected a pointer source");
		return NULL;
	}
	return ptr_from_operand(t, fi, cur, &inst->a, inst->line);
}

static void assign_pointer(Trans *t, FuncInfo *fi, RawInst *inst,
						   PtrExpr *expr) {
	if(expr == NULL) {
		return;
	}
	Sym *target = find_sym(t, fi, inst->name);
	if(target == NULL) {
		fail(t, inst->line, "undefined variable '%s'", inst->name);
		return;
	}
	if(target->kind != SYM_PTR) {
		fail(t, inst->line, "pointer assignment to non-pointer '%s'", target->name);
		return;
	}
	if(target->is_param) {
		fail(t, inst->line, "cannot assign to aggregate parameter '%s'", target->name);
		return;
	}
	if(target->ptr != NULL) {
		fail(t, inst->line, "pointer value '%s' is assigned more than once", target->name);
		return;
	}
	target->ptr = expr;
}

static void translate_assignment(Trans *t, FuncInfo *fi, CirBlock *cur,
								 RawInst *inst) {
	if(inst->lhs_deref) {
		Sym *target = find_sym(t, fi, inst->name);
		if(target == NULL) {
			fail(t, inst->line, "undefined variable '%s'", inst->name);
			return;
		}
		if(inst->has_bin) {
			CirValue *left = emit_scalar(t, fi, cur, &inst->a, inst->line);
			CirValue *right =
				left != NULL ? emit_scalar(t, fi, cur, &inst->b, inst->line)
							 : NULL;
			if(left == NULL || right == NULL) {
				return;
			}
			CirBinOp bin;
			if(!parse_bin(inst->bin_op, &bin)) {
				fail(t, inst->line, "unknown binary operator");
				return;
			}
			CirValue *result = new_temp(t, type_int(t->module->types));
			CirInst *op = cir_inst_new(t->module, CIR_BIN);
			op->result = result;
			op->a = left;
			op->b = right;
			op->bin = bin;
			op->type = type_int(t->module->types);
			append_inst(t, cur, op);
			emit_scalar_target(t, fi, cur, target->name, true, result, inst->line);
			return;
		}
		CirValue *value = emit_scalar(t, fi, cur, &inst->a, inst->line);
		if(value == NULL) {
			return;
		}
		emit_scalar_target(t, fi, cur, target->name, true, value, inst->line);
		return;
	}

	Sym *target = find_sym(t, fi, inst->name);
	if(target == NULL) {
		fail(t, inst->line, "undefined variable '%s'", inst->name);
		return;
	}
	if(target->kind == SYM_PTR) {
		PtrExpr *expr = eval_pointer_rhs(t, fi, cur, inst);
		if(expr != NULL) {
			assign_pointer(t, fi, inst, expr);
		}
		return;
	}
	if(inst->has_bin) {
		CirValue *left = emit_scalar(t, fi, cur, &inst->a, inst->line);
		CirValue *right =
			left != NULL ? emit_scalar(t, fi, cur, &inst->b, inst->line)
						 : NULL;
		if(left == NULL || right == NULL) {
			return;
		}
		CirBinOp bin;
		if(!parse_bin(inst->bin_op, &bin)) {
			fail(t, inst->line, "unknown binary operator");
			return;
		}
		CirValue *result = new_temp(t, type_int(t->module->types));
		CirInst *op = cir_inst_new(t->module, CIR_BIN);
		op->result = result;
		op->a = left;
		op->b = right;
		op->bin = bin;
		op->type = type_int(t->module->types);
		append_inst(t, cur, op);
		emit_scalar_target(t, fi, cur, target->name, false, result, inst->line);
		return;
	}
	CirValue *value = emit_scalar(t, fi, cur, &inst->a, inst->line);
	if(value == NULL) {
		return;
	}
	emit_scalar_target(t, fi, cur, target->name, false, value, inst->line);
}

static void translate_call(Trans *t, FuncInfo *fi, CirBlock *cur,
						   RawInst *inst) {
	FuncInfo *callee = strmap_get(t->func_by_name, inst->callee);
	if(callee == NULL) {
		fail(t, inst->line, "undefined function '%s'", inst->callee);
		return;
	}
	CirInst *call = cir_inst_new(t->module, CIR_CALL);
	call->callee = dup_string(t, inst->callee);
	call->is_builtin = false;
	dq_foreach(inst->args, k) {
		Operand *arg = &dq_at(inst->args, k);
		Sym *param = dq_at(callee->params, k);
		if(param->kind == SYM_PTR) {
			PtrExpr *expr = ptr_from_operand(t, fi, cur, arg, inst->line);
			if(expr == NULL) {
				return;
			}
			CirValue *address =
				materialize_addr(t, cur, expr, inst->line);
			if(address == NULL) {
				return;
			}
			dq_push_back_handle(call->args, address);
		} else {
			CirValue *value = emit_scalar(t, fi, cur, arg, inst->line);
			if(value == NULL) {
				return;
			}
			dq_push_back_handle(call->args, value);
		}
	}
	call->result = new_temp(t, type_int(t->module->types));
	append_inst(t, cur, call);
	emit_scalar_target(t, fi, cur, inst->name, false, call->result, inst->line);
}

static void translate_read(Trans *t, FuncInfo *fi, CirBlock *cur,
						   RawInst *inst) {
	CirInst *call = cir_inst_new(t->module, CIR_CALL);
	call->callee = dup_string(t, "read");
	call->is_builtin = true;
	call->result = new_temp(t, type_int(t->module->types));
	append_inst(t, cur, call);
	emit_scalar_target(t, fi, cur, inst->name, false, call->result, inst->line);
}

static void translate_write(Trans *t, FuncInfo *fi, CirBlock *cur,
							RawInst *inst) {
	CirValue *value = emit_scalar(t, fi, cur, &inst->a, inst->line);
	if(value == NULL) {
		return;
	}
	CirInst *call = cir_inst_new(t->module, CIR_CALL);
	call->callee = dup_string(t, "write");
	call->is_builtin = true;
	call->result = new_temp(t, type_int(t->module->types));
	dq_push_back_handle(call->args, value);
	append_inst(t, cur, call);
}

static ssize_t next_exec_index(FuncInfo *fi, size_t start) {
	size_t count = dq_len(fi->raw->insts);
	for(size_t i = start; i < count; ++i) {
		RawOp op = dq_at(fi->raw->insts, i).op;
		if(op == RAW_DEC || op == RAW_ARG) {
			continue;
		}
		return (ssize_t)i;
	}
	return -1;
}

static bool translate_function(Trans *t, FuncInfo *fi) {
	CirFunction *fn = fi->cir;
	CirBlock *entry = make_entry_block(t, fi);
	fn->entry = entry;

	dq_foreach(fi->raw->insts, j) {
		RawInst *inst = &dq_at(fi->raw->insts, j);
		if(inst->op == RAW_LABEL) {
			CirBlock *block = cir_block_new(t->module, fn, inst->label);
			strmap_put_handle(fi->labels, inst->label, block);
		}
	}

	/* All entry-block allocas must precede every other instruction. */
	strmap_foreach(fi->syms, entry_sym) {
		Sym *sym = entry_sym->value;
		if(sym->is_param || sym->kind == SYM_PTR) {
			continue;
		}
		Type *type = NULL;
		if(sym->kind == SYM_AGG) {
			type = type_array(t->module->types, type_int(t->module->types), (int)(sym->dec_size / 4));
		} else {
			type = type_int(t->module->types);
		}
		CirValue *slot = cir_value_new(
			t->module, CIR_VAL_SLOT, sym->name, type_ptr(t->module->types), type);
		sym->storage = slot;
		CirInst *alloca = cir_inst_new(t->module, CIR_ALLOCA);
		alloca->result = slot;
		alloca->type = type;
		append_inst(t, entry, alloca);
	}

	CirBlock *cur = entry;
	size_t count = dq_len(fi->raw->insts);
	size_t i = 0;
	while(i < count) {
		RawInst *inst = &dq_at(fi->raw->insts, i);
		if(inst->op == RAW_DEC || inst->op == RAW_ARG) {
			++i;
			continue;
		}
		if(inst->op == RAW_LABEL) {
			CirBlock *target = strmap_get(fi->labels, inst->label);
			if(target == NULL) {
				fail(t, inst->line, "missing block for label '%s'", inst->label);
				return false;
			}
			if(!block_terminated(cur) && cur != target) {
				emit_br(t, cur, target);
			}
			cur = target;
			++i;
			continue;
		}
		if(block_terminated(cur)) {
			cur = cir_block_new(t->module, fn, new_block_name(t));
		}

		switch(inst->op) {
		case RAW_GOTO: {
			CirBlock *target = strmap_get(fi->labels, inst->label);
			if(target == NULL) {
				fail(t, inst->line, "undefined label '%s'", inst->label);
				return false;
			}
			emit_br(t, cur, target);
			++i;
			break;
		}
		case RAW_IF: {
			CirValue *left = emit_scalar(t, fi, cur, &inst->a, inst->line);
			CirValue *right =
				left != NULL ? emit_scalar(t, fi, cur, &inst->b, inst->line)
							 : NULL;
			if(left == NULL || right == NULL) {
				return false;
			}
			CirCmp cmp;
			if(!parse_cmp(inst->cmp, &cmp)) {
				fail(t, inst->line, "unknown comparison operator");
				return false;
			}
			CirBlock *true_block = strmap_get(fi->labels, inst->label);
			if(true_block == NULL) {
				fail(t, inst->line, "undefined label '%s'", inst->label);
				return false;
			}
			CirBlock *false_block = NULL;
			bool consume_goto = false;
			if(i + 1 < count &&
			   dq_at(fi->raw->insts, i + 1).op == RAW_GOTO) {
				RawInst *goto_inst = &dq_at(fi->raw->insts, i + 1);
				false_block = strmap_get(fi->labels, goto_inst->label);
				if(false_block == NULL) {
					fail(t, goto_inst->line, "undefined label '%s'", goto_inst->label);
					return false;
				}
				consume_goto = true;
			} else {
				ssize_t next = next_exec_index(fi, i + 1);
				if(next < 0) {
					fail(t, inst->line, "conditional fallthrough at end of function");
					return false;
				}
				RawInst *next_inst = &dq_at(fi->raw->insts, (size_t)next);
				if(next_inst->op == RAW_LABEL) {
					false_block = strmap_get(fi->labels, next_inst->label);
					if(false_block == NULL) {
						fail(t, next_inst->line, "missing block for label '%s'", next_inst->label);
						return false;
					}
				} else {
					false_block = cir_block_new(t->module, fn, new_block_name(t));
					emit_condbr(t, cur, cmp, left, right, true_block, false_block);
					++i;
					cur = false_block;
					break;
				}
			}
			emit_condbr(t, cur, cmp, left, right, true_block, false_block);
			if(consume_goto) {
				i += 2;
			} else {
				++i;
			}
			break;
		}
		case RAW_RETURN: {
			CirValue *value = emit_scalar(t, fi, cur, &inst->a, inst->line);
			if(value == NULL) {
				return false;
			}
			CirInst *ret = cir_inst_new(t->module, CIR_RET);
			ret->a = value;
			append_inst(t, cur, ret);
			++i;
			break;
		}
		case RAW_WRITE:
			translate_write(t, fi, cur, inst);
			if(!t->ok) {
				return false;
			}
			++i;
			break;
		case RAW_READ:
			translate_read(t, fi, cur, inst);
			if(!t->ok) {
				return false;
			}
			++i;
			break;
		case RAW_ASSIGN:
			translate_assignment(t, fi, cur, inst);
			if(!t->ok) {
				return false;
			}
			++i;
			break;
		case RAW_CALL:
			translate_call(t, fi, cur, inst);
			if(!t->ok) {
				return false;
			}
			++i;
			break;
		case RAW_DEC:
		case RAW_ARG:
		case RAW_LABEL:
			++i;
			break;
		}
	}
	if(!block_terminated(cur) && prune_unreachable_blocks(t->module, fn, cur)) {
		fail(t, fi->raw->line, "function '%s' falls off the end", fi->raw->name);
		return false;
	}
	return true;
}

static bool create_module_decls(Trans *t) {
	strmap_foreach(t->globals, entry) {
		Sym *sym = entry->value;
		Type *type = NULL;
		if(sym->kind == SYM_AGG) {
			type = type_array(t->module->types, type_int(t->module->types), (int)(sym->dec_size / 4));
		} else {
			type = type_int(t->module->types);
		}
		CirValue *value = cir_value_new(
			t->module, CIR_VAL_GLOBAL, sym->name, type_ptr(t->module->types), type);
		sym->storage = value;
		cir_global_new(t->module, sym->name, type, value, NULL, CIR_LINK_INTERNAL);
	}

	dq_foreach(t->funcs, i) {
		FuncInfo *fi = dq_at(t->funcs, i);
		DEQUE_T(Type *) param_types = NULL;
		dq_foreach(fi->params, j) {
			Sym *param = dq_at(fi->params, j);
			Type *type = param->kind == SYM_PTR
							 ? t->agg_param_type
							 : type_int(t->module->types);
			dq_push_back_handle(param_types, type);
		}
		Type *sig = type_func(t->module->types,
							  type_int(t->module->types),
							  param_types);
		dq_free_handle(param_types);
		CirFunction *fn = cir_function_new(
			t->module, fi->raw->name, type_int(t->module->types), sig, CIR_LINK_INTERNAL);
		fi->cir = fn;
		dq_foreach(fi->params, j) {
			Sym *param = dq_at(fi->params, j);
			CirValue *value = NULL;
			if(param->kind == SYM_PTR) {
				value = cir_value_new(
					t->module, CIR_VAL_ADDR, param->name, type_ptr(t->module->types), t->agg_param_type);
				param->ptr = new_ptr_expr(t, value, NULL, 0);
			} else {
				value = cir_value_new(
					t->module, CIR_VAL_SLOT, param->name, type_ptr(t->module->types), type_int(t->module->types));
			}
			param->storage = value;
			dq_push_back_handle(fn->params, value);
		}
	}
	return true;
}

CirModule *cir_parse_mmc(FILE *in, FILE *err) {
	if(in == NULL || err == NULL) {
		return NULL;
	}
	Trans trans;
	memset(&trans, 0, sizeof trans);
	trans.err = err;
	trans.ok = true;
	trans.module = cir_module_new(type_table_create());
	Trans *t = &trans;

	if(!parse_mmc_lines(t, in) || !build_func_infos(t) ||
	   !resolve_call_args(t) || !scan_uses(t) || !setup_globals(t) ||
	   !setup_locals(t) || !infer_types(t)) {
		trans_cleanup(t, false);
		return NULL;
	}

	unsigned param_words = compute_param_words(t);
	t->agg_param_type = type_array(t->module->types,
								   type_int(t->module->types),
								   (int)param_words);
	if(!create_module_decls(t)) {
		trans_cleanup(t, false);
		return NULL;
	}
	dq_foreach(t->funcs, i) {
		if(!translate_function(t, dq_at(t->funcs, i))) {
			trans_cleanup(t, false);
			return NULL;
		}
	}

	CirModule *module = t->module;
	trans_cleanup(t, true);
	if(!cir_verify(module, err)) {
		cir_module_free(module);
		return NULL;
	}
	return module;
}
