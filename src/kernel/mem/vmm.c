#include "types.h"
#include "stdio.h"
#include "string.h"
#include "pmm.h"
#include "vmm.h"

#include "serial.h"
#include "task.h"
#include "string.h"
#include "debug.h"
#include "main.h"


// kernel heap (available at bootstrap and higher half)
// gets redefined to higher half in vmm_init
vheap_t kheap;
vm_env_t kheap_vm_env;

vm_env_t *master_vm_env = NULL;
static vm_env_t master_vm_env_storage;

#define MAX_VM_ENVS 256
static vm_env_t *user_vm_envs[MAX_VM_ENVS];
static uint32_t user_vm_env_count = 0;

static uint32_t KERNEL_VM_START = 0;
static uint32_t KERNEL_VM_END = 0;

volatile uint32_t supervisor_vm_start = 0xC0000000;
#define BOOT_DATA_VIRT       0xC0800000U
#define BOOT_MODULES_VIRT    0xC1000000U
#define BOOT_FRAMEBUFFER_VIRT 0xC2000000U
#define PHYS_MAP_BASE        0xE0000000U

#define MAX_KERNEL_RESERVED_RANGES 4

typedef struct {
    uint32_t start;
    uint32_t end;
} kernel_reserved_range_t;

static uint32_t physical_map_enabled = 0;
static kernel_reserved_range_t kernel_reserved_ranges[MAX_KERNEL_RESERVED_RANGES];
static uint32_t kernel_reserved_range_count = 0;

extern struct multiboot_info *MBinfo;

static void reserve_kernel_virtual_range(uint32_t start, uint64_t end)
{
    if (end <= start)
        return;

    start &= ~(PAGE_SIZE - 1);
    end = (end + PAGE_SIZE - 1) & ~((uint64_t)PAGE_SIZE - 1);
    if (end > 0x100000000ULL ||
        kernel_reserved_range_count >= MAX_KERNEL_RESERVED_RANGES) {
        KeBugCheck(0, "KERNEL_RESERVED_RANGE_INVALID", 0);
    }

    kernel_reserved_ranges[kernel_reserved_range_count].start = start;
    kernel_reserved_ranges[kernel_reserved_range_count].end = (uint32_t)end;
    kernel_reserved_range_count++;
}

static uint32_t skip_kernel_reserved_ranges(uint32_t start, uint32_t size)
{
    uint64_t candidate = start;
    bool moved;

    do {
        moved = false;
        uint64_t candidate_end = candidate + size;
        for (uint32_t i = 0; i < kernel_reserved_range_count; i++) {
            kernel_reserved_range_t *range = &kernel_reserved_ranges[i];
            if (candidate < range->end && range->start < candidate_end) {
                candidate = range->end;
                moved = true;
                break;
            }
        }
    } while (moved);

    return (uint32_t)candidate;
}

static uint32_t reserved_range_end_at(uint32_t address)
{
    for (uint32_t i = 0; i < kernel_reserved_range_count; i++) {
        kernel_reserved_range_t *range = &kernel_reserved_ranges[i];
        if (address >= range->start && address < range->end)
            return range->end;
    }

    return 0;
}

static void *physical_access(uint32_t phys_addr)
{
    if (physical_map_enabled) {
        return (void *)(uintptr_t)(PHYS_MAP_BASE + phys_addr);
    }
    return (void *)(uintptr_t)phys_addr;
}

static uint32_t physical_address(const void *virtual_addr)
{
    uintptr_t address = (uintptr_t)virtual_addr;
    if (physical_map_enabled)
        address -= PHYS_MAP_BASE;
    return (uint32_t)address;
}

extern void vmm_switch_and_jump(uint32_t* new_cr3, uint32_t higher_half_target, uint32_t new_esp);



//flushed tlb
static inline void invlpg(void *addr) {
    
    __asm__ volatile("invlpg (%0)" : : "r"(addr) : "memory");
    uint32_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    __asm__ volatile("mov %0, %%cr3" : : "r"(cr3));
}

// load pd into cr3
static inline void load_pd(uint32_t phys_addr){
    __asm__ volatile("mov %0, %%cr3" : : "r"(phys_addr) : "memory");
}

static inline uint32_t current_pd_addr(void){
    uint32_t cr3;
    __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3));
    return cr3 & 0xFFFFF000;   // Mask off PWT/PCD/other low bits
}



// allocates a page table at a given pde index
void alloc_page_table(uint32_t *pd_addr, uint32_t pde_index, uint32_t flags) {
    
    uint32_t *phys = phys_alloc_page();

    if (phys == 0) {
        KeBugCheck(5,0,0);
    }

    uintptr_t phys_addr = (uintptr_t)phys;
    if ((phys_addr & 0xFFF) != 0) {
        KeBugCheck(4,0,0);
    }

    memset(physical_access((uint32_t)(uintptr_t)phys), 0, PAGE_SIZE);

    uint32_t pde_flags = PAGE_PRESENT | PAGE_WRITABLE;
    if (flags & PAGE_USER) pde_flags |= PAGE_USER;
    
    pd_addr[pde_index] = (uint32_t)(phys_addr & 0xFFFFF000) | pde_flags;
    
   // serial_print("created PDE[%x] = %x\n", pde_index, pd_addr[pde_index]);
}

