#include "backend.h"

#include "ir/llvm.h"
#include "ir/mips.h"
#include "ir/mmc.h"

#include <string.h>

bool cir_backend_parse(const char *name, CirBackend *backend) {
	if(name == NULL || backend == NULL) {
		return false;
	}
	if(strcmp(name, "mmc") == 0) {
		*backend = CIR_BACKEND_MMC;
		return true;
	}
	if(strcmp(name, "llvm") == 0) {
		*backend = CIR_BACKEND_LLVM;
		return true;
	}
	if(strcmp(name, "mips") == 0) {
		*backend = CIR_BACKEND_MIPS;
		return true;
	}
	return false;
}

bool cir_backend_emit(CirBackend backend, FILE *out,
					  const CirModule *module) {
	switch(backend) {
	case CIR_BACKEND_MMC:
		return cir_emit_mmc(out, module);
	case CIR_BACKEND_LLVM:
		return cir_emit_llvm(out, module);
	case CIR_BACKEND_MIPS:
		return cir_emit_mips(out, module);
	}
	return false;
}
