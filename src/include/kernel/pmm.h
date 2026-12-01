#pragma once

#ifndef PMM_H
#define PMM_H

#include "types.h"
#include "multiboot.h"
struct memory_entry{
    uint32_t addr;
    uint32_t len;
};


typedef struct {
    uint64_t start;   // inclusive
    uint64_t end;     // exclusive
} phys_range_t;

typedef struct {
    uint32_t start;
    uint32_t current;
    uint32_t end;
    uint32_t max;
} kernel_heap_t;



typedef struct memory_block {
    uint32_t len;              // total block size including header
    struct memory_block* next; // unused for now, kept for compatibility
} memory_block_t;

typedef struct memory_region{
    uint32_t addr;
    uint32_t len;
}memory_region_t;

typedef struct pmm_reserved_region{
    uint32_t addr;
    uint32_t len;
    struct pmm_reserved_region *next;
    struct pmm_reserved_region *tail;
}pmm_reserved_region_t;



#define MINIMUM_BOOTSTRAP_PAGE_TABLES 2 // (8 MiB)
#define EXPECTED_PAGE_TABLES 16 // (64 MiB)

#define MEM_USABLE          1 // multiboot

#define MAX_PHYS_MEM        UINT32_MAX
#define MAX_PHYS_PAGES      (MAX_PHYS_MEM / PAGE_SIZE)


 
#define USED_FLAG 0x1
#define ALIGN4(x) (((x) + 3) & ~3U)
#define ALIGN_PAGE(x) (((x) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1))


#define PDE_INDEX(v) (((v) >> 22) & 0x3FF) 
#define PTE_INDEX(v) (((v) >> 12) & 0x3FF)


extern uint32_t bootstrap_page_directory[1024];
extern uint8_t bootstrap_page_directory_start;
extern uint8_t bootstrap_page_directory_end;
extern uint8_t bootstrap_page_tables_start;
extern uint8_t bootstrap_page_tables_end; 

extern uint8_t __kernel_start[];
extern uint8_t __kernel_end[];
extern uint8_t __kernel_phys_start[];
extern uint8_t __kernel_phys_end[];
extern uint32_t stack_bottom[];
extern uint32_t stack_top[];

static inline void invlpg(void *addr);
static inline void flush_tlb(void);

// ---- methods

// Initializes the physical memory manager and sets up the free/used page bitmap
void pmm_init(struct multiboot_info* mbinfo);

// ---- API

// returns address of allocated page, returns 0 if out of memory
uint32_t* phys_alloc_page(void);

// returns last address of physical memory
uint64_t get_pmm_end_address();



uint32_t GetKernelPhysicalEnd();

uint32_t GetStackEnd();

uint32_t GetBootstrapPDEnd();

// returns area of free memory for the bootstrap allocator
memory_region_t get_bootstrap_memory();


// free a physical page
void phys_free_page(uint32_t addr);

static inline void invlpg(void *addr);
static inline void flush_tlb(void);

#endif