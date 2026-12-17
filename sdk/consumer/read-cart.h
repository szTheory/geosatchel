#ifndef GS_READ_CART_H
#define GS_READ_CART_H

#include <stdio.h>
#include <stdlib.h>

static unsigned char *read_cart(const char *path, size_t capacity, size_t *size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    unsigned char *cart = malloc(capacity);
    if (!cart) {
        fclose(file);
        return NULL;
    }
    *size = fread(cart, 1, capacity, file);
    int failed = ferror(file);
    fclose(file);
    if (failed) {
        free(cart);
        return NULL;
    }
    return cart;
}
#endif
