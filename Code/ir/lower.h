#pragma once

#include "ast/ast_defs.h"
#include "ast/semantic.h"
#include "ir/cir.h"

// Lower a semantically valid AST into non-SSA CIR. Returns NULL after printing
// an internal-translation error if the program uses an unsupported construct.
CirModule *cir_lower(const SemanticModule *semantic, Program *program);
