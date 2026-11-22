#include "types.h"

#include <stdlib.h>

struct TypeTable {
	DEQUE_T(void *) blocks;
	DEQUE_T(Type *) types;
	DEQUE_T(StructInfo *) structs;
	Type *void_type;
	Type *int_type;
	Type *float_type;
	Type *ptr_type;
};

static void *table_alloc(TypeTable *table, size_t size) {
	void *block = calloc(1, size);
	if(block == NULL) {
		abort();
	}
	dq_push_back_handle(table->blocks, block);
	return block;
}

static Type *new_type(TypeTable *table, TypeKind kind) {
	Type *type = table_alloc(table, sizeof *type);
	type->kind = kind;
	type->size = 4;
	type->align = 4;
	dq_push_back_handle(table->types, type);
	return type;
}

TypeTable *type_table_create(void) {
	TypeTable *table = calloc(1, sizeof *table);
	if(table == NULL) {
		abort();
	}
	table->void_type = new_type(table, TY_VOID);
	table->void_type->size = 0;
	table->void_type->align = 1;
	table->int_type = new_type(table, TY_INT);
	table->float_type = new_type(table, TY_FLOAT);
	table->ptr_type = new_type(table, TY_PTR);
	return table;
}

void type_table_destroy(TypeTable *table) {
	if(table == NULL) {
		return;
	}
	dq_foreach(table->types, i) {
		Type *type = dq_at(table->types, i);
		if(type->kind == TY_FUNC) {
			dq_free_handle(type->func.params);
		}
	}
	dq_free_handle(table->types);
	dq_foreach(table->structs, i) {
		StructInfo *info = dq_at(table->structs, i);
		dq_free_handle(info->fields);
	}
	dq_free_handle(table->structs);
	dq_foreach(table->blocks, i) {
		free(dq_at(table->blocks, i));
	}
	dq_free_handle(table->blocks);
	free(table);
}

Type *type_void(TypeTable *table) {
	return table->void_type;
}

Type *type_int(TypeTable *table) {
	return table->int_type;
}

Type *type_float(TypeTable *table) {
	return table->float_type;
}

Type *type_ptr(TypeTable *table) {
	return table->ptr_type;
}

Type *type_array(TypeTable *table, Type *elem, int length) {
	dq_foreach(table->types, i) {
		Type *existing = dq_at(table->types, i);
		if(existing->kind == TY_ARRAY && existing->elem == elem &&
		   existing->length == length) {
			return existing;
		}
	}
	Type *type = new_type(table, TY_ARRAY);
	type->elem = elem;
	type->length = length;
	if(elem != NULL && length > 0) {
		type->size = elem->size * (unsigned)length;
		type->align = elem->align;
	} else {
		type->size = 0;
	}
	return type;
}

Type *type_struct(TypeTable *table, StructInfo *info) {
	if(info->type != NULL) {
		return info->type;
	}
	Type *type = new_type(table, TY_STRUCT);
	type->struc = info;
	type->size = info->size;
	type->align = info->align;
	info->type = type;
	return type;
}

Type *type_func(TypeTable *table, Type *ret, DEQUE_T(Type *) params) {
	dq_foreach(table->types, i) {
		Type *existing = dq_at(table->types, i);
		if(existing->kind != TY_FUNC || existing->func.ret != ret ||
		   dq_len(existing->func.params) != dq_len(params)) {
			continue;
		}
		bool same = true;
		for(size_t j = 0; j < dq_len(params); ++j) {
			if(dq_at(existing->func.params, j) != dq_at(params, j)) {
				same = false;
				break;
			}
		}
		if(same) {
			return existing;
		}
	}
	Type *type = new_type(table, TY_FUNC);
	type->size = 0;
	type->align = 1;
	type->func.ret = ret;
	dq_foreach(params, i) {
		dq_push_back_handle(type->func.params, dq_at(params, i));
	}
	return type;
}

StructInfo *struct_info_new(TypeTable *table, const char *tag) {
	StructInfo *info = table_alloc(table, sizeof *info);
	info->tag = tag;
	info->align = 4;
	type_struct(table, info);
	dq_push_back_handle(table->structs, info);
	return info;
}

static unsigned align_up(unsigned value, unsigned align) {
	if(align == 0) {
		align = 1;
	}
	return (value + align - 1) / align * align;
}