// 
void create_page_table_entry(uint32_t *pd_addr, uint32_t pde_index, uint32_t pte_index, uint32_t phys_addr, uint32_t flags) {
    
    
    if ((pd_addr[pde_index] & PAGE_PRESENT) == 0) {
        alloc_page_table(pd_addr, pde_index, flags);
    }

    if (flags & PAGE_USER) {
        pd_addr[pde_index] |= PAGE_USER;
    }

   
    uint32_t *pt = (uint32_t *)physical_access(pd_addr[pde_index] & PAGE_FRAME_MASK);
     
    pt[pte_index] = (phys_addr & PAGE_FRAME_MASK) | (flags & 0xFFF) | PAGE_PRESENT;
      
}


void vm_map_page(vm_env_t *vm_env, uint32_t virt_addr, uint32_t phys_addr, uint32_t flags) {
    if (!vm_env || !vm_env->pd_addr)
        KeBugCheck(0, "VM_MAP_WITHOUT_PAGE_DIRECTORY", 0);
    if (vm_env->priv == USER) {
        if (virt_addr >= supervisor_vm_start || !(flags & PAGE_USER))
            KeBugCheck(0, "INVALID_USER_PAGE_MAPPING", 0);
    } else if (flags & PAGE_USER) {
        KeBugCheck(0, "USER_PAGE_IN_SUPERVISOR_VM", 0);
    }

    uint32_t *pd_addr = vm_env->pd_addr;

   // serial_print("vm_map_page: virt=%x phys=%x flags=%x\n", virt_addr, phys_addr, flags);
    uint32_t pde_index = (virt_addr >> 22) & 0x3FF;
    uint32_t pte_index = (virt_addr >> 12) & 0x3FF;

    create_page_table_entry(pd_addr, pde_index, pte_index, phys_addr, flags);
    
    // always map same page inside boostrap page directory when supervisor does.
    if (vm_env->priv == SUPERVISOR && !physical_map_enabled){
        create_page_table_entry(bootstrap_page_directory, pde_index, pte_index, phys_addr, flags);
    }

    if (vm_env->priv == SUPERVISOR) {
        for (uint32_t i = 0; i < user_vm_env_count; i++) {
            user_vm_envs[i]->pd_addr[pde_index] = pd_addr[pde_index];
        }
    }
}

// allocate a page size in physical memory (bootstrap only!)
uint32_t *alloc_page_dir_bootstrap(void){
     uint32_t *new_pd = phys_alloc_page();

    if (new_pd == 0) {
        KeBugCheck(0, "NO_MEM_FOR_PD_ALLOC", 0);
    }

    // check alignment
    if (((uintptr_t)new_pd & 0xFFF) != 0) {
        KeBugCheck(0, "ALLOCATED_PAGE_DIR_NOT_ALIGNED", 0);
    }

    // zero directory
    memset(physical_access((uint32_t)(uintptr_t)new_pd), 0, PAGE_SIZE);

    return new_pd;
}

// allocate a page size in kernel heap
uint32_t *alloc_page_dir(void)
{
    uint32_t *new_pd_phys = phys_alloc_page();
    if (!new_pd_phys) {
        serial_print("page directory allocation failed ! \n");
        return 0;
    }

    uint32_t *new_pd = (uint32_t *)physical_access((uint32_t)(uintptr_t)new_pd_phys);
    memset(new_pd, 0, PAGE_SIZE);

    // check alignment
    if (((uintptr_t)new_pd & 0xFFF) != 0) {
        KeBugCheck(0, "ALLOCATED_PAGE_DIR_NOT_ALIGNED", 0);
    }

    return new_pd;
}


vm_env_t *getSupervisorVmEnv(){
    
    return master_vm_env;
}

void vm_env_destroy(vm_env_t *vm_env)
{
    if (!vm_env || vm_env == master_vm_env || !vm_env->pd_addr)
        return;

    for (uint32_t i = 0; i < user_vm_env_count; i++) {
        if (user_vm_envs[i] != vm_env)
            continue;
        user_vm_envs[i] = user_vm_envs[--user_vm_env_count];
        break;
    }

    if (vm_env->priv == USER) {
        uint32_t user_pde_limit = supervisor_vm_start >> 22;
        for (uint32_t i = 0; i < user_pde_limit; i++) {
            uint32_t pde = vm_env->pd_addr[i];
            if (!(pde & PAGE_PRESENT))
                continue;

            uint32_t *pt = physical_access(pde & PAGE_FRAME_MASK);
            for (uint32_t j = 0; j < 1024; j++) {
                if (pt[j] & PAGE_PRESENT)
                    phys_free_page(pt[j] & PAGE_FRAME_MASK);
            }
            phys_free_page(pde & PAGE_FRAME_MASK);
        }
    }

    phys_free_page(physical_address(vm_env->pd_addr));
    kfree(vm_env);
}

