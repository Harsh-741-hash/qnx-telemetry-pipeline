#ifndef PORTABLE_THERMAL_PARSER_H
#define PORTABLE_THERMAL_PARSER_H

#include <stdint.h>

int thermal_parse_str(const char *str,
                      int32_t *out_temp_mc,
                      int16_t *out_temp_cc);

#endif /* PORTABLE_THERMAL_PARSER_H */
