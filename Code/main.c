#include "ast/ast_defs.h"
#include "ast/semantic.h"
#include "ir/backend.h"
#include "ir/lower.h"
#include "ir/mmc.h"
#include "optim/opt.h"
#include "utils/macros.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXIT_FAIL MUXONE(CMM_EXIT_FAILURE, EXIT_FAILURE, EXIT_SUCCESS)

typedef enum {
	INPUT_MMC,
	INPUT_CMM,
} InputFormat;

extern FILE *yyin;
extern unsigned int cmm_error_count;
int yylex_destroy(void);
int yyparse(BaseAST **);

static bool input_format_parse(const char *name, InputFormat *format) {
	if(name == NULL || format == NULL) {
		return false;
	}
	if(strcmp(name, "mmc") == 0) {
		*format = INPUT_MMC;
		return true;
	}
	if(strcmp(name, "cmm") == 0) {
		*format = INPUT_CMM;
		return true;
	}
	return false;
}

static void usage(FILE *out, const char *program) {
	fprintf(out,
			"Usage: %s [-O0|-O1|-O2] [-i|--input mmc|cmm] "
			"[-b|--backend mmc|llvm|mips] "
			"/path/to/input [/path/to/output]\n",
			program);
}

int main(int argc, char **argv) {
	const char *input = NULL;
	const char *output = NULL;
	const char *input_format_name = "mmc";
	const char *backend_name = "mmc";
	unsigned opt_level = 2;

	for(int i = 1; i < argc; ++i) {
		const char *argument = argv[i];
		if(strcmp(argument, "--help") == 0 || strcmp(argument, "-h") == 0) {
			usage(stdout, argv[0]);
			return EXIT_SUCCESS;
		} else if(strcmp(argument, "-O0") == 0) {
			opt_level = 0;
		} else if(strcmp(argument, "-O1") == 0) {
			opt_level = 1;
		} else if(strcmp(argument, "-O2") == 0) {
			opt_level = 2;
		} else if(strcmp(argument, "-i") == 0 ||
				  strcmp(argument, "--input") == 0) {
			if(i + 1 >= argc) {
				usage(stderr, argv[0]);
				return EXIT_FAIL;
			}
			input_format_name = argv[++i];
		} else if(strncmp(argument, "--input=", 8) == 0) {
			input_format_name = argument + 8;
		} else if(strcmp(argument, "-b") == 0 ||
				  strcmp(argument, "--backend") == 0) {
			if(i + 1 >= argc) {
				usage(stderr, argv[0]);
				return EXIT_FAIL;
			}
			backend_name = argv[++i];
		} else if(strncmp(argument, "--backend=", 10) == 0) {
			backend_name = argument + 10;
		} else if(argument[0] == '-') {
			usage(stderr, argv[0]);
			return EXIT_FAIL;
		} else if(input == NULL) {
			input = argument;
		} else if(output == NULL) {
			output = argument;
		} else {
			usage(stderr, argv[0]);
			return EXIT_FAIL;
		}
	}

	if(input == NULL) {
		usage(stderr, argv[0]);
		return EXIT_FAIL;
	}

	InputFormat input_format = INPUT_MMC;
	if(!input_format_parse(input_format_name, &input_format)) {
		fprintf(stderr, "Unknown input format: %s\n", input_format_name);
		usage(stderr, argv[0]);
		return EXIT_FAIL;
	}

	CirBackend backend = CIR_BACKEND_MMC;
	if(!cir_backend_parse(backend_name, &backend)) {
		fprintf(stderr, "Unknown backend: %s\n", backend_name);
		usage(stderr, argv[0]);
		return EXIT_FAIL;
	}

	FILE *in = fopen(input, "r");
	if(in == NULL) {
		perror(input);
		return EXIT_FAIL;
	}

	BaseAST *ast = NULL;
	SemanticModule *semantic = NULL;
	CirModule *cir = NULL;
	if(input_format == INPUT_MMC) {
		cir = cir_parse_mmc(in, stderr);
		fclose(in);
	} else {
		yyin = in;
		cmm_error_count = 0;
		int parse_status = yyparse(&ast);
		fclose(yyin);
		yylex_destroy();

		if(parse_status == 0 && cmm_error_count == 0) {
			semantic = semantic_analyze((Program *)ast);
		}

		if(parse_status != 0 || cmm_error_count != 0) {
			semantic_module_free(semantic);
			free_ast(ast);
			return EXIT_FAIL;
		}

		cir = cir_lower(semantic, (Program *)ast);
	}

	if(cir != NULL) {
		cir->opt_level = opt_level;
	}
	bool generated = cir != NULL && cir_verify(cir, stderr);
	if(generated && opt_level > 0) {
		cir_optimize(cir);
		generated = cir_verify(cir, stderr);
	}
	if(cir != NULL && getenv("CMM_DUMP_CIR") != NULL) {
		cir_dump(stderr, cir);
	}
	if(generated && cir != NULL && cir->ssa &&
	   backend != CIR_BACKEND_LLVM) {
		cir_out_of_ssa(cir);
		generated = cir_verify(cir, stderr);
	}
	if(generated) {
		FILE *out = stdout;
		if(output != NULL) {
			out = fopen(output, "w");
			if(out == NULL) {
				perror(output);
				generated = false;
			}
		}
		if(generated) {
			generated = cir_backend_emit(backend, out, cir);
			if(out != stdout && fclose(out) != 0) {
				generated = false;
			}
		}
	}
	cir_module_free(cir);
	semantic_module_free(semantic);
	free_ast(ast);
	if(!generated) {
		return EXIT_FAIL;
	}

	return EXIT_SUCCESS;
}
