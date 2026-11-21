#include "ast/ast_defs.h"
#include "ast/semantic.h"
#include "ir/cir.h"
#include "ir/emit.h"
#include "ir/lower.h"
#include "utils/macros.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#define EXIT_FAIL MUXONE(CMM_EXIT_FAILURE, EXIT_FAILURE, EXIT_SUCCESS)

extern FILE *yyin;
extern unsigned int cmm_error_count;
int yylex_destroy(void);
int yyparse(BaseAST **);

int main(int argc, char **argv) {
	if(argc != 2 && argc != 3) {
		fprintf(ERR_STREAM, "Usage: %s /path/to/source [/path/to/output.ir]\n", argv[0]);
		return EXIT_FAIL;
	}

	yyin = fopen(argv[1], "r");
	if(yyin == NULL) {
		perror(argv[1]);
		return EXIT_FAIL;
	}

	cmm_error_count = 0;
	BaseAST *ast = NULL;
	int parse_status = yyparse(&ast);
	fclose(yyin);
	yylex_destroy();

	SemanticModule *semantic = NULL;
	if(parse_status == 0 && cmm_error_count == 0) {
		semantic = semantic_analyze((Program *)ast);
	}

	if(parse_status != 0 || cmm_error_count != 0) {
		semantic_module_free(semantic);
		free_ast(ast);
		return EXIT_FAIL;
	}

	FILE *out = stdout;
	if(argc == 3) {
		out = fopen(argv[2], "w");
		if(out == NULL) {
			perror(argv[2]);
			semantic_module_free(semantic);
			free_ast(ast);
			return EXIT_FAIL;
		}
	}
	CirModule *cir = cir_lower(semantic, (Program *)ast);
	if(cir != NULL && getenv("CMM_DUMP_CIR") != NULL) {
		cir_dump(stderr, cir);
	}
	bool generated = cir != NULL && cir_verify(cir, stderr) &&
					 cir_emit_mmc(out, cir);
	if(out != stdout && fclose(out) != 0) {
		generated = false;
	}
	cir_module_free(cir);
	semantic_module_free(semantic);
	free_ast(ast);
	if(!generated) {
		return EXIT_FAIL;
	}

	return EXIT_SUCCESS;
}
