#include "optim/transform/value.h"

#include <string.h>

int32_t cir_value_bits_to_int32(unsigned bits) {
	uint32_t raw = (uint32_t)bits;
	int32_t value = 0;
	memcpy(&value, &raw, sizeof value);
	return value;
}

unsigned cir_value_int32_to_bits(int32_t value) {
	uint32_t raw = 0;
	memcpy(&raw, &value, sizeof raw);
	return (unsigned)raw;
}

bool cir_value_const_int(const CirValue *value, int32_t *out) {
	if(value == NULL || value->kind != CIR_VAL_CONST || value->type == NULL ||
	   value->type->kind != TY_INT) {
		return false;
	}
	if(out != NULL) {
		*out = cir_value_bits_to_int32(value->bits);
	}
	return true;
}

CirValue *cir_value_int_constant(CirModule *module, Type *type,
								 int32_t value) {
	unsigned bits = cir_value_int32_to_bits(value);
	dq_foreach(module->values, i) {
		CirValue *candidate = dq_at(module->values, i);
		if(candidate->kind == CIR_VAL_CONST && candidate->type == type &&
		   candidate->bits == bits) {
			return candidate;
		}
	}
	CirValue *constant = cir_value_new(
		module, CIR_VAL_CONST, cir_format(module, "#%d", (int)value), type, NULL);
	constant->bits = bits;
	return constant;
}

CirValue *cir_value_zero_constant(CirModule *module, Type *type) {
	if(module == NULL || type == NULL) {
		return NULL;
	}
	if(type->kind == TY_INT) {
		return cir_value_int_constant(module, type, 0);
	}
	if(type->kind == TY_FLOAT) {
		dq_foreach(module->values, i) {
			CirValue *candidate = dq_at(module->values, i);
			if(candidate->kind == CIR_VAL_CONST &&
			   candidate->type == type && candidate->bits == 0) {
				return candidate;
			}
		}
		CirValue *constant = cir_value_new(
			module, CIR_VAL_CONST, cir_format(module, "#f%08x", 0u), type, NULL);
		constant->bits = 0;
		return constant;
	}
	return NULL;
}
