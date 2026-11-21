#pragma once

// list should look like: f(x) f(y) ...
#define APPLY(func, list) list(func)

// requires type to have type_init(void*, ...) -> type function
#define NEW(type, ...) (type##_init(calloc(1, sizeof(type)), ##__VA_ARGS__))

// macro concatenation
#define CONCAT_TEMP(x, y) x##y
#define CONCAT(x, y) CONCAT_TEMP(x, y)

// macro testing
// See
// https://stackoverflow.com/questions/26099745/test-if-preprocessor-symbol-is-defined-inside-macro
#define CHOOSE2nd(a, b, ...) b
#define MUX_WITH_COMMA(contain_comma, a, b) CHOOSE2nd(contain_comma a, b)
#define MUX_MACRO_PROPERTY(p, macro, a, b) MUX_WITH_COMMA(CONCAT(p, macro), a, b)
// define placeholders for some property
#define __P_DEF_0 X,
#define __P_DEF_1 X,
#define __P_ONE_1 X,
#define __P_ZERO_0 X,
// define some selection functions based on the properties of BOOLEAN macro
#define MUXDEF(macro, X, Y) MUX_MACRO_PROPERTY(__P_DEF_, macro, X, Y)
#define MUXNDEF(macro, X, Y) MUX_MACRO_PROPERTY(__P_DEF_, macro, Y, X)
#define MUXONE(macro, X, Y) MUX_MACRO_PROPERTY(__P_ONE_, macro, X, Y)
#define MUXZERO(macro, X, Y) MUX_MACRO_PROPERTY(__P_ZERO_, macro, X, Y)

// `auto` is a storage-class specifier before C23, so GNU C needs an alias for
// its type-inference extension. C23 and C++ have native `auto`: leave it alone.
#if defined(__cplusplus) || \
	(defined(__STDC_VERSION__) && __STDC_VERSION__ > 201710L)
// nothing to do: `auto` means type inference natively
#elif defined(__GNUC__)
#	define auto __auto_type
#else
#	error "auto requires GNU C __auto_type (gcc or clang) or C23/C++"
#endif

// `static_assert` is a keyword in C23 and C++. C11/C17 have the `_Static_assert`
// keyword and expose this spelling from <assert.h>.
#if !defined(__cplusplus) && defined(__STDC_VERSION__) &&         \
	__STDC_VERSION__ >= 201112L && __STDC_VERSION__ <= 201710L && \
	!defined(static_assert)
#	define static_assert _Static_assert
#endif

// needs gnu C extension
#define MAX(x, y) ({    \
	typeof(x) _x = (x); \
	typeof(y) _y = (y); \
	_x > _y ? _x : _y;  \
})

#define CALL(object, method, ...) ({ typeof(object) _obj = (object); _obj->method(_obj,##__VA_ARGS__); })

// call to nullable object or method, no return value
#define CALLN(object, method, ...)                 \
	do {                                           \
		auto _obj = (object);                      \
		if(_obj == NULL || _obj->method == NULL) { \
			break;                                 \
		}                                          \
		_obj->method(_obj, ##__VA_ARGS__);         \
	} while(0)

// safe type punning
#define TYPEPUN(RESULT_TYPE, EXPR)                    \
	({                                                \
		auto __src = (EXPR);                          \
		RESULT_TYPE __rt;                             \
		static_assert(sizeof __rt == sizeof __src,    \
					  "type size mismatch");          \
		__builtin_memcpy(&__rt, &__src, sizeof __rt); \
		__rt;                                         \
	})
