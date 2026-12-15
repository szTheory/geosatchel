#include "pocket.h"

static unsigned word(const uint8_t *vram, unsigned offset)
{
    return vram[offset] | (unsigned)vram[offset + 1] << 8;
}

static unsigned tile_pixel(const uint8_t *vram, unsigned attribute, unsigned x, unsigned y)
{
    if (attribute & 0x8000)
        x ^= 7;
    if (attribute & 0x4000)
        y ^= 7;
    unsigned row = word(vram, 0x2000 + (attribute & 0x1ff) * 16 + y * 2);
    return (row >> (14 - x * 2)) & 3;
}

static unsigned compatibility_color(const uint8_t *vram, unsigned group,
                                    unsigned attribute, unsigned pixel)
{
    /* Each layer has two four-entry lookup tables and two eight-color palettes. */
    unsigned table = group * 8 + ((attribute & 0x2000) ? 4u : 0u);
    return 0xc0 + 2 * table + (vram[0x100 + table + pixel] & 7u);
}

static void plane(const uint8_t *vram, unsigned *colors, unsigned layer, unsigned line,
                  bool compatibility)
{
    unsigned y = (vram[0x33 + layer * 2] + line) & 255;
    unsigned map = 0x1000 + 0x800 * layer + 64 * (y / 8);
    for (unsigned x = 0; x < GS_WIDTH; ++x) {
        unsigned sx = (vram[0x32 + layer * 2] + x) & 255;
        unsigned attribute = word(vram, map + 2 * (sx / 8));
        unsigned pixel = tile_pixel(vram, attribute, sx & 7, y & 7);
        if (pixel)
            colors[x] = compatibility ? compatibility_color(vram, layer + 1, attribute, pixel) :
                        0x40 + 0x40 * layer + ((attribute >> 9) & 15) * 4 + pixel;
    }
}

static void sprites(const uint8_t *vram, unsigned *colors, unsigned priority, unsigned line,
                    bool compatibility)
{
    uint8_t x = 0, y = 0;
    unsigned coordinates[64];
    for (unsigned i = 0; i < 64; ++i) {
        unsigned offset = 0x800 + 4 * i;
        unsigned attribute = word(vram, offset);
        x = (uint8_t)((attribute & 0x400 ? x : 0) + vram[offset + 2]);
        y = (uint8_t)((attribute & 0x200 ? y : 0) + vram[offset + 3]);
        coordinates[i] = (uint8_t)(x + vram[0x20]) |
                          (unsigned)(uint8_t)(y + vram[0x21]) << 8;
    }
    for (unsigned i = 64; i-- > 0;) {
        unsigned attribute = word(vram, 0x800 + 4 * i);
        unsigned dy = (line - (coordinates[i] >> 8)) & 255;
        if (((attribute >> 11) & 3) != priority || dy >= 8)
            continue;
        for (unsigned dx = 0; dx < 8; ++dx) {
            unsigned sx = (coordinates[i] + dx) & 255;
            unsigned pixel = tile_pixel(vram, attribute, dx, dy);
            if (sx < GS_WIDTH && pixel)
                colors[sx] = compatibility ? compatibility_color(vram, 0, attribute, pixel) :
                             (vram[0xc00 + i] & 15u) * 4 + pixel;
        }
    }
}

void gs_draw_line(gs_machine *machine, unsigned line)
{
    const uint8_t *vram = machine->run.video;
    unsigned colors[GS_WIDTH];
    unsigned background = 0xf0u;
    if ((vram[0x118] & 0xc0) == 0x80)
        background += vram[0x118] & 7u;
    for (unsigned x = 0; x < GS_WIDTH; ++x)
        colors[x] = background;
    unsigned front = (vram[0x30] & 0x80) ? 1u : 0u;
    bool compatibility = (vram[0x7e2] & 0x80) != 0;
    sprites(vram, colors, 1, line, compatibility);
    plane(vram, colors, front ^ 1u, line, compatibility);
    sprites(vram, colors, 2, line, compatibility);
    plane(vram, colors, front, line, compatibility);
    sprites(vram, colors, 3, line, compatibility);

    uint8_t *rgb = machine->run.pixels + 3 * line * GS_WIDTH;
    for (unsigned x = 0; x < GS_WIDTH; ++x) {
        unsigned color = colors[x];
        if (line < vram[3] || line >= (unsigned)vram[3] + vram[5] ||
            x < vram[2] || x >= (unsigned)vram[2] + vram[4])
            color = 0xf8u + (vram[0x12] & 7u);
        unsigned packed = word(vram, 0x200 + 2 * color);
        for (unsigned channel = 0; channel < 3; ++channel)
            rgb[3 * x + channel] = (uint8_t)(((packed >> (4 * channel)) & 15) * 17);
    }
}
