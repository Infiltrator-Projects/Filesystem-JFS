/* SPDX-License-Identifier: GPL-3.0-or-later
 * Freestanding byte primitives; no libc, VFS or filesystem-specific driver.
 */
#include <stddef.h>
#include <stdint.h>
void *memcpy(void *restrict destination, const void *restrict source, size_t n)
{
    unsigned char *d = destination;
    const unsigned char *s = source;
    for (size_t i = 0; i < n; ++i)
        d[i] = s[i];
    return destination;
}
void *memset(void *destination, int value, size_t n)
{
    unsigned char *d = destination;
    for (size_t i = 0; i < n; ++i)
        d[i] = (unsigned char)value;
    return destination;
}