vm_env_t *vm_env_clone(vm_env_t *parent)
{
    if (!parent || !parent->pd_addr || parent->priv != USER ||
        user_vm_env_count >= MAX_VM_ENVS)
        return NULL;

    vm_env_t *child = kzalloc(sizeof(vm_env_t));
    if (!child)
        return NULL;

    child->pd_addr = alloc_page_dir();
    if (!child->pd_addr) {
        kfree(child);
        return NULL;
    }
    child->priv = parent->priv;
    child->vheap = parent->vheap;

    uint32_t user_pde_limit = supervisor_vm_start >> 22;
    for (uint32_t i = user_pde_limit; i < 1024; i++)
        child->pd_addr[i] = parent->pd_addr[i];

    for (uint32_t i = 0; i < user_pde_limit; i++) {
        uint32_t parent_pde = parent->pd_addr[i];
        if (!(parent_pde & PAGE_PRESENT))
            continue;

        uint32_t *child_pt_phys = phys_alloc_page();
        if (!child_pt_phys)
            goto error;

        uint32_t *parent_pt = physical_access(parent_pde & PAGE_FRAME_MASK);
        uint32_t *child_pt = physical_access((uint32_t)(uintptr_t)child_pt_phys);
        memset(child_pt, 0, PAGE_SIZE);
        child->pd_addr[i] =
            (uint32_t)(uintptr_t)child_pt_phys |
            (parent_pde & ~PAGE_FRAME_MASK);

        for (uint32_t j = 0; j < 1024; j++) {
            uint32_t pte = parent_pt[j];
            if (!(pte & PAGE_PRESENT))
                continue;

            uint32_t *child_page = phys_alloc_page();
            if (!child_page)
                goto error;

            memcpy(physical_access((uint32_t)(uintptr_t)child_page),
                   physical_access(pte & PAGE_FRAME_MASK), PAGE_SIZE);
            child_pt[j] = (uint32_t)(uintptr_t)child_page |
                          (pte & ~PAGE_FRAME_MASK);
        }
    }

    user_vm_envs[user_vm_env_count++] = child;
    return child;

error:
    vm_env_destroy(child);
    return NULL;
}

// allocates a page directory based on the master PD with user priv
vm_env_t *allocUserVmEnv(){
    if (user_vm_env_count >= MAX_VM_ENVS)
        return NULL;

    vm_env_t *new_vm_env = kzalloc(sizeof(vm_env_t));
    if (!new_vm_env)
        return NULL;

    uint32_t *new_pd = alloc_page_dir();
    if (!new_pd) {
        kfree(new_vm_env);
        return NULL;
    }

    new_vm_env->pd_addr = new_pd;
    new_vm_env->priv = USER;

    // Share supervisor mappings without granting user-mode access to them.
    for (uint32_t i = (supervisor_vm_start >> 22); i < 1024; i ++){
        new_pd[i] = master_vm_env->pd_addr[i];
    }

    for (uint32_t page = 0; page < USER_STACK_SIZE / PAGE_SIZE; page++) {
        uint32_t stack_page = USER_STACK_BASE - (page * PAGE_SIZE);
        uint32_t *physical_page = phys_alloc_page();
        if (!physical_page) {
            vm_env_destroy(new_vm_env);
            return NULL;
        }
        vm_map_page(new_vm_env, stack_page, (uint32_t)(uintptr_t)physical_page,
            PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER);
        memset(physical_access((uint32_t)(uintptr_t)physical_page), 0, PAGE_SIZE);

    }

    user_vm_envs[user_vm_env_count++] = new_vm_env;

    return new_vm_env;

}

// Demand-map only faults inside a user's committed heap.
int assignMissingPage(uint32_t fault_address, vm_env_t *vm_env)
{
    if (!vm_env || vm_env->priv != USER ||
        fault_address >= supervisor_vm_start ||
        vm_env->vheap.current > vm_env->vheap.max ||
        fault_address < vm_env->vheap.start ||
        fault_address >= vm_env->vheap.current)
        return -1;

    uint32_t *phys_page = phys_alloc_page();

    if (!phys_page) {
        serial_print("[!!!] failed to alloc physical missing page\n");
        return -1;
    }

    memset(physical_access((uint32_t)(uintptr_t)phys_page), 0, PAGE_SIZE);

    uint32_t flags = PAGE_WRITABLE;

    if (vm_env->priv != SUPERVISOR)
        flags |= PAGE_USER;

    vm_map_page(
        vm_env,
        fault_address & PAGE_FRAME_MASK,
        (uint32_t)phys_page,
        flags
    );

    invlpg((void *)fault_address);

    return 0;
}

