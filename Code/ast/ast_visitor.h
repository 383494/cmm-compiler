#pragma once

#include "ast_defs.h"

// abstract classes are never visited
struct ASTVisitor {
#define VISIT_FIELD(parent, name, ...) void (*visit_##name)(ASTVisitor *, name *);
	APPLY(VISIT_FIELD, ASTs)
#undef VISIT_FIELD
};

#define DECL_ACCEPT(parent, name, ...) \
	void name##_accept(void *this, ASTVisitor *visitor);
APPLY(DECL_ACCEPT, ASTs)
#undef DECL_ACCEPT

#define VISIT(node, visitor) \
	CALLN((BaseAST *)node, accept, (ASTVisitor *)visitor)
