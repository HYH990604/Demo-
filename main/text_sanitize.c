#include "text_sanitize.h"

#include <stdint.h>
#include <string.h>

// Encode one code point as UTF-8 into `out`; returns the number of bytes.
static size_t utf8_put(uint32_t cp, char *out)
{
    if (cp <= 0x7F) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp <= 0x7FF) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp <= 0xFFFF) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | ((cp >> 18) & 0x07));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

// Decode the next code point.  Returns 0 at end of string or on malformed
// input (the offending byte is skipped).
static int utf8_next(const char **p, uint32_t *cp)
{
    const unsigned char *s = (const unsigned char *)*p;
    unsigned char c = s[0];
    if (c == 0) {
        return 0;
    }

    if (c < 0x80) {
        *cp = c;
        (*p)++;
        return 1;
    }

    if ((c & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(c & 0x1F) << 6) | (s[1] & 0x3F);
        *p += 2;
        return 1;
    }

    if ((c & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(c & 0x0F) << 12) |
              ((uint32_t)(s[1] & 0x3F) << 6) |
              (s[2] & 0x3F);
        *p += 3;
        return 1;
    }

    if ((c & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 &&
        (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(c & 0x07) << 18) |
              ((uint32_t)(s[1] & 0x3F) << 12) |
              ((uint32_t)(s[2] & 0x3F) << 6) |
              (s[3] & 0x3F);
        *p += 4;
        return 1;
    }

    (*p)++;
    return 0;
}

// Append one ASCII byte, keeping one byte for the terminator.
static void put_ascii(char **out, size_t *left, char c)
{
    if (*left >= 2) {
        *(*out)++ = c;
        (*left)--;
    }
}

// Append one code point, keeping room for the terminator.
static void put_cp(char **out, size_t *left, uint32_t cp)
{
    char tmp[4];
    size_t n = utf8_put(cp, tmp);
    if (n < *left) {
        memcpy(*out, tmp, n);
        *out += n;
        *left -= n;
    }
}

void text_sanitize(const char *src, char *dst, size_t dst_size)
{
    if (dst == NULL || dst_size == 0) {
        return;
    }

    char *out = dst;
    size_t left = dst_size;
    const char *p = src ? src : "";

    while (*p) {
        uint32_t cp = 0;

        if (!utf8_next(&p, &cp)) {
            continue;
        }

        // Degree Celsius / Fahrenheit and the bare degree sign.
        if (cp == 0x2103) {
            const char *s = "摄氏度";
            while (*s) {
                put_ascii(&out, &left, *s++);
            }
            continue;
        }
        if (cp == 0x2109) {
            const char *s = "华氏度";
            while (*s) {
                put_ascii(&out, &left, *s++);
            }
            continue;
        }
        if (cp == 0xB0) {
            const char *s = "度";
            while (*s) {
                put_ascii(&out, &left, *s++);
            }
            continue;
        }

        // Horizontal ellipsis.
        if (cp == 0x2026) {
            put_ascii(&out, &left, '.');
            put_ascii(&out, &left, '.');
            put_ascii(&out, &left, '.');
            continue;
        }

        // Curly single quotes and prime.
        if (cp == 0x2018 || cp == 0x2019 || cp == 0x2032) {
            put_ascii(&out, &left, '\'');
            continue;
        }

        // Curly double quotes and double prime.
        if (cp == 0x201C || cp == 0x201D || cp == 0x2033) {
            put_ascii(&out, &left, '"');
            continue;
        }

        // En/em dashes and the minus sign.
        if (cp == 0x2013 || cp == 0x2014 || cp == 0x2212) {
            put_ascii(&out, &left, '-');
            continue;
        }

        // Middle dot and bullet.
        if (cp == 0xB7 || cp == 0x2022) {
            put_ascii(&out, &left, '.');
            continue;
        }

        if (cp == 0x2192) {
            put_ascii(&out, &left, '-');
            put_ascii(&out, &left, '>');
            continue;
        }
        if (cp == 0x2190) {
            put_ascii(&out, &left, '<');
            put_ascii(&out, &left, '-');
            continue;
        }

        // Invisible separators and variation selectors.
        if (cp == 0xA0 || cp == 0x200B || cp == 0x200C || cp == 0x200D ||
            cp == 0xFE0E || cp == 0xFE0F || cp == 0x20E3) {
            put_ascii(&out, &left, ' ');
            continue;
        }

        if (cp == '\r') {
            continue;
        }

        // Printable ASCII plus tab and newline.
        if (cp == '\t' || cp == '\n' || (cp >= 32 && cp <= 126)) {
            put_cp(&out, &left, cp);
            continue;
        }

        // Full-width ASCII maps back to plain ASCII.
        if (cp >= 0xFF01 && cp <= 0xFF5E) {
            put_cp(&out, &left, cp - 0xFEE0);
            continue;
        }

        // CJK symbols and unified ideographs are kept as-is.
        if ((cp >= 0x3000 && cp <= 0x303F) || (cp >= 0x4E00 && cp <= 0x9FA5)) {
            put_cp(&out, &left, cp);
            continue;
        }

        // Drop emoji, dingbats and regional indicator symbols.
        if ((cp >= 0x1F000 && cp <= 0x1FAFF) || (cp >= 0x2600 && cp <= 0x27BF)) {
            continue;
        }
        if (cp >= 0xFE00 && cp <= 0xFE0F) {
            continue;
        }
        if (cp >= 0x1F1E6 && cp <= 0x1F1FF) {
            continue;
        }

        put_ascii(&out, &left, ' ');
    }

    if (left > 0) {
        *out = '\0';
    } else {
        dst[dst_size - 1] = '\0';
    }
}