void vm_map_region(vm_env_t *vm_env, uint32_t virt, uint32_t phys, uint32_t size, uint32_t flags)
{
    uint32_t offset = virt & (PAGE_SIZE - 1);

    virt -= offset;
    phys -= offset;
    size += offset;

    uint64_t end = (uint64_t)virt + size;

    if (end > 0x100000000ULL)
        KeBugCheck(0, "VIRTUAL_ADDRESS_OVERFLOW", 0);

    uint32_t end_virt = (end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);

    uint32_t pages_to_map = (end_virt - virt) / PAGE_SIZE;

    for (uint32_t v = virt, p = phys; v < end_virt; v += PAGE_SIZE, p += PAGE_SIZE)
    {
        vm_map_page(vm_env, v, p, flags);
    }


}

static uint32_t map_boot_data(vm_env_t *vm_env, uint32_t phys, uint32_t size, uint32_t virt)
{
    uint32_t offset = phys & (PAGE_SIZE - 1);
    uint32_t mapped_virt = virt + offset;

    vm_map_region(vm_env, virt, phys - offset, size + offset, PAGE_PRESENT | PAGE_WRITABLE);


    return mapped_virt;
}

static void map_multiboot_data(vm_env_t *vm_env, struct multiboot_info *mbinfo)
{

    if (((uintptr_t)BOOT_MODULES_VIRT & 0xFFF) != 0){
        KeBugCheck(0, "BOOT MODULE VIRTUAL ADDRESS NOT PAGE ALIGNED\n",0);
    }

    if (mbinfo->total_size < sizeof(*mbinfo) + sizeof(struct multiboot_tag) ||
        mbinfo->total_size > BOOT_MODULES_VIRT - BOOT_DATA_VIRT) {
        KeBugCheck(0, "MULTIBOOT2_INFO_SIZE_INVALID", 0);
    }

    struct multiboot_info *mapped_info = (struct multiboot_info *)(uintptr_t)map_boot_data(vm_env, (uint32_t)(uintptr_t)mbinfo, mbinfo->total_size, BOOT_DATA_VIRT);
    reserve_kernel_virtual_range((uint32_t)(uintptr_t)mapped_info,(uint64_t)(uintptr_t)mapped_info + mapped_info->total_size);
   
    uint32_t next_module_virt = BOOT_MODULES_VIRT;
    uintptr_t info_end = (uintptr_t)mapped_info + mapped_info->total_size;

    for (struct multiboot_tag *tag = (struct multiboot_tag *)
             ((uintptr_t)mapped_info + sizeof(*mapped_info));
         (uintptr_t)tag < info_end && tag->size >= sizeof(*tag) &&
             tag->size <= info_end - (uintptr_t)tag;
         tag = multiboot_next_tag(tag)) {
        if (tag->type == MULTIBOOT_TAG_END)
            break;

        if (tag->type == MULTIBOOT_TAG_MODULE) {
            if (tag->size < sizeof(struct multiboot_tag_module))
                KeBugCheck(0, "MULTIBOOT2_MODULE_TAG_INVALID", 0);

            struct multiboot_tag_module *module = (struct multiboot_tag_module *)tag;
            uint32_t phys = module->mod_start;
            if (module->mod_end < phys)
                KeBugCheck(0, "MULTIBOOT2_MODULE_RANGE_INVALID", 0);

            uint32_t size = module->mod_end - phys;
            uint32_t offset = phys & (PAGE_SIZE - 1);
            uint64_t next_virt = (uint64_t)next_module_virt +
                ALIGN_PAGE(size + offset);
            if (next_virt > BOOT_FRAMEBUFFER_VIRT)
                KeBugCheck(0, "MULTIBOOT2_MODULES_TOO_LARGE", 0);

            module->mod_start = map_boot_data(vm_env, phys, size, next_module_virt);
            module->mod_end = module->mod_start + size;
            next_module_virt = (uint32_t)next_virt;
        } else if (tag->type == MULTIBOOT_TAG_FRAMEBUFFER) {
            if (tag->size < sizeof(struct multiboot_tag_framebuffer))
                KeBugCheck(0, "MULTIBOOT2_FRAMEBUFFER_TAG_INVALID", 0);

            struct multiboot_tag_framebuffer *framebuffer =
                (struct multiboot_tag_framebuffer *)tag;
            uint64_t size = (uint64_t)framebuffer->pitch * framebuffer->height;
            if (framebuffer->addr > UINT32_MAX || size == 0 ||
                size > UINT32_MAX ||
                framebuffer->addr + size > 0x100000000ULL ||
                (uint64_t)BOOT_FRAMEBUFFER_VIRT + size > 0x100000000ULL) {
                KeBugCheck(0, "MULTIBOOT2_FRAMEBUFFER_RANGE_INVALID", 0);
            }

            framebuffer->addr = map_boot_data(vm_env, (uint32_t)framebuffer->addr,
                (uint32_t)size, BOOT_FRAMEBUFFER_VIRT);
            reserve_kernel_virtual_range((uint32_t)framebuffer->addr,
                framebuffer->addr + size);
        }
    }

    if (next_module_virt > BOOT_MODULES_VIRT)
        reserve_kernel_virtual_range(BOOT_MODULES_VIRT, next_module_virt);

    MBinfo = mapped_info;
}


