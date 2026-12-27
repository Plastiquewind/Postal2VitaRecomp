/* Text helpers and printf with Microsoft's rules. */
#include "shim.h"
#include <stdio.h>

size_t w_len(const wchar16 *s) { size_t n = 0; while (s[n]) ++n; return n; }

size_t w_narrow(char *to, const wchar16 *from, size_t capacity)
{
    size_t n = 0;
    if (!capacity) return 0;
    for (; from[n] && n + 1 < capacity; ++n) to[n] = from[n] < 256 ? (char)from[n] : '?';
    to[n] = 0;
    return n;
}

size_t w_widen(wchar16 *to, const char *from, size_t capacity)
{
    size_t n = 0;
    if (!capacity) return 0;
    for (; from[n] && n + 1 < capacity; ++n) to[n] = (uint8_t)from[n];
    to[n] = 0;
    return n;
}

static unsigned w_lower(unsigned c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

int w_icompare(const wchar16 *a, const wchar16 *b, size_t limit)
{
    for (; limit; --limit, ++a, ++b) {
        int d = (int)w_lower(*a) - (int)w_lower(*b);
        if (d || !*a) return d;
    }
    return 0;
}

typedef struct { void *to; size_t capacity, length; int wide; } sink;

static void put(sink *s, unsigned c)
{
    if (s->length < s->capacity) {
        if (s->wide) ((wchar16 *)s->to)[s->length] = (wchar16)c;
        else ((char *)s->to)[s->length] = c < 256 ? (char)c : '?';
    }
    ++s->length;
}

static unsigned at(const void *text, size_t i, int wide)
{
    return wide ? ((const wchar16 *)text)[i] : ((const uint8_t *)text)[i];
}

static void put_text(sink *s, const void *text, int wide, int width, int precision, int left)
{
    size_t n = 0;
    while ((precision < 0 || n < (size_t)precision) && at(text, n, wide)) ++n;
    int pad = width > (int)n ? width - (int)n : 0;
    for (; !left && pad; --pad) put(s, ' ');
    for (size_t i = 0; i < n; ++i) put(s, at(text, i, wide));
    for (; pad; --pad) put(s, ' ');
}

static int number_at(const void *format, size_t *i, int wide)
{
    int n = 0;
    for (unsigned c; (c = at(format, *i, wide)) >= '0' && c <= '9'; ++*i) n = n * 10 + (int)c - '0';
    return n;
}

static int format_any(sink *s, const void *format, uint32_t args)
{
    for (size_t i = 0; at(format, i, s->wide);) {
        unsigned c = at(format, i++, s->wide);
        if (c != '%') { put(s, c); continue; }
        char spec[48], text[512];
        int n = 0, left = 0, width = 0, precision = -1, size = 0;     /* size: 2 = 64 bits, 1 = l or w, -1 = h */
        spec[n++] = '%';
        while ((c = at(format, i, s->wide)) == '-' || c == '+' || c == ' ' || c == '#' || c == '0') {
            if (c == '-') left = 1;
            if (n < 8) spec[n++] = (char)c;
            ++i;
        }
        if (c == '*') {
            width = (int)MEM32(args); args += 4; ++i;
            if (width < 0) { left = 1; width = -width; spec[n++] = '-'; }
        } else {
            width = number_at(format, &i, s->wide);
        }
        if (at(format, i, s->wide) == '.') {
            ++i;
            if (at(format, i, s->wide) == '*') { precision = (int)MEM32(args); args += 4; ++i; }
            else precision = number_at(format, &i, s->wide);
        }
        for (;; ++i) {
            c = at(format, i, s->wide);
            if (c == 'h') size = -1;
            else if (c == 'l') size = size == 1 ? 2 : 1;
            else if (c == 'w') size = 1;
            else if (c == 'I' && at(format, i + 1, s->wide) == '6') { size = 2; i += 2; }
            else if (c == 'I' && at(format, i + 1, s->wide) == '3') i += 2;
            else if (c != 'L') break;
        }
        if (!c) break;
        ++i;
        if (c == 's' || c == 'S') {
            int wide = size == 1 ? 1 : size == -1 ? 0 : (c == 's') == s->wide;
            const void *from = (const void *)(uintptr_t)MEM32(args);
            args += 4;
            if (!from) { from = "(null)"; wide = 0; }
            put_text(s, from, wide, width, precision, left);
            continue;
        }
        if (c == 'c' || c == 'C') {
            unsigned one = MEM32(args) & (s->wide || size == 1 ? 0xFFFF : 0xFF);
            args += 4;
            for (int pad = left ? 1 : width; pad > 1; --pad) put(s, ' ');
            put(s, one);
            for (int pad = left ? width : 1; pad > 1; --pad) put(s, ' ');
            continue;
        }
        if (c == 'n') { MEM32(MEM32(args)) = (uint32_t)s->length; args += 4; continue; }
        if (c > 127 || !strchr("diuxXopeEfgGaA", (int)c)) { put(s, c); continue; }
        if (width > 200) width = 200;
        if (precision > 200) precision = 200;
        if (width) n += snprintf(spec + n, sizeof spec - (size_t)n, "%d", width);
        if (precision >= 0) n += snprintf(spec + n, sizeof spec - (size_t)n, ".%d", precision);
        if (strchr("eEfgGaA", (int)c)) {
            double value = MEMD(args);
            args += 8;
            snprintf(spec + n, sizeof spec - (size_t)n, "%c", (char)c);
            snprintf(text, sizeof text, spec, value);
        } else if (c == 'p') {
            snprintf(text, sizeof text, "%08X", (unsigned)MEM32(args));
            args += 4;
        } else if (size == 2) {
            snprintf(spec + n, sizeof spec - (size_t)n, "ll%c", (char)c);
            snprintf(text, sizeof text, spec, (long long)MEM64(args));
            args += 8;
        } else {
            uint32_t value = MEM32(args);
            args += 4;
            if (size == -1) value = c == 'd' || c == 'i' ? (uint32_t)(int16_t)value : (uint16_t)value;
            snprintf(spec + n, sizeof spec - (size_t)n, "%c", (char)c);
            snprintf(text, sizeof text, spec, value);
        }
        for (const char *p = text; *p; ++p) put(s, (uint8_t)*p);
    }
    if (s->length < s->capacity) {
        if (s->wide) ((wchar16 *)s->to)[s->length] = 0; else ((char *)s->to)[s->length] = 0;
    }
    return (int)s->length;
}

int guest_format(char *to, size_t capacity, const char *format, uint32_t arguments)
{
    sink s = {to, capacity, 0, 0};
    return format_any(&s, format, arguments);
}

int guest_wformat(wchar16 *to, size_t capacity, const wchar16 *format, uint32_t arguments)
{
    sink s = {to, capacity, 0, 1};
    return format_any(&s, format, arguments);
}
