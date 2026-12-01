#include "psf.h"

#include "video.h"
#include "framebuffer.h"
#include "serial.h"
#include "string.h"
#include "vfs.h"
#include "vmm.h"

// PC screen font

int load_psf1_font(psf_font_t *font, const char *path) {
    
    void *data;
    size_t size;

    struct file *file = vfs_open(path, 0);
    if (!file || !file->inode) {
        serial_print("[PSF] (ERROR) font file could not be opened\n");
        return 0;
    }

    data = kmalloc(file->inode->size);
    if (!data) {
        serial_print("[PSF] (ERROR) font buffer allocation failed\n");
        vfs_close(file);
        return 0;
    }

    size = vfs_read(file, data, file->inode->size);

    if (size < sizeof(psf1_header_t)) {
        serial_print("[PSF] (ERROR) psf size less then expected (siz: %d exp: %d)\n", size, sizeof(psf1_header_t));
        vfs_close(file);
        return 0;
    }

    psf1_header_t *hdr = (psf1_header_t *)data;

    if (hdr->magic[0] != PSF1_MAGIC0 || hdr->magic[1] != PSF1_MAGIC1) {
        serial_print("[PSF] (ERROR) invalid font header");
        vfs_close(file);
        return 0;
    }

    uint32_t glyphs = (hdr->mode & 0x01) ? 512 : 256;
    uint32_t bytes_per_glyph = hdr->charsize;
    uint32_t needed = sizeof(psf1_header_t) + glyphs * bytes_per_glyph;

    if (size < needed) {
        serial_print("[PSF] (ERROR) size too small for font");
        vfs_close(file);
        return 0;
    }

    font->width = 8;
    font->height = hdr->charsize;
    font->num_glyphs = glyphs;
    font->glyphs = (uint8_t *)data + sizeof(psf1_header_t);

    vfs_close(file);

    return 1;
}

void draw_psf1_char_scaled(struct image img, psf_font_t *font, int x, int y,
                           uint8_t c, uint32_t scale_x, uint32_t scale_y,
                           struct color_rgba color)
{
    if (!img.addr || !font || !font->glyphs || font->width != 8 || !font->height ||
        !font->num_glyphs || !scale_x || !scale_y)
        return;

    if (c >= font->num_glyphs) {
        c = ('?' < font->num_glyphs) ? '?' : 0;
    }

    const uint8_t *glyph = font->glyphs + (size_t)c * font->height;

    for (uint32_t row = 0; row < font->height; row++) {
        uint8_t bits = glyph[row];

        for (uint32_t col = 0; col < 8; col++) {
            if (!(bits & (0x80 >> col)))
                continue;

            int64_t left = (int64_t)x + (int64_t)col * scale_x;
            int64_t top = (int64_t)y + (int64_t)row * scale_y;
            int64_t right = left + scale_x;
            int64_t bottom = top + scale_y;

            if (left < 0) left = 0;
            if (top < 0) top = 0;
            if (right > img.width) right = img.width;
            if (bottom > img.height) bottom = img.height;

            for (int64_t py = top; py < bottom; py++) {
                for (int64_t px = left; px < right; px++) {
                    image_put_pixel(&img, (uint32_t)px, (uint32_t)py, color);
                }
            }
        }
    }
}

void draw_psf1_char(struct image img, psf_font_t *font, int x, int y,
                    uint8_t c, struct color_rgba color)
{
    draw_psf1_char_scaled(img, font, x, y, c, 1, 1, color);
}