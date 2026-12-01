#include "types.h"
#include "stdio.h"
#include "string.h"
#include "pmm.h"
#include "vmm.h"
#include "assert.h"

#include "serial.h"


#include "string.h"
#include "debug.h"

#define MAX_RESERVED_REGIONS 64
pmm_reserved_region_t reserved_list[MAX_RESERVED_REGIONS];
uint32_t reserved_region_count = 0;

memory_region_t bootstrap_memory_region = {0};

static uint8_t phys_bitmap[MAX_PHYS_PAGES/8];
static uint32_t total_phys_pages = 0;
static uint32_t free_phys_pages = 0;

uint64_t pmm_end_address = 0;



uint32_t bootstrap_page_table_count = 0;




// ---- align
static inline uint32_t align_up(uint32_t value, uint32_t align) {
    return (value + align - 1) & ~(align - 1);
}


// ---- bootstrap
void validate_bootstrap_page_directory(void) {

    serial_print("[PMM] Validating bootstrap page directory: ");
    if ((uintptr_t)&bootstrap_page_directory_start % PAGE_SIZE != 0) {
        KeBugCheck(0, "BOOTSTRAP_PAGE_DIRECTORY_NOT_ALIGNED", 0);
    }
    if ((uintptr_t)&bootstrap_page_directory_end - (uintptr_t)&bootstrap_page_directory_start != PAGE_SIZE) {
        KeBugCheck(0, "BOOTSTRAP_PAGE_DIRECTORY_SIZE_INVALID", 0);
    }

    serial_print("OK\n");
    return;
}

void validate_bootstrap_memory_values(){

    serial_print("[PMM] Validating bootstrap memory values: ");

    if(MAX_PHYS_MEM == 0){
        KeBugCheck(0, "DEV_SET_VALUE_INVALID : MAX_PHYS_MEM_ZERO", 0);
    }
    if(MAX_PHYS_PAGES == 0){
        KeBugCheck(0, "DEV_SET_VALUE_INVALID : MAX_PHYS_PAGES_ZERO", 0);
    }

    uint32_t expected_page_directory_size = 4096;
    uint32_t expected_page_table_size =  EXPECTED_PAGE_TABLES * PAGE_SIZE;

    uint32_t page_directory_size = (uintptr_t)&bootstrap_page_directory_end - (uintptr_t)&bootstrap_page_directory_start;
    uint32_t page_table_size = (uintptr_t)&bootstrap_page_tables_end - (uintptr_t)&bootstrap_page_tables_start;
    uint32_t page_table_count = page_table_size / PAGE_SIZE;

    if(page_table_count != EXPECTED_PAGE_TABLES) {
        serial_print("[PMM] bootstrap page table count: %d, expected: %d\n", page_table_count, EXPECTED_PAGE_TABLES);
        KeBugCheck(0, "BOOTSTRAP_PAGE_TABLE_COUNT_NOT_EQUAL_TO_EXPECTED", 0);
    }
    // set global variable after validation
    bootstrap_page_table_count = page_table_count;

    if(page_directory_size != expected_page_directory_size) {
        serial_print("[PMM] bootstrap page directory size: %d, expected: %d\n", page_directory_size, expected_page_directory_size);
        KeBugCheck(0, "BOOTSTRAP_PAGE_DIRECTORY_SIZE_MISMATCH", 0);
    }

    if(page_table_size != expected_page_table_size) {
        serial_print("[PMM] bootstrap page table size: %d, expected: %d\n", page_table_size, expected_page_table_size);
        KeBugCheck(0, "BOOTSTRAP_PAGE_TABLE_SIZE_MISMATCH", 0);
    }

    if (bootstrap_page_table_count == 0) {
        serial_print("[PMM] bootstrap page table count: %d\n", bootstrap_page_table_count);
        KeBugCheck(0, "BOOTSTRAP_PAGE_TABLE_COUNT_ZERO", 0);
    }
    if (bootstrap_page_table_count < MINIMUM_BOOTSTRAP_PAGE_TABLES) {
        KeBugCheck(0, "BOOTSTRAP_PAGE_TABLE_COUNT_TOO_LOW", 0);
    }
    
    serial_print("OK\n");
}

// ---- API


uint64_t get_pmm_end_address(){
    return pmm_end_address;
}

memory_region_t get_bootstrap_memory(){
    return bootstrap_memory_region;
}





// ---- bitmap

// (mark as used)
static inline void bitmap_set(uint32_t page) {
    phys_bitmap[page / 8] |= (1 << (page % 8));
}

// (mark as free)
static inline void bitmap_clear(uint32_t page) {
    phys_bitmap[page / 8] &= ~(1 << (page % 8));
}

// returns 1 (used) or 0 (free)
static inline int bitmap_test(uint32_t page) {
    return phys_bitmap[page / 8] & (1 << (page % 8));
}


