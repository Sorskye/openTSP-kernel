
#include "types.h"
#include "vmm.h"
#include "framebuffer.h"
#include "serial.h"
#include "lpcspeak.h"
#include "debug.h"


struct framebuffer fb;

void framebuffer_init(const struct multiboot_info* mbinfo)
{
    ASSERT(mbinfo);
    struct multiboot_tag_framebuffer *framebuffer = (struct multiboot_tag_framebuffer *)multiboot_find_tag(mbinfo, MULTIBOOT_TAG_FRAMEBUFFER);
    if (!framebuffer || framebuffer->size < sizeof(*framebuffer)) {
        KeBugCheck(0, "MULTIBOOT2_FRAMEBUFFER_TAG_MISSING_OR_INVALID", 0);
    }

    uint32_t bytes_per_pixel = (framebuffer->bpp + 7) / 8;
    uint64_t minimum_pitch = (uint64_t)framebuffer->width * bytes_per_pixel;
    struct multiboot_color_info *rgb = &framebuffer->color_info.rgb;
    if (framebuffer->framebuffer_type != 1 ||
        (framebuffer->bpp != 15 && framebuffer->bpp != 16 &&
         framebuffer->bpp != 24 && framebuffer->bpp != 32) ||
        framebuffer->width == 0 || framebuffer->height == 0 ||
        framebuffer->pitch < minimum_pitch ||
        rgb->red_mask_size == 0 || rgb->green_mask_size == 0 ||
        rgb->blue_mask_size == 0 ||
        rgb->red_mask_size > 8 || rgb->green_mask_size > 8 ||
        rgb->blue_mask_size > 8 ||
        rgb->red_field_position + rgb->red_mask_size > framebuffer->bpp ||
        rgb->green_field_position + rgb->green_mask_size > framebuffer->bpp ||
        rgb->blue_field_position + rgb->blue_mask_size > framebuffer->bpp) {
        KeBugCheck(0, "MULTIBOOT2_FRAMEBUFFER_FORMAT_UNSUPPORTED", 0);
    }

    serial_print("[FB] initializing framebuffer\n");
    fb.addr = (uint32_t *)(uintptr_t)framebuffer->addr;
    fb.width = framebuffer->width;
    fb.height = framebuffer->height;
    fb.pitch = framebuffer->pitch;

    fb.fmt.bpp = framebuffer->bpp;
    fb.fmt.red_pos = rgb->red_field_position;
    fb.fmt.red_bits = rgb->red_mask_size;
    fb.fmt.green_pos = rgb->green_field_position;
    fb.fmt.green_bits = rgb->green_mask_size;
    fb.fmt.blue_pos = rgb->blue_field_position;
    fb.fmt.blue_bits = rgb->blue_mask_size;

    serial_print("[FB] framebuffer w: %d, h: %d\n",fb.width, fb.height);
    serial_print("[FB] framebuffer initialized\n");
}


// always use: y * pitch + x * bytes_per_pixel
struct framebuffer get_framebuffer()
{
    return fb;
}

// returns reference_framebuffer on failure





uint32_t fb_make_color(struct framebuffer fb, uint8_t r, uint8_t g, uint8_t b)
{
    uint32_t r_max = (1u << fb.fmt.red_bits) - 1;
    uint32_t g_max = (1u << fb.fmt.green_bits) - 1;
    uint32_t b_max = (1u << fb.fmt.blue_bits) - 1;

    uint32_t rp = ((uint32_t)r * r_max) / 255;
    uint32_t gp = ((uint32_t)g * g_max) / 255;
    uint32_t bp = ((uint32_t)b * b_max) / 255;

    return (rp << fb.fmt.red_pos) |
           (gp << fb.fmt.green_pos) |
           (bp << fb.fmt.blue_pos);
}


