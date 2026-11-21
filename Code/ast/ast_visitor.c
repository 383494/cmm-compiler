#include "ast_visitor.h"

#define DEF_ACCEPT(parent, name, ...)                     \
	void name##_accept(void *this, ASTVisitor *visitor) { \
		CALLN(visitor, visit_##name, (name *)this);       \
	}
APPLY(DEF_ACCEPT, ASTs)
#undef DEF_ACCEPT
