#include "thermal_parser.h"

#include <stdbool.h>
#include <stddef.h>

static bool is_ascii_space(char c)
{
    return (c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
            c == '\v' || c == '\f');
}

static bool is_ascii_hspace(char c)
{
    return (c == ' ' || c == '\t');
}

static bool is_ascii_alpha(char c)
{
    return ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'));
}

static bool is_ascii_digit(char c)
{
    return (c >= '0' && c <= '9');
}

static bool match_lit(const char *p, const char *lit, size_t *out_len)
{
    size_t i = 0U;
    while (lit[i] != '\0') {
        if ((unsigned char)p[i] != (unsigned char)lit[i]) {
            return false;
        }
        ++i;
    }
    *out_len = i;
    return true;
}

int thermal_parse_str(const char *str,
                      int32_t *out_temp_mc,
                      int16_t *out_temp_cc)
{
    const char *p;
    const char *scan;
    const char *sep = NULL;
    bool neg = false;
    bool has_decimal = false;
    uint64_t int_part = 0ULL;
    uint32_t frac_digits[4] = {0U, 0U, 0U, 0U};
    size_t frac_count = 0U;
    bool unit_is_mc = false;
    bool unit_is_c = false;
    size_t unit_len = 0U;
    int64_t mag_mc;
    int64_t temp_mc;

    if (str == NULL) {
        return -1;
    }

    p = str;
    while (*p != '\0' && is_ascii_space(*p)) {
        ++p;
    }
    if (*p == '\0') {
        return -1;
    }

    /* Check for optional key/label prefix ending at ':' or '=' on first line. */
    for (scan = p; *scan != '\0' && *scan != '\r' && *scan != '\n'; ++scan) {
        if (*scan == ':' || *scan == '=') {
            sep = scan;
            break;
        }
    }

    if (sep != NULL) {
        bool has_alpha = false;
        for (scan = p; scan < sep; ++scan) {
            if (is_ascii_alpha(*scan)) {
                has_alpha = true;
                break;
            }
        }
        if (!has_alpha) {
            return -1;
        }
        p = sep + 1;
        while (*p != '\0' && is_ascii_hspace(*p)) {
            ++p;
        }
    }

    /* Parse optional sign */
    if (*p == '-') {
        neg = true;
        ++p;
    } else if (*p == '+') {
        ++p;
    }

    /* Require at least one integer digit */
    if (!is_ascii_digit(*p)) {
        return -1;
    }

    while (is_ascii_digit(*p)) {
        uint64_t d = (uint64_t)(*p - '0');
        /* Guard against overflow; valid magnitudes never exceed 125000 mC */
        if (int_part > 1000000ULL) {
            return -1;
        }
        int_part = int_part * 10ULL + d;
        ++p;
    }

    /* Optional fractional part */
    if (*p == '.') {
        has_decimal = true;
        ++p;
        if (!is_ascii_digit(*p)) {
            return -1;
        }
        while (is_ascii_digit(*p)) {
            if (frac_count < 4U) {
                frac_digits[frac_count] = (uint32_t)(*p - '0');
            }
            ++frac_count;
            ++p;
        }
    }

    /* Optional horizontal whitespace before unit suffix */
    while (*p != '\0' && is_ascii_hspace(*p)) {
        ++p;
    }

    /* Parse unit suffix */
    if (*p != '\0' && !is_ascii_space(*p)) {
        if (match_lit(p, "degC", &unit_len)) {
            unit_is_c = true;
        } else if ((unsigned char)p[0] == 0xC2U &&
                   (unsigned char)p[1] == 0xB0U &&
                   (p[2] == 'C' || p[2] == 'c')) {
            unit_len = 3U;
            unit_is_c = true;
        } else if (match_lit(p, "'C", &unit_len) ||
                   match_lit(p, "'c", &unit_len)) {
            unit_is_c = true;
        } else if (match_lit(p, "mC", &unit_len) ||
                   match_lit(p, "mc", &unit_len)) {
            unit_is_mc = true;
        } else if (p[0] == 'C' || p[0] == 'c') {
            unit_len = 1U;
            unit_is_c = true;
        } else {
            return -1;
        }
        p += unit_len;
    }

    /* Only trailing whitespace is permitted */
    while (*p != '\0') {
        if (!is_ascii_space(*p)) {
            return -1;
        }
        ++p;
    }

    /* Determine whether value is in mC or degC */
    if (unit_is_mc || (!unit_is_c && !has_decimal && int_part >= 1000ULL)) {
        if (int_part > 200000ULL) {
            return -1;
        }
        mag_mc = (int64_t)int_part;
        if (has_decimal && frac_digits[0] >= 5U) {
            mag_mc += 1;
        }
    } else {
        int64_t frac_mc;
        if (int_part > 200ULL) {
            return -1;
        }
        frac_mc = (int64_t)(frac_digits[0] * 100U +
                            frac_digits[1] * 10U +
                            frac_digits[2]);
        if (frac_digits[3] >= 5U) {
            frac_mc += 1;
        }
        mag_mc = (int64_t)int_part * 1000LL + frac_mc;
    }

    temp_mc = neg ? -mag_mc : mag_mc;

    if (temp_mc < -40000LL || temp_mc > 125000LL) {
        return -1;
    }

    if (out_temp_mc != NULL) {
        *out_temp_mc = (int32_t)temp_mc;
    }
    if (out_temp_cc != NULL) {
        if (temp_mc >= 0LL) {
            *out_temp_cc = (int16_t)((temp_mc + 5LL) / 10LL);
        } else {
            *out_temp_cc = (int16_t)((temp_mc - 5LL) / 10LL);
        }
    }

    return 0;
}
