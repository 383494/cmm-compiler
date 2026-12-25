#pragma once

#include "ir/cir.h"

#include <stdbool.h>
#include <stdint.h>

int32_t cir_value_bits_to_int32(unsigned bits);
unsigned cir_value_int32_to_bits(int32_t value);
bool cir_value_const_int(const CirValue *value, int32_t *out);
CirValue *cir_value_int_constant(CirModule *module, Type *type,
								 int32_t value);
CirValue *cir_value_zero_constant(CirModule *module, Type *type);
