#include "crc16.h"

/*
 * CRC-16-CCITT-FALSE:
 *   poly   = 0x1021
 *   init   = 0xFFFF
 *   refIn  = false
 *   refOut = false
 *   xorOut = 0x0000
 * Check value: crc16_ccitt("123456789", 9) == 0x29B1
 */
uint16_t crc16_ccitt(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFU;
    size_t i;

    if (data == NULL || len == 0U) {
        return 0xFFFFU;
    }

    for (i = 0U; i < len; ++i) {
        uint8_t bit;
        crc ^= (uint16_t)((uint16_t)data[i] << 8);
        for (bit = 0U; bit < 8U; ++bit) {
            if ((crc & 0x8000U) != 0U) {
                crc = (uint16_t)(((uint16_t)(crc << 1)) ^ 0x1021U);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }

    return crc;
}
