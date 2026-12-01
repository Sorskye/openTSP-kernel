// kernel/kernel.c
//libs
#include "main.h"
#include "types.h"
#include "stdio.h"
#include "debug.h"
#include "GDT.h"
#include "IDT.h"
#include "io.h"
#include "pmm.h"
#include "vmm.h"
#include "string.h"
#include "ps2_key.h"
#include "sleep.h"
#include "serial.h"
#include "pci.h"
#include "ufs.h"
#include "vfs.h"
#include "ramfs.h"

#include "assert.h"

#include "task.h"
#include "tty.h"
#include "compositor.h"
#include "lpcspeak.h"
#include "ps2_mouse.h"
#include "spinlock.h"
#include "framebuffer.h"
#include "video.h"
#include "psf.h"
#include "bitmap.h"
#include "syscall.h"

#define KERNEL_VER_REL 0
#define KERNEL_VER_MAJ 1
#define KERNEL_VER_MIN 5
#define KERNEL_VER_CODENAME "fifteen"
// drivers
#include "vga-textmode.h"
#include "pit.h"

struct inode* root_inode;

uint32_t MBmagic = 0;
struct multiboot_info* MBinfo;

// temp
void no_sse(){
    KeBugCheck(0, "NON_SSE_PROCESSOR" ,0);
}

void kernel_bootstrap(uint32_t magic, struct multiboot_info* mbinfo){
   // ASSERT(interrupts_disabled());

    serial_print("\n\n[BS] bootstrap procedure\n");

    uintptr_t info_addr = (uintptr_t)mbinfo;
    if (magic != MULTIBOOT2_BOOTLOADER_MAGIC) {
        KeBugCheck(0, "MULTIBOOT2_MAGIC_INVALID", 0);
    }
    if (!mbinfo || info_addr >= 0x04000000 ||
        mbinfo->total_size < sizeof(*mbinfo) + sizeof(struct multiboot_tag) ||
        mbinfo->total_size > 0x04000000 - info_addr) {
        KeBugCheck(0, "MULTIBOOT2_INFO_INVALID_OR_UNMAPPED", 0);
    }

    MBmagic = magic;
    MBinfo = mbinfo;

    struct multiboot_tag *cmdline =
        multiboot_find_tag(mbinfo, MULTIBOOT_TAG_CMDLINE);
    if (cmdline && cmdline->size > sizeof(*cmdline)) {
        serial_print("bootloader commands: '%s'.\n",
            (const char *)cmdline + sizeof(*cmdline));
    }

    // hardware timer frequency
    pit_init(105);

    pmm_init(mbinfo);
    serial_print("[BS] PMM OK\n");
    vmm_init(mbinfo);
    serial_print("[BS] VMM OK\n");

    // vmm switches to higher half (kernel_main)

}


void kernel_main() {
   // ASSERT(interrupts_disabled());

    serial_print("[MAIN] executing in higher half\n");

    root_inode = tmpfs_create_empty_root();
    ASSERT(root_inode);

    ASSERT(MBinfo);
    framebuffer_init(MBinfo);


    serial_print("[MAIN] Parsing MB modules\n");

    uintptr_t info_end = (uintptr_t)MBinfo + MBinfo->total_size;
    for (struct multiboot_tag *tag = (struct multiboot_tag *)((uintptr_t)MBinfo + sizeof(*MBinfo));
            (uintptr_t)tag < info_end && tag->size >= sizeof(*tag) && tag->size <= info_end - (uintptr_t)tag;
            tag = multiboot_next_tag(tag)) {
        if (tag->type == MULTIBOOT_TAG_END)
            break;
        if (tag->type != MULTIBOOT_TAG_MODULE ||
            tag->size < sizeof(struct multiboot_tag_module))
            continue;

        struct multiboot_tag_module *module = (struct multiboot_tag_module *)tag;
        uint32_t mod_start = module->mod_start;
        uint32_t mod_end = module->mod_end;

        serial_print("[MAIN] module start: 0x%x, module end: 0x%x module size: %d\n", mod_start, mod_end, mod_end - mod_start);
        
        if (strcmp(module->string, "tmpfs") == 0){
            serial_print("[MAIN] module recognized: TMPFS_MODULE\n");
            
            // Debug the page table entries for specific module pages

            void* fs_start = (void*)mod_start;
            uint32_t fs_size = mod_end - mod_start;

            serial_print("[MAIN] TMPFS data: fs_start = 0x%x, fs_size = %d\n", fs_start, fs_size);

            serial_print("[MAIN] creating root inode\n");
            root_inode = set_tmpfs_from_fsimg(fs_start, fs_size);
        } 
    }

    serial_print("[MAIN] initializing VFS\n");
    
    // setup vfs
    vfs_init(root_inode);

    serial_print("[MAIN] initializing debugger\n");
    init_debug("/sys/fonts/templeos-8x8-512.psf1");

    serial_print("[MAIN] serial to video started\n");

    // syscall handlers
    regDefSyscallHandlers();

    serial_print("[MAIN] initializing scheduler\n");
    init_scheduler();

    serial_print("[MAIN] enumerating PCI\n");
    pci_enumerate();
  

    serial_print("[MAIN] initializing TTY\n");
    tty_init();
    tty_t* tty0 = create_tty();

    set_active_tty(tty0); // legacy
    tty_t* active_tty = get_active_tty();

    //set_active_sink(&active_tty->input_sink);

    serial_print("[MAIN] initializing serial\n");
    init_serial();
   
    // should be inside driver
    // drivers should register themselves to the input sink
    // kernel should review drivers and register them to the input sink
    ps2keyboard_init();
    //mouse_init();

    // scheduler tasks
   

    serial_print("[MAIN] starting INIT\n");
    
    task_t* mcomp_task = create_ktask(compositor_main,NULL);
    process_t* bash = create_process_from_elf("bash", "/bin/bash", "/");
    
    if(bash == NULL){
       KeBugCheck(0,"no proc",0);
    }
    serial_print("[MAIN] INIT PID: %d\n", bash->pid);

    
    
   // task_t* compositor_app = create_ktask((void*)compositor_main, NULL); 
   // active_tty->task_read_wait = console_app->main_task;
   // active_tty->task_backend_wait = compositor_app;
    
    bash->main_task->tty = active_tty;
   
    serial_print("[MAIN] start scheduling\n");

    DEBUG_TO_VIDEO = false;
    
    

    start_scheduling();
    
    while (true)
    {
        KeHalt();
    }
    
}
