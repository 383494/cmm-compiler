#pragma once

#include "ir/cir.h"

#include <stdbool.h>
#include <stdio.h>

typedef enum {
	CIR_BACKEND_MMC,
	CIR_BACKEND_LLVM,
	CIR_BACKEND_MIPS,
} CirBackend;

bool cir_backend_parse(const char *name, CirBackend *backend);
bool cir_backend_emit(CirBackend backend, FILE *out, const CirModule *module);
