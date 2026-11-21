#include "types.h"

#include <stdlib.h>

struct TypeTable {
	DEQUE_T(void *) blocks;
	DEQUE_T(StructInfo *) structs;
	Type *int_type;
	Type *float_type;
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
	return type;
}

TypeTable *type_table_create(void) {
	TypeTable *table = calloc(1, sizeof *table);
	if(table == NULL) {
		abort();
	}
	table->int_type = new_type(table, TY_INT);
	table->float_type = new_type(table, TY_FLOAT);
	return table;
}

void type_table_destroy(TypeTable *table) {
	if(table == NULL) {
		return;
	}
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

Type *type_int(TypeTable *table) {
	return table->int_type;
}

Type *type_float(TypeTable *table) {
	return table->float_type;
}

Type *type_array(TypeTable *table, Type *elem, int length) {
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
	Type *type = new_type(table, TY_STRUCT);
	type->struc = info;
	type->size = info->size;
	type->align = info->align;
	info->type = type;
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
	case TY_ARRAY:
		if(policy.strict_array_size && lhs->length != rhs->length) {
			return false;
		}
		return types_compat(lhs->elem, rhs->elem, policy);
	case TY_STRUCT:
		if(!policy.structural_structs) {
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