// ---- pages

// mark all physical pages as used
static void phys_mark_all_used(void) {
    for (uint32_t i = 0; i < sizeof(phys_bitmap); i++) {
        phys_bitmap[i] = 0xFF;
    }
    total_phys_pages = MAX_PHYS_PAGES;
    free_phys_pages = 0;
}

uint32_t* phys_alloc_page(void) {
    for (uint32_t page = 1; page < MAX_PHYS_PAGES; page++) {
        if (!bitmap_test(page)) {
            bitmap_set(page);
            free_phys_pages--;
            return (uint32_t *)(uintptr_t)(page * PAGE_SIZE);
        }
    }
    serial_print("phys_alloc_page: out of memory\n");
    return 0; // out of memory
}

void phys_free_page(uint32_t addr) {
    uint32_t page = addr / PAGE_SIZE;
    if (page >= MAX_PHYS_PAGES)
        return;

    if (bitmap_test(page)) {
        bitmap_clear(page);
        free_phys_pages++;
    }
}


// reserves a range of physical pages as used
void reserve_physical_range(uint32_t start, uint32_t end) {
    if (end > MAX_PHYS_MEM)
        end = MAX_PHYS_MEM;
    if (end <= start)
        return;

    uint32_t start_page = start / PAGE_SIZE;
    uint32_t end_page = (uint32_t)(((uint64_t)end + PAGE_SIZE - 1) / PAGE_SIZE);

    for (uint32_t page = start_page; page < end_page && page < MAX_PHYS_PAGES; page++) {
        if (!bitmap_test(page)) {
            bitmap_set(page);
            free_phys_pages--;
        }
    }
}

// return size of kernel image
uint32_t GetKernelPhysicalEnd(){
    return (uint32_t)&__kernel_phys_end;
}

// return size of stack
uint32_t GetStackEnd(){
    return (uint32_t)&stack_top;
}

// return the size of the bootstrap page directory
uint32_t GetBootstrapPDEnd(){
    return (uint32_t)&bootstrap_page_tables_end;
}

// put reserved memory based on bootstrap info inside list & prepare bitmap for heap
void reserve_kernel_memory() {

    // Reserve first page (null pointer protection / BIOS structures safety)
    reserve_physical_range(0x00000000, 0x00001000);

    // Reserve kernel image
    reserve_physical_range((uint32_t)&__kernel_phys_start, (uint32_t)&__kernel_phys_end);
    serial_print("[PMM] kernel physical range 0x%x > 0x%x\n", __kernel_phys_start, __kernel_phys_end);

    // Reserve kernel stack
    reserve_physical_range((uint32_t)&stack_bottom, (uint32_t)&stack_top);
    

    // Reserve bootstrap paging structures 
    reserve_physical_range((uint32_t)&bootstrap_page_directory_start, (uint32_t)&bootstrap_page_directory_end);
    reserve_physical_range((uint32_t)&bootstrap_page_tables_start, (uint32_t)&bootstrap_page_tables_end);
}

