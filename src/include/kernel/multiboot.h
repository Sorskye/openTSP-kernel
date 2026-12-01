#ifndef MULTIBOOT_H
#define MULTIBOOT_H

#include "types.h"

#define MULTIBOOT2_BOOTLOADER_MAGIC 0x36D76289

#define MULTIBOOT_TAG_END                 0
#define MULTIBOOT_TAG_CMDLINE             1
#define MULTIBOOT_TAG_MODULE              3
#define MULTIBOOT_TAG_MEMORY_MAP          6
#define MULTIBOOT_TAG_FRAMEBUFFER          8

#define MULTIBOOT_MEMORY_AVAILABLE        1


static const char *memory_type_names[] = {
    [1] = "Available",
    [2] = "Reserved",
    [3] = "ACPI Reclaimable",
    [4] = "ACPI NVS",
    [5] = "Bad RAM",
};

struct multiboot_info {
    uint32_t total_size;
    uint32_t reserved;
} __attribute__((packed));

struct multiboot_tag {
    uint32_t type;
    uint32_t size;
} __attribute__((packed));

struct multiboot_tag_module {
    uint32_t type;
    uint32_t size;
    uint32_t mod_start;
    uint32_t mod_end;
    char string[];
} __attribute__((packed));

struct multiboot_mmap_entry {
    uint64_t addr;
    uint64_t len;
    uint32_t type;
    uint32_t reserved;
} __attribute__((packed));

struct multiboot_tag_mmap {
    uint32_t type;
    uint32_t size;
    uint32_t entry_size;
    uint32_t entry_version;
    uint8_t entries[];
} __attribute__((packed));

struct multiboot_color_info {
    uint8_t red_field_position;
    uint8_t red_mask_size;
    uint8_t green_field_position;
    uint8_t green_mask_size;
    uint8_t blue_field_position;
    uint8_t blue_mask_size;
} __attribute__((packed));

struct multiboot_tag_framebuffer {
    uint32_t type;
    uint32_t size;
    uint64_t addr;
    uint32_t pitch;
    uint32_t width;
    uint32_t height;
    uint8_t bpp;
    uint8_t framebuffer_type;
    uint16_t reserved;
    union {
        struct {
            uint32_t palette_addr;
            uint16_t palette_num_colors;
        } __attribute__((packed)) indexed;
        struct multiboot_color_info rgb;
    } color_info;
} __attribute__((packed));

static inline struct multiboot_tag *multiboot_find_tag(
    const struct multiboot_info *info,
    uint32_t type)
{
    if (!info || info->total_size < sizeof(*info) + sizeof(struct multiboot_tag))
        return NULL;

    uintptr_t current = (uintptr_t)info + sizeof(*info);
    uintptr_t end = (uintptr_t)info + info->total_size;
    if (end < current)
        return NULL;

    while (current <= end - sizeof(struct multiboot_tag)) {
        struct multiboot_tag *tag = (struct multiboot_tag *)current;
        if (tag->size < sizeof(*tag) || tag->size > end - current)
            return NULL;
        if (tag->type == type)
            return tag;
        if (tag->type == MULTIBOOT_TAG_END)
            return NULL;

        uintptr_t next = (current + tag->size + 7) & ~(uintptr_t)7;
        if (next <= current || next > end)
            return NULL;
        current = next;
    }

    return NULL;
}

static inline struct multiboot_tag *multiboot_next_tag(struct multiboot_tag *tag)
{
    return (struct multiboot_tag *)(((uintptr_t)tag + tag->size + 7) & ~(uintptr_t)7);
}

#endif