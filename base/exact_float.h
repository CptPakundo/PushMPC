// Between PM_EXACT_FLOAT_BEGIN and PM_EXACT_FLOAT_END (file scope) a * b + c is rounded twice, as written: clang on ARM (and gcc wherever the
// target has it) makes one fused step of it, which gives other bits than x86. MSVC does that on ARM64 only and has no way back inside a file.
#pragma once
#if defined(__clang__)
#define PM_EXACT_FLOAT_BEGIN _Pragma("float_control(push)") _Pragma("clang fp contract(off)")
#define PM_EXACT_FLOAT_END _Pragma("float_control(pop)")
#elif defined(__GNUC__)
#define PM_EXACT_FLOAT_BEGIN _Pragma("GCC push_options") _Pragma("GCC optimize(\"fp-contract=off\")")
#define PM_EXACT_FLOAT_END _Pragma("GCC pop_options")
#elif defined(_MSC_VER) && defined(_M_ARM64)
#define PM_EXACT_FLOAT_BEGIN __pragma(fp_contract(off))
#define PM_EXACT_FLOAT_END
#else
#define PM_EXACT_FLOAT_BEGIN
#define PM_EXACT_FLOAT_END
#endif
