#pragma once
#include <stdio.h>
#include <string.h>
#include <stdint.h>
static int t_fails, t_checks;
#define CHECK(c) do { t_checks++; if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); t_fails++; } } while (0)
#define CHECK_EQ(a, b) do { long long _a = (long long)(a), _b = (long long)(b); t_checks++; \
	if (_a != _b) { printf("FAIL %s:%d %s == %s (%lld != %lld)\n", __FILE__, __LINE__, #a, #b, _a, _b); t_fails++; } } while (0)
#define T_END(name) do { printf("%s: %d checks, %d failed\n", name, t_checks, t_fails); return t_fails != 0; } while (0)
static inline void unhex(const char *s, uint8_t *o) { for (; s[0] && s[1]; s += 2) { unsigned v; sscanf(s, "%2x", &v); *o++ = (uint8_t)v; } }
