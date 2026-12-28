/* base/decimal.h: a decimal number in a text that a program reads, for the C files: with a point, whatever language the player we are loaded into has
   set (C's own atof and printf follow it: where it writes 59,94 they read "59.94" as 59 and write a comma). C++ has logic/number.h. */
#ifndef PUSHMPC_BASE_DECIMAL_H
#define PUSHMPC_BASE_DECIMAL_H
#include <stdio.h>
#include <string.h>

/* the number the text starts with, blanks before it skipped; 0 when there is none. Digits, one point, digits: no exponent */
static inline double pm_decimal(const char* s)
{
    const double ten = 10;
    double v = 0, part = 1;
    int minus, point = 0;
    while (*s == ' ' || (*s >= '\t' && *s <= '\r')) s++;
    minus = *s == '-';
    if (minus || *s == '+') s++;
    for (; (*s >= '0' && *s <= '9') || (*s == '.' && !point); s++) {
        if (*s == '.') { point = 1; continue; }
        v = v * ten + (*s - '0');
        if (point) part *= ten;
    }
    return (minus ? -v : v) / part;
}
/* as snprintf "%.*f"; what that wrote between the digits becomes a point */
static inline int pm_decimal_text(char* to, size_t room, int digits, double v)
{
    const int n = snprintf(to, room, "%.*f", digits, v);
    char *mark = to, *after;
    if (n < 0 || !room) return n;
    mark += strspn(mark, "-0123456789");
    if (mark == to || !*mark) return n;
    after = mark + strcspn(mark, "0123456789");
    *mark = '.';
    memmove(mark + 1, after, strlen(after) + 1);
    return n - (int)(after - mark) + 1;
}
#endif