void struct_info_finish(StructInfo *info) {
	if(info == NULL) {
		return;
	}
	unsigned offset = 0;
	unsigned align = 4;
	dq_foreach(info->fields, i) {
		StructField *field = &dq_at(info->fields, i);
		unsigned field_align = type_align(field->type);
		if(field_align > align) {
			align = field_align;
		}
		offset = align_up(offset, field_align);
		field->offset = offset;
		offset += type_size(field->type);
	}
	info->align = align;
	info->size = align_up(offset, align);
	if(info->type != NULL) {
		info->type->size = info->size;
		info->type->align = info->align;
	}
}

bool types_compat(const Type *lhs, const Type *rhs, TypePolicy policy) {
	if(lhs == rhs) {
		return true;
	}
	if(lhs == NULL || rhs == NULL || lhs->kind != rhs->kind) {
		return false;
	}
	switch(lhs->kind) {
	case TY_VOID:
	case TY_PTR:
		return true;
	case TY_ARRAY:
		if(policy.strict_array_size && lhs->length != rhs->length) {
			return false;
		}
		return types_compat(lhs->elem, rhs->elem, policy);
	case TY_STRUCT:
		if(policy.nominal_structs) {
			return lhs->struc == rhs->struc;
		}
		if(lhs->struc == rhs->struc) {
			return true;
		}
		if(lhs->struc == NULL || rhs->struc == NULL ||
		   dq_len(lhs->struc->fields) != dq_len(rhs->struc->fields)) {
			return false;
		}
		dq_foreach(lhs->struc->fields, i) {
			StructField *left = &dq_at(lhs->struc->fields, i);
			StructField *right = &dq_at(rhs->struc->fields, i);
			if(!types_compat(left->type, right->type, policy)) {
				return false;
			}
		}
		return true;
	case TY_FUNC:
		if(!types_compat(lhs->func.ret, rhs->func.ret, policy) ||
		   dq_len(lhs->func.params) != dq_len(rhs->func.params)) {
			return false;
		}
		for(size_t i = 0; i < dq_len(lhs->func.params); ++i) {
			if(!types_compat(dq_at(lhs->func.params, i),
							 dq_at(rhs->func.params, i),
							 policy)) {
				return false;
			}
		}
		return true;
	default:
		return true;
	}
}

bool types_layout_equal(const Type *lhs, const Type *rhs) {
	if(lhs == NULL || rhs == NULL) {
		return false;
	}
	if(lhs == rhs) {
		return true;
	}
	if(lhs->kind != rhs->kind) {
		return false;
	}
	switch(lhs->kind) {
	case TY_VOID:
	case TY_PTR:
		return true;
	case TY_ARRAY:
		return lhs->length == rhs->length &&
			   types_layout_equal(lhs->elem, rhs->elem);
	case TY_STRUCT:
		if(lhs->struc == NULL || rhs->struc == NULL ||
		   dq_len(lhs->struc->fields) != dq_len(rhs->struc->fields)) {
			return false;
		}
		dq_foreach(lhs->struc->fields, i) {
			StructField *left = &dq_at(lhs->struc->fields, i);
			StructField *right = &dq_at(rhs->struc->fields, i);
			if(left->offset != right->offset ||
			   !types_layout_equal(left->type, right->type)) {
				return false;
			}
		}
		return lhs->size == rhs->size;
	case TY_FUNC:
		if(!types_layout_equal(lhs->func.ret, rhs->func.ret) ||
		   dq_len(lhs->func.params) != dq_len(rhs->func.params)) {
			return false;
		}
		for(size_t i = 0; i < dq_len(lhs->func.params); ++i) {
			if(!types_layout_equal(dq_at(lhs->func.params, i),
								   dq_at(rhs->func.params, i))) {
				return false;
			}
		}
		return true;
	default:
		return true;
	}
}

unsigned type_size(const Type *type) {
	return type != NULL ? type->size : 0;
}

unsigned type_align(const Type *type) {
	return type != NULL && type->align != 0 ? type->align : 1;
}

bool type_is_numeric(const Type *type) {
	return type != NULL && (type->kind == TY_INT || type->kind == TY_FLOAT);
}

bool type_is_aggregate(const Type *type) {
	return type != NULL &&
		   (type->kind == TY_ARRAY || type->kind == TY_STRUCT);
}