// put reserved memory from multiboot info inside list & prepare bitmap for heap
void reserve_multiboot_memory(struct multiboot_info* mbi)
{
    

    struct multiboot_tag_mmap *mmap =
        (struct multiboot_tag_mmap *)multiboot_find_tag(mbi, MULTIBOOT_TAG_MEMORY_MAP);
    if (!mmap || mmap->size < sizeof(*mmap) ||
        mmap->entry_size < sizeof(struct multiboot_mmap_entry)) {
        KeBugCheck(0, "MULTIBOOT2_MEMORY_MAP_MISSING_OR_INVALID", 0);
    }

    uint32_t mmap_entries_size = mmap->size - sizeof(*mmap);
    uint32_t mmap_entry_count = mmap_entries_size / mmap->entry_size;
    if (mmap_entries_size % mmap->entry_size != 0 || mmap_entry_count == 0) {
        KeBugCheck(0, "MULTIBOOT2_MEMORY_MAP_SIZE_INVALID", 0);
    }

    // Mark everything used by default
    phys_mark_all_used();

    serial_print("[PMM] Parsing Memory Map Entries (%d)\n",mmap_entry_count);
    
    // Free usable RAM regions
    uint64_t max_physical_end = 0;
    uint64_t max_managed_address = (uint64_t)MAX_PHYS_PAGES * PAGE_SIZE;
    for (uint32_t i = 0; i < mmap_entry_count; i++) {
        
        serial_print("[PMM] entry #%d ",i);

        struct multiboot_mmap_entry *entry = (struct multiboot_mmap_entry *)
            (mmap->entries + i * mmap->entry_size);
        uint64_t entry_end = entry->addr + entry->len;
        if (entry_end < entry->addr) {
            serial_print("(ERROR) mmap entry %d has an invalid address range\n", i);
            continue;
        }

        if (entry_end > max_physical_end)
            max_physical_end = entry_end;

        if (entry->type != MULTIBOOT_MEMORY_AVAILABLE) {
            char *type = memory_type_names[entry->type];
            serial_print("(WARNING) mmap entry %d not usable (%s)\n", i, type);
            continue;
        }

        uint64_t region_start = entry->addr;
        uint64_t region_end = entry_end;
        if (region_start < 0x100000)
            region_start = 0x100000;
        if (region_start >= max_managed_address) {
            serial_print("(ERROR) mmap entry %d addres above 32bit limit (%llu Mib)\n", i, region_start / (1024*1024));
            continue;
        }
        if (region_end > max_managed_address) {
            serial_print("(WARNING) mmap entry %d end region clamped to 32bit limit \n", i);
            region_end = max_managed_address;
        }
        if (region_end <= region_start){
            serial_print("(ERROR) mmap entry %d end address lower or equal than start address\n", i);
            continue;
        }

        if (bootstrap_memory_region.len == 0) {
            bootstrap_memory_region.addr = (uint32_t)region_start;
            bootstrap_memory_region.len = (uint32_t)(region_end - region_start);
        }

        uint32_t mem_avail = (uint32_t)(region_end - region_start) / (1024 * 1024);
        serial_print("available | Usable Memory Region: 0x%llx - 0x%llx (%d MiB)\n",region_start, region_end, mem_avail);
        ASSERT(mem_avail > 0);

        uint32_t start_page = (region_start + PAGE_SIZE - 1) / PAGE_SIZE;
        uint32_t end_page   = region_end / PAGE_SIZE;

        for (uint32_t page = start_page; page < end_page && page < MAX_PHYS_PAGES; page++) {
            if (bitmap_test(page)) {
                bitmap_clear(page);
                free_phys_pages++;
            }
        }
    }

    // Mark GRUB modules as used
    uintptr_t info_end = (uintptr_t)mbi + mbi->total_size;
    for (struct multiboot_tag *tag = (struct multiboot_tag *)
             ((uintptr_t)mbi + sizeof(*mbi));
         (uintptr_t)tag < info_end && tag->size >= sizeof(*tag) &&
             tag->size <= info_end - (uintptr_t)tag;
         tag = multiboot_next_tag(tag)) {
        if (tag->type == MULTIBOOT_TAG_END)
            break;
        if (tag->type != MULTIBOOT_TAG_MODULE ||
            tag->size < sizeof(struct multiboot_tag_module))
            continue;

        struct multiboot_tag_module *module = (struct multiboot_tag_module *)tag;
        reserve_physical_range(module->mod_start, module->mod_end);
    }

    struct multiboot_tag_framebuffer *framebuffer = (struct multiboot_tag_framebuffer *)multiboot_find_tag(mbi, MULTIBOOT_TAG_FRAMEBUFFER);
    if (framebuffer && framebuffer->size >= sizeof(*framebuffer)) {
        serial_print("[PMM] multiboot framebuffer address: 0x%llx",framebuffer->addr);
    }
    serial_print("[PMM] Memory map parsing complete. Free physical pages: %u\n", free_phys_pages);
    serial_print("[PMM] Available Memory %d MiB\n", (free_phys_pages * PAGE_SIZE) / (1024 * 1024));

    pmm_end_address = max_physical_end;
     
}



// parses all reserved memory areas and sets up physical page bitmap
void pmm_init(struct multiboot_info* mbinfo) {
    serial_print("[PMM] initializing PMM\n");
    ASSERT(mbinfo);
    // reserved list should use memory_region_t instead of pmm_reserved_region
    serial_print("[PMM] kernel stack bottom - 0x%x, kernel stack top: 0x%x (size: %d Kib)\n",stack_bottom, stack_top, (stack_top - stack_bottom) / 1024);
    // should go together (do the same thing)
    validate_bootstrap_page_directory();
    validate_bootstrap_memory_values();

    
    //fill reserved memory list and set bitmap.
    //TODO: fix TOTAL_PHYS_PAGES value.

    // reserve multiboot reserved
    reserve_multiboot_memory(mbinfo);
    // reserve multiboot structure
    reserve_physical_range((uint32_t)(uintptr_t)mbinfo, (uint32_t)(uintptr_t)mbinfo + mbinfo->total_size);
    // reserve kernel memory
    reserve_kernel_memory();

    return;
}




// flush cr3 to reload page directory and flush TLB
static inline void invlpg(void *addr) {
    __asm__ volatile("invlpg (%0)" : : "r"(addr) : "memory");
    uint32_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    __asm__ volatile("mov %0, %%cr3" : : "r"(cr3));
}

static inline void flush_tlb(void){
    uint32_t cr3;
    asm volatile("mov %%cr3, %0" : "=r"(cr3));
    asm volatile("mov %0, %%cr3" :: "r"(cr3) : "memory");
}