uint32_t nearest_power_of_two(uint32_t v){
    v--;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    v++;
    return v;
}

// setup the supervisor (kernel) vm heap
void init_supervisor_vm_heap(vm_env_t *vm_env, uint32_t supervisor_vheap_start, uint64_t supervisor_vheap_size){
    
    uint32_t supervisor_vheap_max = (supervisor_vheap_start + supervisor_vheap_size);

    KERNEL_VM_START = supervisor_vheap_start;
    KERNEL_VM_END = supervisor_vheap_size;

    switch(vm_env->priv){
        case SUPERVISOR:

            vm_env->vheap.start = supervisor_vheap_start;
            vm_env->vheap.max = supervisor_vheap_max;
            
            break;
        case USER:
            // TODO: rework
            vm_env->vheap.start = (0x0 + PAGE_SIZE); // first page is for overflow detection
            vm_env->vheap.max = (supervisor_vheap_start - PAGE_SIZE); // page sized buffer 

            break;
        default:
    }
    
    vm_env->vheap.current = vm_env->vheap.start;
    vm_env->vheap.end = vm_env->vheap.start;


    serial_print("[VMM] supervisor heap setup (priv: %d, start: 0x%x, max: 0x%x, size: %d MiB)\n",vm_env->priv, vm_env->vheap.start, vm_env->vheap.max, (vm_env->vheap.max - vm_env->vheap.start ) / (1024*1024));
    
    return;
}

// expands vheap of given vm_env by size and maps it
int vm_heap_expand(vm_env_t *vm_env, uint32_t size){
    vheap_t *vheap = &vm_env->vheap;
    uint32_t *pd_addr = vm_env->pd_addr;
    vm_priv_lvl priv = vm_env->priv;

    uint32_t flags = 0;
    switch(priv){
        case SUPERVISOR:
            flags = PAGE_PRESENT | PAGE_WRITABLE;
            break;
        case USER:
            flags = PAGE_PRESENT | PAGE_WRITABLE | PAGE_USER;
            break;
        default:
            KeBugCheck(0,"INVALID_PD_PRIVILEGE",0);
    }

    // TODO: check for overflow from size
    uint32_t new_end = vheap->end;
    while (new_end < vheap->current + size) {
        if (vm_env->priv == SUPERVISOR) {
            uint32_t reserved_end = reserved_range_end_at(new_end);
            if (reserved_end) {
                new_end = reserved_end;
                continue;
            }
        }
        
        if (new_end + PAGE_SIZE > vheap->max)
            return 0;

        uint32_t *phys_page = phys_alloc_page();
        if (!phys_page)
            return 0;


        vm_map_page(vm_env, new_end, (uintptr_t)phys_page, flags);
        
        new_end += PAGE_SIZE;
    }
    
    vheap->end = new_end;

    return 1;
}

// returns pointer to memory block inside vm space
void* vm_alloc(vm_env_t *vm_env, uint32_t size){
    

    uint32_t *pd_addr = vm_env->pd_addr;
    vheap_t *vheap = &vm_env->vheap;
    vm_priv_lvl priv = vm_env->priv;

    if (!size){
        serial_print("vm_alloc fail: invalid size\n");
        return NULL;
    }

    if(pd_addr == 0){
        serial_print("vm_alloc fail: invalid pd addr\n");
        return NULL;
    }

    if (vheap->start == 0 | vheap->max > 0xFFFFFFFFULL){
        serial_print("vm_alloc fail: invalid vheap\n");
        return NULL;
    }


    uint32_t size_aligned = ALIGN4(size);
    // memory_block_t as header needs to be included
    uint32_t size_needed = sizeof(memory_block_t) + size_aligned;

    if (size_needed > PAGE_SIZE){
        vheap->current = ALIGN_PAGE(vheap->current);
        size_needed = ALIGN_PAGE(size_needed);
        if (priv == SUPERVISOR)
            vheap->current = skip_kernel_reserved_ranges(vheap->current, size_needed);

        if (vheap->current + size_needed > vheap->end) {
            if (!vm_heap_expand(vm_env, size_needed)) {
                
                serial_print("vm_alloc fail (vm_heap didn't expand, requested size greater than page : %d)\n", size_needed);
                return NULL;
            }
            
        }
      

        memory_block_t* block = (memory_block_t*)(uintptr_t)vheap->current;
        block->len = size_needed | USED_FLAG;
        block->next = NULL;

        vheap->current += size_needed;
          

        // addres of memory begins after header
        return (uint8_t*)block + sizeof(memory_block_t);
    }

    if (priv == SUPERVISOR)
        vheap->current = skip_kernel_reserved_ranges(vheap->current, size_needed);

    serial_print("current: %d, end: %d c+n: %d\n", vheap->current, vheap->end, (vheap->current + size_needed));
    if (vheap->current + size_needed > vheap->end) {
        if (!vm_heap_expand(vm_env, size_needed)) {
            serial_print("ALLOC FAIL! (heap didn't expand)\n");
            return NULL;
        }
    }

    memory_block_t* block = (memory_block_t*)(uintptr_t)vheap->current;
    memset(block, 0 , sizeof(memory_block_t));
    block->len = size_needed | USED_FLAG;
    
    block->next = NULL;

    vheap->current += size_needed;

    return (uint8_t*)block + sizeof(memory_block_t);
}



