#pragma once

// Included before every file of the SDK (-include), for what only Microsoft's compiler and library have.

#ifndef _WIN32

#ifndef __declspec
#define __declspec(x) __attribute__((visibility("default"))) // only used for dllexport
#endif

#include <alloca.h>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <mutex>
#include <new>

#define _countof(array) (int(std::size(array))) // compared with an int
#define UNREFERENCED_PARAMETER(x) ((void) (x))
#define _TRUNCATE (size_t(-1))
#define swprintf_s swprintf

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wliteral-suffix"
constexpr uint64_t operator""ui64(unsigned long long value) { return value; }
#pragma GCC diagnostic pop

template <size_t N> inline void wcscpy_s(wchar_t (&to)[N], const wchar_t* from)
{
    size_t i = 0;
    for (; from && i + 1 < N && from[i]; i++)
        to[i] = from[i];
    to[i] = 0;
}

inline void strncpy_s(char* to, size_t size, const char* from, size_t)
{
    std::snprintf(to, size, "%s", from);
}

#endif
