//////////////////////////////////////////////////////////////////////////////////////////////////
// DebugHelpers
// Purpose: assertions and exception handling that compile away or adapt per platform, so the
// same source builds for targets that do and do not support exceptions.
//////////////////////////////////////////////////////////////////////////////////////////////////
#pragma once

#include <iostream>

////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Exception handling that can be compiled out.
//
// Without exceptions every one of these expands to nothing, including the body of a CATCH_* block, and
// anything that would have thrown terminates instead. Never put required logic (a fallback path, a cleanup,
// an error assignment) inside a CATCH_* block. Prefer error-code APIs where one exists.

#if defined(Z_NO_EXCEPTIONS) || (!defined(__cpp_exceptions) && !defined(_CPPUNWIND) && !defined(__EXCEPTIONS))
    #define TRY_ALL
    #define CATCH_ALL
    #define CATCH_ALL_RETURN_FALSE
    #define CATCH_E(exp)
    #define CATCH_TYPE(type, exp)
#else
    #define TRY_ALL try
    #define CATCH_ALL catch (...) { }
    #define CATCH_ALL_RETURN_FALSE catch (...) { return false; }
    #define CATCH_E(exp) catch (const std::exception& e) { exp }         // 'e' is in scope inside exp
    #define CATCH_TYPE(type, exp) catch (type) { exp }                   // note: the exception is unnamed
#endif


////////////////////////////////////////////////////////////////////////////////////////////////////////////////////////
// Assertions
//
// ASSERT and ASSERT_MSG report to stderr and break into the debugger. Both compile to nothing outside
// _DEBUG, so never put a side effect inside one.

#if defined(_MSC_VER)
    #include <intrin.h>
    #define DEBUG_BREAK() __debugbreak()
#elif defined(__clang__) || defined(__GNUC__)
    #define DEBUG_BREAK() __builtin_trap()
#else
    #include <csignal>
    #define DEBUG_BREAK() raise(SIGTRAP)
#endif

#ifdef _DEBUG

#ifdef _UNICODE
    #define ASSERT(expr) \
        do { \
            if (!(expr)) { \
                std::wcerr << L"ASSERT FAILED: " << L#expr \
                           << L"\n  " << __FILE__ << L":" << __LINE__ << L"\n"; \
                DEBUG_BREAK(); \
            } \
        } while (0)
    #else
        #define ASSERT(expr) \
                do { \
                    if (!(expr)) { \
                        std::cerr << "ASSERT FAILED: " << #expr \
                                   << "\n  " << __FILE__ << ":" << __LINE__ << "\n"; \
                        DEBUG_BREAK(); \
                    } \
                } while (0)
    #endif


#else
#define ASSERT(expr) ((void)0)
#endif








#ifdef _DEBUG

#ifdef _UNICODE
    #define ASSERT_MSG(expr, msg) \
        do { \
            if (!(expr)) { \
                std::wcerr << L"ASSERT FAILED: " << msg \
                           << L"\n  " << __FILE__ << L":" << __LINE__ << L"\n"; \
                DEBUG_BREAK(); \
            } \
        } while (0)
    #else
        #define ASSERT_MSG(expr, msg) \
                do { \
                    if (!(expr)) { \
                        std::cerr << "ASSERT FAILED: " << msg \
                                   << "\n  " << __FILE__ << ":" << __LINE__ << "\n"; \
                        DEBUG_BREAK(); \
                    } \
                } while (0)
    #endif


#else
#define ASSERT_MSG(expr, msg) ((void)0)
#endif