// allocates memory using the kernel vm env (kheap)
void* kmalloc(uint32_t size) {
    if (!size) {
        serial_print("ALLOC FAIL! (invalid size)\n");
        return NULL;
    }

    uint32_t user_size = ALIGN4(size);
    uint32_t needed = sizeof(memory_block_t) + user_size;

    if (needed > PAGE_SIZE) {
        // Make large allocs page-aligned like the old allocator behavior implied
        kheap_vm_env.vheap.current = ALIGN_PAGE(kheap_vm_env.vheap.current);

        uint32_t total_size = ALIGN_PAGE(needed);
        kheap_vm_env.vheap.current =
            skip_kernel_reserved_ranges(kheap_vm_env.vheap.current, total_size);

        

        if (kheap_vm_env.vheap.current + total_size > kheap_vm_env.vheap.end) {
            if (!vm_heap_expand(&kheap_vm_env, total_size)) {
                serial_print("ALLOC FAIL! (heap didn't expand, while size was greater than a page : %d)\n", total_size);
                return NULL;
            }

        }

        memory_block_t* block = (memory_block_t*)(uintptr_t)kheap_vm_env.vheap.current;
        block->len = total_size | USED_FLAG;
        block->next = NULL;

        kheap_vm_env.vheap.current += total_size;

        void* user_ptr = (uint8_t*)block + sizeof(memory_block_t);
        return user_ptr;
    }

    kheap_vm_env.vheap.current =
        skip_kernel_reserved_ranges(kheap_vm_env.vheap.current, needed);

    if (kheap_vm_env.vheap.current + needed > kheap_vm_env.vheap.end) {
        if (!vm_heap_expand(&kheap_vm_env, needed)) {
            
            serial_print("ALLOC FAIL! (heap didn't expand)\n");
            return NULL;
        }
        
    }

    memory_block_t* block = (memory_block_t*)(uintptr_t)kheap_vm_env.vheap.current;
    
    memset(block, 0 , sizeof(memory_block_t));
     
    block->len = needed | USED_FLAG;
    
    block->next = NULL;

    kheap_vm_env.vheap.current += needed;

    return (uint8_t*)block + sizeof(memory_block_t);
}

void* kzalloc(size_t size) {
    uint8_t* ptr = (uint8_t*)kmalloc(size);
    if (!ptr)
        return NULL;

    for (size_t i = 0; i < size; i++)
        ptr[i] = 0;

    return ptr;
}

void kfree(void *ptr) {

}

// allocates memory using the current processes vm 
void* malloc(uint32_t size){
    if (!size) {
        serial_print("MALLOC FAIL! (invalid size)\n");
        return NULL;
    }

    if(!current_task){
        serial_print("MALLOC FAIL! (no user)\n");
    }

    uint32_t user_size = ALIGN4(size);
    uint32_t needed = sizeof(memory_block_t) + user_size;

    vm_env_t user_vm_env = *current_process->vm_env;

    if (needed > PAGE_SIZE) {
        // Make large allocs page-aligned like the old allocator behavior implied
        user_vm_env.vheap.current = ALIGN_PAGE(user_vm_env.vheap.current);

        uint32_t total_size = ALIGN_PAGE(needed);

        if (user_vm_env.vheap.current + total_size > user_vm_env.vheap.end) {
            if (!vm_heap_expand(&user_vm_env, total_size)) {
                serial_print("MALLOC FAIL! (heap didn't expand, while size was greater than a page : %d)\n", total_size);
                return NULL;
            }

        }

        memory_block_t* block = (memory_block_t*)(uintptr_t)user_vm_env.vheap.current;
        block->len = total_size | USED_FLAG;
        block->next = NULL;

        user_vm_env.vheap.current += total_size;

        void* user_ptr = (uint8_t*)block + sizeof(memory_block_t);
        return user_ptr;
    }

    if (user_vm_env.vheap.current + needed > user_vm_env.vheap.end) {
        if (!vm_heap_expand(&user_vm_env, needed)) {
            
            serial_print("ALLOC FAIL! (heap didn't expand)\n");
            return NULL;
        }
        
    }

    memory_block_t* block = (memory_block_t*)(uintptr_t)user_vm_env.vheap.current;
    
    memset(block, 0 , sizeof(memory_block_t));
     
    block->len = needed | USED_FLAG;
    
    block->next = NULL;

    user_vm_env.vheap.current += needed;

    return (uint8_t*)block + sizeof(memory_block_t);
}

