#pragma once

#include "utils/common.h"

#include <stdbool.h>
#include <stddef.h>

typedef enum {
	TY_VOID,
	TY_INT,
	TY_FLOAT,
	TY_PTR,
	TY_ARRAY,
	TY_STRUCT,
	TY_FUNC,
} TypeKind;

typedef struct Type Type;
typedef struct StructInfo StructInfo;
typedef struct StructField StructField;
typedef struct TypeTable TypeTable;

struct StructField {
	const char *name;
	Type *type;
	unsigned offset;
};

struct StructInfo {
	const char *tag;
	DEQUE_T(StructField) fields;
	Type *type;
	unsigned size;
	unsigned align;
};

struct Type {
	TypeKind kind;
	union {
		struct {
			Type *elem;
			int length;
		};
		struct {
			DEQUE_T(Type *) params;
			Type *ret;
		} func;
		StructInfo *struc;
	};
	unsigned size;
	unsigned align;
};

TypeTable *type_table_create(void);
void type_table_destroy(TypeTable *table);

Type *type_void(TypeTable *table);
Type *type_int(TypeTable *table);
Type *type_float(TypeTable *table);
Type *type_ptr(TypeTable *table);
Type *type_array(TypeTable *table, Type *elem, int length);
Type *type_struct(TypeTable *table, StructInfo *info);
// Copies `params`; the caller keeps ownership of the argument.
Type *type_func(TypeTable *table, Type *ret, DEQUE_T(Type *) params);

StructInfo *struct_info_new(TypeTable *table, const char *tag);
void struct_info_finish(StructInfo *info);

typedef struct {
	bool strict_array_size;
	bool nominal_structs;
} TypePolicy;

// decides whether assignment will error
bool types_compat(const Type *lhs, const Type *rhs, TypePolicy policy);

// decides whether the backend uses raw-copy or per-member copy
bool types_layout_equal(const Type *lhs, const Type *rhs);

unsigned type_size(const Type *type);
unsigned type_align(const Type *type);

bool type_is_numeric(const Type *type);
bool type_is_aggregate(const Type *type);
