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
	const char *name;     // DEC, READ, ASSIGN lhs, CALL result (may be NULL)
	const char *callee;   // CALL
	bool lhs_deref;
	bool has_bin;
	char bin_op;
	Operand a;
	Operand b;
	const char *cmp;
	int dec_size;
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
	bool has_param;
	unsigned dec_count;
	unsigned dec_size;
	int dec_func;
	bool read_before_write_non_main;
} NameUse;

typedef struct Sym {
	const char *name;
	bool is_global;
	bool is_param;
	bool is_agg;
	unsigned dec_size;
	int func_index;
	CirValue *storage;
	CirValue *param_val;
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
	   text[0] == '#' || text[0] == '&' || text[0] == '*' ||
	   text[0] == ':') {
		return false;
	}
	bool all_digits = true;
	for(const char *p = text; *p != '\0'; ++p) {
		unsigned char c = (unsigned char)*p;
		if(!isdigit(c)) {
			all_digits = false;
		}
		if(!(isalnum(c) || c == '_' || c == '.' || c == '$')) {
			return false;
		}
	}
	return !all_digits;
}

static bool is_label(const char *text) {
	if(text == NULL || text[0] == '\0' ||
	   text[0] == '#' || text[0] == '&' || text[0] == '*' ||
	   strcmp(text, ":") == 0) {
		return false;
	}
	for(const char *p = text; *p != '\0'; ++p) {
		unsigned char c = (unsigned char)*p;
		if(!(isalnum(c) || c == '_' || c == '.' || c == '$' || c == '-')) {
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
	long long parsed = strtoll(text, &end, 10);
	if(errno != 0 || end == text || *end != '\0') {
		return false;
	}
	*value = (int)(int32_t)(uint32_t)parsed;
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
		char *tokens[16];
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
			char *name_tok = NULL;
			if(count == 3 && strcmp(tokens[2], ":") == 0) {
				name_tok = tokens[1];
			} else if(count == 2) {
				size_t len = strlen(tokens[1]);
				if(len > 1 && tokens[1][len - 1] == ':') {
					tokens[1][len - 1] = '\0';
					name_tok = tokens[1];
				}
			}
			if(name_tok == NULL) {
				free(line);
				return fail(t, line_number, "expected '%s name :'", head);
			}
			if(is_function ? !is_name(name_tok) : !is_label(name_tok)) {
				free(line);
				return fail(t, line_number, "invalid %s name '%s'", is_function ? "function" : "label", name_tok);
			}
			if(is_function) {
				int new_index = (int)dq_len(t->raw_funcs);
				if(!add_label_info(t, dup_string(t, name_tok), line_number)) {
					free(line);
					return false;
				}
				RawFunction fn;
				memset(&fn, 0, sizeof fn);
				fn.name = dup_string(t, name_tok);
				fn.line = line_number;
				dq_push_back_handle(t->raw_funcs, fn);
				cur_func = new_index;
			} else {
				if(cur_func < 0) {
					free(line);
					return fail(t, line_number, "LABEL outside a function");
				}
				if(!add_label_info(t, dup_string(t, name_tok), line_number)) {
					free(line);
					return false;
				}
				RawInst inst;
				memset(&inst, 0, sizeof inst);
				inst.op = RAW_LABEL;
				inst.line = line_number;
				inst.label = dup_string(t, name_tok);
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
		} else if(strcmp(head, "RETURN") == 0 && count == 1) {
			inst.op = RAW_RETURN;
			inst.a.kind = OP_CONST;
			inst.a.value = 0;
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
			const char *size_tok =
				tokens[2][0] == '#' ? tokens[2] + 1 : tokens[2];
			int size = 0;
			if(!parse_int_token(size_tok, &size) || size < 0 ||
			   size % 4 != 0) {
				free(line);
				return fail(t, line_number, "DEC size must be a non-negative multiple of 4");
			}
			inst.op = RAW_DEC;
			inst.name = dup_string(t, tokens[1]);
			inst.dec_size = size;
		} else if(strcmp(head, "CALL") == 0) {
			if(count != 2 || !is_name(tokens[1])) {
				free(line);
				return fail(t, line_number, "expected 'CALL callee'");
			}
			inst.op = RAW_CALL;
			inst.name = NULL;
			inst.callee = dup_string(t, tokens[1]);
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

static NameUse *note_name(Trans *t, const char *name, int func_index) {
	if(name == NULL) {
		return NULL;
	}
	strmap_put_handle(t->used_names, name, (void *)1);
	NameUse *use = strmap_get(t->uses, name);
	if(use == NULL) {
		use = cir_alloc(t->module, sizeof *use);
		use->name = name;
		use->first_func = func_index;
		use->dec_func = -1;
		strmap_put_handle(t->uses, name, use);
		return use;
	}
	if(func_index >= 0 && use->first_func != func_index) {
		use->shared = true;
	}
	return use;
}

static void note_read_operand(Trans *t, const Operand *op, int func_index,
							  bool is_main, STRMAP_T(int) *written) {
	if(op->kind == OP_CONST) {
		return;
	}
	NameUse *use = note_name(t, op->name, func_index);
	if(!is_main && use != NULL && !strmap_has(*written, op->name)) {
		use->read_before_write_non_main = true;
	}
}

static bool scan_uses(Trans *t) {
	dq_foreach(t->funcs, i) {
		FuncInfo *fi = dq_at(t->funcs, i);
		int func_index = fi->index;
		bool is_main = strcmp(fi->raw->name, "main") == 0;
		STRMAP_T(int) written = NULL;

		dq_foreach(fi->raw->params, p) {
			const char *name = dq_at(fi->raw->params, p);
			NameUse *use = note_name(t, name, func_index);
			use->has_param = true;
			strmap_put_handle(written, name, (void *)1);
		}
		dq_foreach(fi->raw->insts, j) {
			RawInst *inst = &dq_at(fi->raw->insts, j);
			switch(inst->op) {
			case RAW_DEC: {
				NameUse *use = note_name(t, inst->name, func_index);
				if(use->dec_func != func_index) {
					use->dec_count++;
					use->dec_func = func_index;
					use->dec_size = (unsigned)inst->dec_size;
				}
				strmap_put_handle(written, inst->name, (void *)1);
				break;
			}
			case RAW_READ:
				note_name(t, inst->name, func_index);
				strmap_put_handle(written, inst->name, (void *)1);
				break;
			case RAW_WRITE:
			case RAW_RETURN:
			case RAW_ARG:
				note_read_operand(t, &inst->a, func_index, is_main, &written);
				break;
			case RAW_IF:
				note_read_operand(t, &inst->a, func_index, is_main, &written);
				note_read_operand(t, &inst->b, func_index, is_main, &written);
				break;
			case RAW_ASSIGN:
				note_read_operand(t, &inst->a, func_index, is_main, &written);
				if(inst->has_bin) {
					note_read_operand(t, &inst->b, func_index, is_main, &written);
				}
				if(inst->lhs_deref) {
					NameUse *use = note_name(t, inst->name, func_index);
					if(!is_main && use != NULL &&
					   !strmap_has(written, inst->name)) {
						use->read_before_write_non_main = true;
					}
				} else {
					note_name(t, inst->name, func_index);
					strmap_put_handle(written, inst->name, (void *)1);
				}
				break;
			case RAW_CALL:
				if(inst->name != NULL) {
					if(inst->lhs_deref) {
						NameUse *use = note_name(t, inst->name, func_index);
						if(!is_main && use != NULL &&
						   !strmap_has(written, inst->name)) {
							use->read_before_write_non_main = true;
						}
					} else {
						note_name(t, inst->name, func_index);
						strmap_put_handle(written, inst->name, (void *)1);
					}
				}
				break;
			case RAW_LABEL:
			case RAW_GOTO:
				break;
			}
		}
		strmap_free_handle(written);
	}
	return true;
}

static Sym *create_sym(Trans *t, const char *name, bool is_global,
					   int func_index) {
	Sym *sym = cir_alloc(t->module, sizeof *sym);
	sym->name = name;
	sym->is_global = is_global;
	sym->func_index = func_index;
	return sym;
}

static bool setup_globals(Trans *t) {
	strmap_foreach(t->uses, entry) {
		NameUse *use = entry->value;
		if(!use->shared || use->has_param || use->dec_count > 1 ||
		   !use->read_before_write_non_main) {
			continue;
		}
		if(strmap_has(t->labels_global, use->name)) {
			continue;
		}
		Sym *sym = create_sym(t, use->name, true, -1);
		if(use->dec_count == 1) {
			sym->is_agg = true;
			sym->dec_size = use->dec_size > 0 ? use->dec_size : 4u;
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
			sym->is_param = true;
			dq_push_back_handle(fi->params, sym);
		}
		dq_foreach(fi->raw->insts, j) {
			RawInst *inst = &dq_at(fi->raw->insts, j);
			switch(inst->op) {
			case RAW_DEC: {
				Sym *sym = get_or_create_sym(t, fi, inst->name);
				if(!sym->is_global) {
					sym->is_agg = true;
					unsigned sz = inst->dec_size > 0
									  ? (unsigned)inst->dec_size
									  : 4u;
					if(sz > sym->dec_size) {
						sym->dec_size = sz;
					}
				}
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
				if(inst->name != NULL) {
					get_or_create_sym(t, fi, inst->name);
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
		const char *name = cir_format(t->module, "cir_L%u", ++t->next_block);
		if(!strmap_has(t->labels_global, name) &&
		   !strmap_has(t->used_names, name)) {
			strmap_put_handle(t->labels_global, name, (void *)1);
			return name;
		}
	}
}

static const char *new_local_name(Trans *t, FuncInfo *fi, const char *base,
								  bool force_unique) {
	if(!force_unique) {
		NameUse *use = strmap_get(t->uses, base);
		if(use == NULL || !use->shared) {
			return base;
		}
	}
	for(unsigned suffix = 0;; ++suffix) {
		const char *name =
			suffix == 0
				? cir_format(t->module, "cir_f%d_%s", fi->index, base)
				: cir_format(t->module, "cir_f%d_%s_%u", fi->index, base, suffix);
		if(!strmap_has(t->used_names, name) &&
		   !strmap_has(t->labels_global, name)) {
			strmap_put_handle(t->used_names, name, (void *)1);
			return name;
		}
	}
}

static CirValue *new_temp(Trans *t, Type *type) {
	return cir_value_new(t->module, CIR_VAL_TEMP, new_temp_name(t), type, NULL);
}

static CirValue *new_const_int(Trans *t, int value) {
	CirValue *constant = cir_value_new(
		t->module, CIR_VAL_CONST, cir_format(t->module, "#%d", value), type_int(t->module->types), NULL);
	constant->bits = (unsigned)value;
	return constant;
}

static void append_inst(CirBlock *block, CirInst *inst) {
	dq_push_back_handle(block->insts, inst);
}

static bool block_terminated(const CirBlock *block) {
	if(dq_empty(block->insts)) {
		return false;
	}
	CirOp op = dq_back(block->insts)->op;
	return op == CIR_BR || op == CIR_CONDBR || op == CIR_RET;
}

static CirBlock *make_entry_block(Trans *t, FuncInfo *fi) {
	for(;;) {
		const char *name = cir_format(t->module, "cir_entry%u", ++t->next_block);
		if(!strmap_has(t->labels_global, name) &&
		   !strmap_has(t->used_names, name)) {
			strmap_put_handle(t->labels_global, name, (void *)1);
			return cir_block_new(t->module, fi->cir, name);
		}
	}
}

static CirInst *emit_br(Trans *t, CirBlock *block, CirBlock *target) {
	CirInst *inst = cir_inst_new(t->module, CIR_BR);
	inst->true_block = target;
	append_inst(block, inst);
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
	append_inst(block, inst);
	return inst;
}

static void emit_ret(Trans *t, CirBlock *block, CirValue *value) {
	CirInst *ret = cir_inst_new(t->module, CIR_RET);
	ret->a = value;
	append_inst(block, ret);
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

static CirValue *emit_load_int(Trans *t, CirBlock *cur, CirValue *address) {
	CirValue *result = new_temp(t, type_int(t->module->types));
	CirInst *inst = cir_inst_new(t->module, CIR_LOAD);
	inst->result = result;
	inst->a = address;
	inst->type = type_int(t->module->types);
	append_inst(cur, inst);
	return result;
}

static void emit_store_int(Trans *t, CirBlock *cur, CirValue *address,
						   CirValue *value) {
	CirInst *inst = cir_inst_new(t->module, CIR_STORE);
	inst->a = address;
	inst->b = value;
	inst->type = type_int(t->module->types);
	append_inst(cur, inst);
}

static CirValue *emit_operand(Trans *t, FuncInfo *fi, CirBlock *cur,
							  const Operand *op, int line) {
	switch(op->kind) {
	case OP_CONST:
		return new_const_int(t, op->value);
	case OP_ADDR: {
		Sym *sym = find_sym(t, fi, op->name);
		if(sym == NULL || sym->storage == NULL) {
			fail(t, line, "undefined variable '%s'", op->name);
			return NULL;
		}
		return sym->storage;
	}
	case OP_NAME: {
		Sym *sym = find_sym(t, fi, op->name);
		if(sym == NULL || sym->storage == NULL) {
			fail(t, line, "undefined variable '%s'", op->name);
			return NULL;
		}
		return emit_load_int(t, cur, sym->storage);
	}
	case OP_DEREF: {
		Sym *sym = find_sym(t, fi, op->name);
		if(sym == NULL || sym->storage == NULL) {
			fail(t, line, "undefined variable '%s'", op->name);
			return NULL;
		}
		CirValue *addr = emit_load_int(t, cur, sym->storage);
		return emit_load_int(t, cur, addr);
	}
	}
	return NULL;
}

static void emit_target(Trans *t, FuncInfo *fi, CirBlock *cur,
						const char *name, bool deref, CirValue *value,
						int line) {
	if(name == NULL) {
		return;
	}
	Sym *sym = find_sym(t, fi, name);
	if(sym == NULL || sym->storage == NULL) {
		fail(t, line, "undefined variable '%s'", name);
		return;
	}
	if(deref) {
		CirValue *addr = emit_load_int(t, cur, sym->storage);
		emit_store_int(t, cur, addr, value);
		return;
	}
	emit_store_int(t, cur, sym->storage, value);
}

static void translate_assignment(Trans *t, FuncInfo *fi, CirBlock *cur,
								 RawInst *inst) {
	if(inst->has_bin) {
		CirValue *left = emit_operand(t, fi, cur, &inst->a, inst->line);
		CirValue *right =
			left != NULL ? emit_operand(t, fi, cur, &inst->b, inst->line)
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
		append_inst(cur, op);
		emit_target(t, fi, cur, inst->name, inst->lhs_deref, result, inst->line);
		return;
	}
	CirValue *value = emit_operand(t, fi, cur, &inst->a, inst->line);
	if(value == NULL) {
		return;
	}
	emit_target(t, fi, cur, inst->name, inst->lhs_deref, value, inst->line);
}

static void translate_call(Trans *t, FuncInfo *fi, CirBlock *cur,
						   RawInst *inst,
						   DEQUE_T(CirValue *) *pending_args) {
	FuncInfo *callee = strmap_get(t->func_by_name, inst->callee);
	if(callee == NULL) {
		fail(t, inst->line, "undefined function '%s'", inst->callee);
		return;
	}
	size_t wanted = dq_len(callee->params);
	if(dq_len(*pending_args) < wanted) {
		fail(t, inst->line, "not enough ARG values for call to '%s'", inst->callee);
		return;
	}
	CirInst *call = cir_inst_new(t->module, CIR_CALL);
	call->callee = dup_string(t, inst->callee);
	call->is_builtin = false;
	for(size_t k = 0; k < wanted; ++k) {
		CirValue *val = dq_pop_back(*pending_args);
		dq_push_back_handle(call->args, val);
	}
	call->result = new_temp(t, type_int(t->module->types));
	append_inst(cur, call);
	emit_target(t, fi, cur, inst->name, inst->lhs_deref, call->result, inst->line);
}

static void translate_read(Trans *t, FuncInfo *fi, CirBlock *cur,
						   RawInst *inst) {
	CirInst *call = cir_inst_new(t->module, CIR_CALL);
	call->callee = dup_string(t, "read");
	call->is_builtin = true;
	call->result = new_temp(t, type_int(t->module->types));
	append_inst(cur, call);
	emit_target(t, fi, cur, inst->name, false, call->result, inst->line);
}

static void translate_write(Trans *t, FuncInfo *fi, CirBlock *cur,
							RawInst *inst) {
	CirValue *value = emit_operand(t, fi, cur, &inst->a, inst->line);
	if(value == NULL) {
		return;
	}
	CirInst *call = cir_inst_new(t->module, CIR_CALL);
	call->callee = dup_string(t, "write");
	call->is_builtin = true;
	call->result = new_temp(t, type_int(t->module->types));
	dq_push_back_handle(call->args, value);
	append_inst(cur, call);
}

static ssize_t next_exec_index(FuncInfo *fi, size_t start) {
	size_t count = dq_len(fi->raw->insts);
	for(size_t i = start; i < count; ++i) {
		RawOp op = dq_at(fi->raw->insts, i).op;
		if(op == RAW_DEC) {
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
		Type *type = sym->is_agg
						 ? type_array(t->module->types,
									  type_int(t->module->types),
									  (int)(sym->dec_size / 4))
						 : type_int(t->module->types);
		const char *slot_name =
			new_local_name(t, fi, sym->name, sym->is_param);
		CirValue *slot = cir_value_new(
			t->module, CIR_VAL_SLOT, slot_name, type_ptr(t->module->types), type);
		sym->storage = slot;
		CirInst *alloca = cir_inst_new(t->module, CIR_ALLOCA);
		alloca->result = slot;
		alloca->type = type;
		append_inst(entry, alloca);
	}

	/* Initialize parameter slots from parameter values. */
	dq_foreach(fi->params, p) {
		Sym *param = dq_at(fi->params, p);
		emit_store_int(t, entry, param->storage, param->param_val);
	}

	DEQUE_T(CirValue *) pending_args = NULL;
	CirBlock *cur = entry;
	size_t count = dq_len(fi->raw->insts);
	size_t i = 0;
	while(i < count) {
		RawInst *inst = &dq_at(fi->raw->insts, i);
		if(inst->op == RAW_DEC) {
			++i;
			continue;
		}
		if(inst->op == RAW_LABEL) {
			CirBlock *target = strmap_get(fi->labels, inst->label);
			if(target == NULL) {
				dq_free_handle(pending_args);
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
		case RAW_ARG: {
			CirValue *val = emit_operand(t, fi, cur, &inst->a, inst->line);
			if(val == NULL) {
				dq_free_handle(pending_args);
				return false;
			}
			dq_push_back_handle(pending_args, val);
			++i;
			break;
		}
		case RAW_GOTO: {
			CirBlock *target = strmap_get(fi->labels, inst->label);
			if(target == NULL) {
				dq_free_handle(pending_args);
				fail(t, inst->line, "undefined label '%s'", inst->label);
				return false;
			}
			emit_br(t, cur, target);
			++i;
			break;
		}
		case RAW_IF: {
			CirValue *left = emit_operand(t, fi, cur, &inst->a, inst->line);
			CirValue *right =
				left != NULL ? emit_operand(t, fi, cur, &inst->b, inst->line)
							 : NULL;
			if(left == NULL || right == NULL) {
				dq_free_handle(pending_args);
				return false;
			}
			CirCmp cmp;
			if(!parse_cmp(inst->cmp, &cmp)) {
				dq_free_handle(pending_args);
				fail(t, inst->line, "unknown comparison operator");
				return false;
			}
			CirBlock *true_block = strmap_get(fi->labels, inst->label);
			if(true_block == NULL) {
				dq_free_handle(pending_args);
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
					dq_free_handle(pending_args);
					fail(t, goto_inst->line, "undefined label '%s'", goto_inst->label);
					return false;
				}
				consume_goto = true;
			} else {
				ssize_t next = next_exec_index(fi, i + 1);
				if(next < 0) {
					false_block =
						cir_block_new(t->module, fn, new_block_name(t));
					emit_condbr(t, cur, cmp, left, right, true_block, false_block);
					emit_ret(t, false_block, new_const_int(t, 0));
					++i;
					cur = false_block;
					break;
				}
				RawInst *next_inst = &dq_at(fi->raw->insts, (size_t)next);
				if(next_inst->op == RAW_LABEL) {
					false_block = strmap_get(fi->labels, next_inst->label);
					if(false_block == NULL) {
						dq_free_handle(pending_args);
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
			CirValue *value = emit_operand(t, fi, cur, &inst->a, inst->line);
			if(value == NULL) {
				dq_free_handle(pending_args);
				return false;
			}
			emit_ret(t, cur, value);
			++i;
			break;
		}
		case RAW_WRITE:
			translate_write(t, fi, cur, inst);
			if(!t->ok) {
				dq_free_handle(pending_args);
				return false;
			}
			++i;
			break;
		case RAW_READ:
			translate_read(t, fi, cur, inst);
			if(!t->ok) {
				dq_free_handle(pending_args);
				return false;
			}
			++i;
			break;
		case RAW_ASSIGN:
			translate_assignment(t, fi, cur, inst);
			if(!t->ok) {
				dq_free_handle(pending_args);
				return false;
			}
			++i;
			break;
		case RAW_CALL:
			translate_call(t, fi, cur, inst, &pending_args);
			if(!t->ok) {
				dq_free_handle(pending_args);
				return false;
			}
			++i;
			break;
		case RAW_DEC:
		case RAW_LABEL:
			++i;
			break;
		}
	}
	dq_free_handle(pending_args);
	/* Ensure every block has a terminator (fallthroughs at end return #0). */
	dq_foreach(fn->blocks, bi) {
		CirBlock *block = dq_at(fn->blocks, bi);
		if(!block_terminated(block)) {
			emit_ret(t, block, new_const_int(t, 0));
		}
	}
	return true;
}

static bool create_module_decls(Trans *t) {
	strmap_foreach(t->globals, entry) {
		Sym *sym = entry->value;
		Type *type = sym->is_agg
						 ? type_array(t->module->types,
									  type_int(t->module->types),
									  (int)(sym->dec_size / 4))
						 : type_int(t->module->types);
		CirValue *value = cir_value_new(
			t->module, CIR_VAL_GLOBAL, sym->name, type_ptr(t->module->types), type);
		sym->storage = value;
		cir_global_new(t->module, sym->name, type, value, NULL, CIR_LINK_INTERNAL);
	}

	dq_foreach(t->funcs, i) {
		FuncInfo *fi = dq_at(t->funcs, i);
		DEQUE_T(Type *) param_types = NULL;
		dq_foreach(fi->params, j) {
			(void)j;
			dq_push_back_handle(param_types, type_int(t->module->types));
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
			const char *pname = new_local_name(t, fi, param->name, false);
			CirValue *value = cir_value_new(
				t->module, CIR_VAL_PARAM, pname, type_int(t->module->types), NULL);
			param->param_val = value;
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
	   !scan_uses(t) || !setup_globals(t) || !setup_locals(t) ||
	   !create_module_decls(t)) {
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