void free(uint32_t* ptr){

}

// setup master vm_env, and map kernel to higher memory
void vmm_init(struct multiboot_info* mbinfo){

    ASSERT(mbinfo);
    ASSERT(bootstrap_page_directory);
    

    serial_print("[VMM] initializing VMM\n");
    // allocate 
    serial_print("[VMM] allocating 1 PAGE for bootstrap heap\n");
    uint32_t *bootstrap_heap_page = phys_alloc_page();
    uint32_t bootstrap_heap_start = (uint32_t)(uintptr_t)bootstrap_heap_page;
    uint32_t bootstrap_heap_len = PAGE_SIZE;
    uint32_t bootstrap_heap_end = bootstrap_heap_start + PAGE_SIZE;
    
    // setup bootstrap kheap envoirnemt
    kheap_vm_env.pd_addr = bootstrap_page_directory;
    kheap_vm_env.priv = SUPERVISOR;

    serial_print("[VMM] bootstrap heap pd_addr: 0x%x\n", kheap_vm_env.pd_addr);

    // vheap region set to first free memory area (bootstrap_memory_region)
    kheap_vm_env.vheap.start = bootstrap_heap_start;
    kheap_vm_env.vheap.max = (bootstrap_heap_start + bootstrap_heap_len);
    kheap_vm_env.vheap.current = kheap_vm_env.vheap.start;
    kheap_vm_env.vheap.end = kheap_vm_env.vheap.start;

    serial_print("[VMM] bootstrap heap initialized (start: 0x%x max: 0x%x size: %d KiB)\n", kheap_vm_env.vheap.start, kheap_vm_env.vheap.max, (kheap_vm_env.vheap.max - kheap_vm_env.vheap.start) / (1024));

    // set up master vm envoirnment
    serial_print("[VMM] allocating MASTER_VM_ENV\n");
    master_vm_env = &master_vm_env_storage;
    memset(master_vm_env, 0, sizeof(*master_vm_env));
    
    master_vm_env->pd_addr = alloc_page_dir_bootstrap();
    master_vm_env->priv = SUPERVISOR;

    serial_print("[VMM] MASTER_VM_ENV pd_addr: 0x%x\n", master_vm_env->pd_addr);

    uint32_t supervisor_vm_size = (0xFFFFFFFF - supervisor_vm_start);    

    serial_print("[VMM] supervisor VM start: 0x%x\n", supervisor_vm_start);
    serial_print("[VMM] supervisor VM size: %d MiB\n", supervisor_vm_size / (1024*1024));

    map_multiboot_data(master_vm_env, mbinfo);
    
    // map kernel and kheap to higher half (supervisor region)
   
    uint32_t kernel_phys_end = 0;
    kernel_phys_end = max(kernel_phys_end, GetKernelPhysicalEnd());
    kernel_phys_end = max(kernel_phys_end, GetStackEnd());
    kernel_phys_end = max(kernel_phys_end, GetBootstrapPDEnd());
    kernel_phys_end = max(kernel_phys_end, bootstrap_heap_end);
    serial_print("[VMM] kernel physical end: 0x%x\n", kernel_phys_end);

    uint32_t total_pages = (kernel_phys_end + PAGE_SIZE - 1) / PAGE_SIZE;
    serial_print("[VMM] kernel pages to remap: %d\n", total_pages);
    // get kernel size from pmminit
    // calculate the pages that need to be remapped to master vm
    // increment virtual address with supervisor_vm_start
    
    for (uint32_t i = 0; i < total_pages; i++){
        uint32_t page_addr = (i * PAGE_SIZE);
        vm_map_page(master_vm_env, (supervisor_vm_start + page_addr), page_addr, PAGE_PRESENT | PAGE_WRITABLE);
    }

    serial_print("[VMM] mapped %d pages to supervisor vm region. (%d KiB)\n", total_pages, (total_pages*PAGE_SIZE) / (1024));

    uint32_t usedByKernel = (total_pages * PAGE_SIZE) + PAGE_SIZE;
    uint32_t supervisor_vheap_start = supervisor_vm_start + usedByKernel;
    uint32_t supervisor_vheap_len = supervisor_vm_size - usedByKernel;
    
    init_supervisor_vm_heap(master_vm_env, supervisor_vheap_start, supervisor_vheap_len);

    uint32_t master_pd_phys = (uint32_t)(uintptr_t)master_vm_env->pd_addr;
    uint32_t phys_map_size = EXPECTED_PAGE_TABLES * 1024 * PAGE_SIZE;
    reserve_kernel_virtual_range(PHYS_MAP_BASE, (uint64_t)PHYS_MAP_BASE + phys_map_size);
    vm_map_region(master_vm_env, PHYS_MAP_BASE, 0, phys_map_size, PAGE_PRESENT | PAGE_WRITABLE);
    master_vm_env->pd_addr = (uint32_t *)(uintptr_t)(PHYS_MAP_BASE + master_pd_phys);

    physical_map_enabled = 1;

    kheap_vm_env = *master_vm_env;

    uint32_t continue_addr = (uint32_t)&kernel_main;
    uint32_t new_esp = (uint32_t)stack_top + supervisor_vm_start;
    
    serial_print("[VMM] new EIP: 0x%x\n", continue_addr);
    serial_print("[VMM] new ESP: 0x%x\n", new_esp);

    uint32_t cr0;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= 1U << 16;
    __asm__ volatile ("mov %0, %%cr0" : : "r"(cr0) : "memory");

    // switch to master PD (jmphh.asm)
    serial_print("[VMM] jumping to higher half to continue at: %x (%s)\n",continue_addr,lookup_symbol(continue_addr));
    vmm_switch_and_jump((uint32_t *)(uintptr_t)master_pd_phys, continue_addr, new_esp);
       
}

//returns the physical frame mapped at virt_addr
uint32_t vmm_get_phys(vm_env_t *vm_env, uint32_t virt_addr)
{
    uint32_t *pd_addr = vm_env->pd_addr;

    uint32_t pde_index = (virt_addr >> 22) & 0x3FF;
    uint32_t pte_index = (virt_addr >> 12) & 0x3FF;

    if ((pd_addr[pde_index] & PAGE_PRESENT) == 0)
        return 0;

    uint32_t *pt = (uint32_t *)physical_access(pd_addr[pde_index] & PAGE_FRAME_MASK);

    if ((pt[pte_index] & PAGE_PRESENT) == 0)
        return 0;

    return pt[pte_index] & PAGE_FRAME_MASK;
}

static int vm_copy_bytes(vm_env_t *vm_env, uint32_t virt_addr,void *buffer, size_t size, bool to_vm)
{
    if (!vm_env || vm_env->priv != USER || !vm_env->pd_addr ||
        (!buffer && size))
        return -1;
    if (size == 0)
        return 0;

    uint64_t end = (uint64_t)virt_addr + size;
    if (end > supervisor_vm_start || end > 0x100000000ULL)
        return -1;

    uint8_t *bytes = buffer;
    while (size) {
        uint32_t pde_index = (virt_addr >> 22) & 0x3FF;
        uint32_t pte_index = (virt_addr >> 12) & 0x3FF;
        uint32_t pde = vm_env->pd_addr[pde_index];
        if ((pde & (PAGE_PRESENT | PAGE_USER)) !=
            (PAGE_PRESENT | PAGE_USER))
            return -1;

        uint32_t *pt = physical_access(pde & PAGE_FRAME_MASK);
        uint32_t pte = pt[pte_index];
        if ((pte & (PAGE_PRESENT | PAGE_USER)) !=
            (PAGE_PRESENT | PAGE_USER))
            return -1;
        if (to_vm &&
            (!(pde & PAGE_WRITABLE) || !(pte & PAGE_WRITABLE)))
            return -1;

        size_t page_offset = virt_addr & (PAGE_SIZE - 1);
        size_t chunk = PAGE_SIZE - page_offset;
        if (chunk > size)
            chunk = size;

        void *physical = physical_access((pte & PAGE_FRAME_MASK) +
                                         (uint32_t)page_offset);
        if (to_vm)
            memcpy(physical, bytes, chunk);
        else
            memcpy(bytes, physical, chunk);

        virt_addr += (uint32_t)chunk;
        bytes += chunk;
        size -= chunk;
    }

    return 0;
}

int vmm_copy_from_user(vm_env_t *vm_env, void *dst, uint32_t src, size_t size)
{
    return vm_copy_bytes(vm_env, src, dst, size, false);
}

int vmm_copy_to_env(vm_env_t *vm_env, uint32_t dst, const void *src, size_t size)
{
    return vm_copy_bytes(vm_env, dst, (void *)src, size, true);
}

// maps a physical frame so the kernel can read/write it directly regardless of which vm_env is currently loaded in cr3
void *vmm_map_temp(uint32_t phys_addr)
{
    return physical_access(phys_addr);
}

// vmm_map_temp doesn't borrow a scratch slot, so there's nothing to release
// kept so users don't have to use physical_access_directly and keeps it clean.
void vmm_unmap_temp(void)
{
    return;
}