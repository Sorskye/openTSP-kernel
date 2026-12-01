
#include "types.h"
#include "task.h"
#include "vga-textmode.h"
#include "string.h"
#include "GDT.h"
#include "serial.h"
#include "vmm.h"
#include "sleep.h"
#include "tty.h"
#include "main.h"
#include "vfs.h"
#include "lpcspeak.h"
#include "debug.h"
#include "TSS.h"
#include "elf_loader.h"
#include "IDT.h"


// extern assembly routine
extern void user_task_enter();

extern void context_switch(uint32_t **old_sp_ptr, uint32_t *new_sp);
extern void task_trampoline();
static bool CanSchedule = false;

static task_t task_table[MAX_TASKS];
task_t* task_table_head = NULL;

process_t* kernel_process = NULL;
process_t* current_process = NULL;
task_t *current_task = NULL;
task_t *idle_task = NULL;
task_t *task_head = 0;

uint32_t task_count = 0;
static uint32_t tid_count = 0;

uint32_t process_count = 0;
static uint32_t pid_count = 0;

#define INITIAL_EFLAGS 0x202
#define USER_INITIAL_EFLAGS INITIAL_EFLAGS

#define EXEC_E2BIG 7
#define EXEC_ENOENT 2
#define EXEC_ENOMEM 12
#define EXEC_EFAULT 14
#define EXEC_EINVAL 22
#define EXEC_ENAMETOOLONG 36
#define WAIT_ECHILD 10
#define WAIT_EFAULT 14
#define WAIT_EINVAL 22
#define WAIT_OPTION_NOHANG 1
#define EXEC_MAX_PATH 256
#define EXEC_MAX_VECTOR_COUNT 64
#define EXEC_MAX_ARGUMENT_BYTES (24U * 1024U)
#define EXEC_COPY_CHUNK 128

typedef struct exec_vector {
    uint32_t source[EXEC_MAX_VECTOR_COUNT];
    uint32_t length[EXEC_MAX_VECTOR_COUNT];
    uint32_t count;
} exec_vector_t;

volatile uint32_t system_ticks = 0;
volatile uint32_t usage_ticks = 0;
volatile uint32_t busy_ticks = 0;
volatile uint8_t usage = 0;




void block_task(task_t *task){
    if (!task) return;
    task->state = TASK_BLOCKED;
    return;
}

void wake_task(task_t *task){
    if (!task) return;
    task->state = TASK_READY;
    return;
}





void remove_task_from_list(task_t *task)
{
    if (!task || !task_head ||
        (task_head == task && !task->next))
        return;

    if (task_head == task && task->next == task) {
        task_head = NULL;
    } else {
        task_t *previous = task_head;
        while (previous->next && previous->next != task &&
               previous->next != task_head)
            previous = previous->next;
        if (previous->next != task)
            return;

        previous->next = task->next;
        if (task_head == task)
            task_head = task->next;
    }

    task->next = NULL;
    if (task_count > 0)
        task_count--;
}

uint32_t get_task_table(task_t* tasktable){
    memcpy(tasktable, task_table, task_count);
    return task_count;
}

uint32_t get_task_count(){
    return task_count;
}

// runs in interrupt context !
void scheduler_update_time(void) {

    system_ticks++;
    usage_ticks++;

    if(current_task != idle_task){
        busy_ticks++;
    }

    size_t cnt = 0;
    for (task_t *t = task_head; t; t = t->next) {
        if (t->state == TASK_SLEEPING && (int32_t)(t->wake_tick - system_ticks) <= 0) {
            t->state = TASK_READY;
        }
        if (cnt++ >= task_count) break;
    }
    return;
}



//!! add page directories
task_t* scheduler_choose_next(void) {
    
    if (!current_task || !task_head)
        return idle_task;

    task_t *next = current_task;
    size_t max = task_count;

    while (max--) {
        next = next->next ? next->next : task_head;

        if(!next){
            serial_print("no next task\n");
            KeBugCheck(0, "SCHEDULER_HEAD_TAIL_ERROR", 0);
        }

        if (next->state == TASK_EXITED) {
            remove_task_from_list(next);
            continue;
        }

        if(!next->parent_process){
            KeBugCheck(0,"SCHEDULER_RETURNED_PARENTLESS_TASK",0);
        }

        if (next->state == TASK_READY || next->tid == idle_task->tid) {
            return next; 
        }
    }

    
    return idle_task;

}

void scheduler_tick(void) {
    if (!CanSchedule) return;

    scheduler_update_time();

    task_t *old = current_task;
    if (old && old != idle_task && old->state == TASK_EXITED)
        remove_task_from_list(old);
    task_t *next = scheduler_choose_next();
    
    if (!next) next = idle_task;
    
    if(next == idle_task){
    }

    if (next != old) {
        current_task = next;

        if(current_task->esp == 0){
            KeBugCheck(0,"TASK_WITHOUT_SP_SCHEDULED", 0);
        }

        current_process = next->parent_process;

        // update TSS ring0 stack for next task
        tss_set_kernel_stack(next->kstack_top);

        // switch address space if you have per-process paging
        if (current_process != NULL && next->parent_process && (!old || old->parent_process != next->parent_process)) {
            if (next->parent_process->vm_env) {
                switch_page_directory(next->parent_process->vm_env->pd_addr);
            }else{
                // use master pd if no is set ()
            }
            
        }
        
    }
     
    return;
}

task_t* dup_task(task_t* ancestor_task){
    if (task_count >= MAX_TASKS){ return NULL; }

    task_t *t = kzalloc(sizeof(task_t));
    if (t == NULL) return NULL;

    memcpy(t, ancestor_task, sizeof(task_t));

    t->tid = tid_count;
    task_count++;
    tid_count++;

    if (!task_head) {
        task_head = t;
        t->next = t;
    } else {
        task_t *tail = task_head;
        int i = 0;
        while (tail->next != task_head) {
            tail = tail->next;
            i++;
        }
        tail->next = t;
        t->next = task_head;

        if (i > MAX_TASKS) {
            KeBugCheck(3,0,0); // task queue violation
        }
    }

    return t;

}

// ONLY RUN WITH INTERRUPTS DISABLED!
task_t* alloc_task() {
    if (task_count >= MAX_TASKS){ return NULL; }

    task_t *t = kzalloc(sizeof(task_t));
    if (t == NULL) return NULL;

    memset(t, 0xCC, sizeof(task_t));

    t->tid = tid_count;

    task_count++;
    tid_count++;

    t->next = NULL;
    t->state = TASK_BLOCKED;
    t->kstack_top = (uint32_t)(t->stack + KERNEL_STACK_SIZE);


    if (!task_head) {
        task_head = t;
        t->next = t;
    } else {
        task_t *tail = task_head;
        int i = 0;
        while (tail->next != task_head) {
            tail = tail->next;
            i++;
        }
        tail->next = t;
        t->next = task_head;

        if (i > MAX_TASKS) {
            KeBugCheck(3,0,0); // task queue violation
        }
    }

    return t;
}


void trigger_schedule(){
    asm volatile ("int $0x20");
    // no ret
}

void task_exit(task_t *task){
    serial_print("task exit\n");
    task->state = TASK_EXITED;
}

static void finish_process(process_t *process, uint32_t wait_status)
{
    if (!process || process->exited)
        return;

    process->wait_status = wait_status;
    process->exited = true;

    if (process->parent && process->parent->waiter) {
        wake_task(process->parent->waiter);
        process->parent->waiter = NULL;
    }
    process->waiter = NULL;

    process_t *child = process->children;
    while (child) {
        process_t *next = child->next_sibling;
        child->parent = NULL;
        child->next_sibling = NULL;
        child = next;
    }
    process->children = NULL;

    for(int i = 0; i < MAX_PROCESS_TASKS; i++){
        task_t* task = process->task_table[i];
        if(task && task->esp != NULL){
            task_exit(task);
        }
    }
}

void process_exit_with_status(process_t *process, int status)
{
    finish_process(process, ((uint32_t)status & 0xFFU) << 8);
}

void process_exit_signaled(process_t *process, int signal)
{
    finish_process(process, (uint32_t)signal & 0x7FU);
}

void process_exit(process_t *process)
{
    process_exit_with_status(process, 0);
}



// TODO include args in task_fn
task_t* create_ktask(task_fn fn, void *arg) {
    
    task_t* t = alloc_task();
    if (!t) {
        serial_print("ktask alloc failed\n");
        return NULL;
    }
    if(!kernel_process){
        serial_print("no kernel process for task\n");
        return NULL;
    }

    uint32_t *sp = (uint32_t*)(t->stack + KERNEL_STACK_SIZE);
    t->kstack_top = (uint32_t)(t->stack + KERNEL_STACK_SIZE);

    t->mode = TASK_KERNEL;
    t->user_stack_top = 0;
    t->parent_process = kernel_process;

    // iret frame
    *(--sp) = INITIAL_EFLAGS;
    *(--sp) = KERNEL_CODE_SELECTOR;
    *(--sp) = (uint32_t)task_trampoline;

    // Common interrupt frame: vector/error, general registers, then segments.
    *(--sp) = 0;               // error code
    *(--sp) = 32;              // timer vector

    // pusha frame
    *(--sp) = 0x0;            // eax
    *(--sp) = 0x0;            // ecx
    *(--sp) = 0x0;            // edx
    *(--sp) = (uint32_t)fn;            // ebx
    *(--sp) = 0x0;            // esp dummy
    *(--sp) = 0x0;            // ebp
    *(--sp) = (uint32_t)arg;  // esi
    *(--sp) = 0x0;            // edi

    *(--sp) = KERNEL_DATA_SELECTOR; // ds
    *(--sp) = KERNEL_DATA_SELECTOR; // es
    *(--sp) = KERNEL_DATA_SELECTOR; // fs
    *(--sp) = KERNEL_DATA_SELECTOR; // gs

    t->esp = sp;
    t->state = TASK_READY;
    serial_print("[SCHED] created kernel task\n");
    return t;
}


static bool stack_contains_frame(task_t *task, const void *frame)
{
    uintptr_t stack_start = (uintptr_t)task->stack;
    uintptr_t stack_end = stack_start + KERNEL_STACK_SIZE;
    uintptr_t frame_start = (uintptr_t)frame;

    return frame_start >= stack_start &&
        frame_start <= stack_end - sizeof(cpu_regs_syscall);
}

task_t* clone_task(process_t* child_process, task_t* parent_task,cpu_regs_syscall *syscall_frame){
    if (!child_process || !parent_task || !syscall_frame ||
        !stack_contains_frame(parent_task, syscall_frame)) {
        return NULL;
    }

    task_t* new_task = alloc_task();
    if (!new_task) return NULL;

    new_task->kstack_top = (uint32_t)(new_task->stack + KERNEL_STACK_SIZE);
    new_task->mode = parent_task->mode;
    new_task->parent_process = child_process;
    new_task->state = TASK_BLOCKED;
    new_task->tty = parent_task->tty;
    new_task->user_stack_top = parent_task->user_stack_top;

    new_task->wake_tick = 0;

    uint32_t offset = (uint32_t)((uintptr_t)syscall_frame -(uintptr_t)parent_task->stack);
    memcpy(new_task->stack, parent_task->stack, KERNEL_STACK_SIZE);
    new_task->esp = (uint32_t *)(new_task->stack + offset);
    ((cpu_regs_syscall *)new_task->esp)->eax = 0;

    return new_task;
}

task_t* create_ptask(process_t* proc, void* entry) {
    if (!proc || !proc->vm_env || proc->vm_env->priv != USER ||
        (uintptr_t)entry >= supervisor_vm_start ||
        !vmm_get_phys(proc->vm_env, (uint32_t)(uintptr_t)entry))
        return NULL;

    uint32_t initial_user_stack[3] = { 0, 0, 0 };
    uint32_t initial_user_stack_pointer =
        USER_STACK_TOP - sizeof(initial_user_stack);
    if (vmm_copy_to_env(proc->vm_env, initial_user_stack_pointer,
                        initial_user_stack, sizeof(initial_user_stack)) < 0)
        return NULL;

    asm volatile("cli");

    // Find a free slot in the parent's task table first
    int slot = -1;
    for (int i = 0; i < MAX_PROCESS_TASKS; i++) {
        if (proc->task_table[i] == NULL) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        return NULL; // process already has the max number of tasks
    }

    task_t* t = alloc_task();
    if (!t) {
        return NULL;
    }

    uint32_t *sp = (uint32_t*)(t->stack + KERNEL_STACK_SIZE);

    t->kstack_top = (uint32_t)(t->stack + KERNEL_STACK_SIZE);
    t->user_stack_top = USER_STACK_TOP;
    t->mode = TASK_USER;
    t->parent_process = proc;

    // Register the task with its parent process
    proc->task_table[slot] = t;
    if (!proc->main_task) {
        proc->main_task = t; // first task becomes the main task
    }

    // iret frame for ring 3
    *(--sp) = USER_DATA_SELECTOR;
    *(--sp) = initial_user_stack_pointer;
    *(--sp) = USER_INITIAL_EFLAGS;
    *(--sp) = USER_CODE_SELECTOR;
    *(--sp) = (uint32_t)entry;

    // kernel-mode frame for user_task_enter
    *(--sp) = INITIAL_EFLAGS;
    *(--sp) = KERNEL_CODE_SELECTOR;
    *(--sp) = (uint32_t)user_task_enter;

    *(--sp) = 0;               // error code
    *(--sp) = 32;              // timer vector

    // pusha frame
    *(--sp) = 0x0;            // eax
    *(--sp) = 0x0;            // ecx
    *(--sp) = 0x0;            // edx
    *(--sp) = 0;
    *(--sp) = 0x0;            // esp dummy
    *(--sp) = 0x0;            // ebp
    *(--sp) = 0x0;            // esi
    *(--sp) = 0x0;            // edi

    *(--sp) = KERNEL_DATA_SELECTOR; // ds
    *(--sp) = KERNEL_DATA_SELECTOR; // es
    *(--sp) = KERNEL_DATA_SELECTOR; // fs
    *(--sp) = KERNEL_DATA_SELECTOR; // gs

    t->esp = sp;
    t->state = TASK_READY;

    
    return t;
}

int alloc_pid(){
    int pid = pid_count;
    pid_count++;
    return pid;
}

process_t* create_process_from_elf(char* name, char* path, char* workingDirectory){
    process_t* proc = kzalloc(sizeof(process_t));
    if(proc==NULL){return 0; }

    struct inode* cwd = vfs_lookup(workingDirectory, root_inode);
    if (cwd == NULL) {return 0; }

    memset(proc, 0, sizeof(process_t));

    // clear fd table
    for(int i = 0; i < MAX_FD; i++){
        proc->fd_table[i] = NULL;
    }

    const char* stdtty = "/dev/tty0";
    // stdin, stdout, stderr
    proc->fd_table[0] = file_open(stdtty, O_RDONLY | O_CREAT);
    proc->fd_table[1] = file_open(stdtty, O_WRONLY | O_CREAT);
    proc->fd_table[2] = file_open(stdtty, O_WRONLY | O_CREAT);

    proc->cwd = cwd;
    inode_ref(cwd);

    proc->vm_env = allocUserVmEnv();

    elf_load_result_t res;
    if(elf_load(path, proc->vm_env, &res) != 0 ){
        // process_destroy(proc)
        return NULL;
    }

    proc->vm_env->vheap.start = res.heap_start;
    proc->vm_env->vheap.end = res.heap_start;
    proc->vm_env->vheap.current = res.heap_start;
    proc->vm_env->vheap.max = USER_STACK_BASE - USER_STACK_SIZE;

    task_t* main_task = create_ptask(proc, (void*)res.entry);
    if(main_task == NULL){return NULL;}

    main_task->parent_process = proc;
    proc->main_task = main_task;
    
    proc->pid = alloc_pid();
  
  
    strncpy(proc->name, name, MAX_PROCESS_NAME_LEN - 1);
    proc->name[MAX_PROCESS_NAME_LEN - 1] = '\0';
    
    // race condition?
    process_count++;

    return proc;
}

process_t* create_empty_process(char* name){

    process_t* proc = kzalloc(sizeof(process_t));
    if(proc == NULL){ return 0; }

    memset(proc, 0, sizeof(process_t));

    for(int i = 0; i < MAX_FD; i++)
    proc->fd_table[i] = NULL;

    proc->cwd = root_inode;
    inode_ref(root_inode);

    proc->pid = alloc_pid();
    
    proc->vm_env = getSupervisorVmEnv();
    
  
    strncpy(proc->name, name, MAX_PROCESS_NAME_LEN - 1);
    proc->name[MAX_PROCESS_NAME_LEN - 1] = '\0';
    
    process_count++;

    return proc;
}

process_t* create_process(char* name, task_fn fn){
    
    process_t* proc = kzalloc(sizeof(process_t));
    if(proc==NULL){return 0;}
  
    memset(proc, 0, sizeof(process_t));

    for(int i = 0; i < MAX_FD; i++)
    proc->fd_table[i] = NULL;

    proc->cwd = root_inode;
    inode_ref(root_inode);

    proc->vm_env = allocUserVmEnv();
    // 
    // load_elf(proc-page_directory, elf_data)
    // entry = elf_get_entry(elf_data);
    
    
    task_t* main_task = create_ptask(proc, (void*)fn);
    if(main_task == NULL){asm("sti");return 0;}

    main_task->parent_process = proc;
    proc->main_task = main_task;
    proc->pid = alloc_pid();
  
    strncpy(proc->name, name, MAX_PROCESS_NAME_LEN - 1);
    proc->name[MAX_PROCESS_NAME_LEN - 1] = '\0';
    
    process_count++;
    

    return proc;
}


void idle_func(){
    while (1){
        serial_print("idle\n");
        __asm__ __volatile__("nop");
    }
}

task_t* get_idle_task(){
    return idle_task;
}

void init_scheduler(){

    kernel_process = create_empty_process("kernel.sys");
    if(kernel_process == 0){
        KeBugCheck(0, "KERNEL_PROCESS_FAILED_TO_START\n", NULL);
    }
    serial_print("[SCHED] kernel process PID: %d\n",kernel_process->pid);

    task_t* new_idle_task = create_ktask((void*)idle_func, 0);

    idle_task = new_idle_task;

    return;
}


void start_scheduling(void) {
    if (!task_head) return;
    CanSchedule = true;
    current_task = task_head;
    uint32_t *kernel_esp;
    serial_print("context switching..\n");
    asm volatile("sti");
    for(;;){}
}

void stop_scheduling(void){
    asm volatile("cli");
    CanSchedule = false;
    asm volatile("sti");
}


int proccess_copy_resources(process_t *child, process_t* parent){
    if (!child || !parent || !parent->vm_env)
        return -1;

    child->vm_env = vm_env_clone(parent->vm_env);
    if (!child->vm_env)
        return -1;

    strcpy(child->name, parent->name);
    memcpy(child->fd_table, parent->fd_table, sizeof(parent->fd_table));

    inode_unref(child->cwd);
    child->cwd = inode_ref(parent->cwd);
    memcpy(&child->input_sink, &parent->input_sink, sizeof(parent->input_sink));

    return 0;
}

static void discard_unstarted_process(process_t *process)
{
    if (!process)
        return;

    inode_unref(process->cwd);
    if (process->vm_env && process->vm_env != getSupervisorVmEnv())
        vm_env_destroy(process->vm_env);
    if (process_count > 0)
        process_count--;
    kfree(process);
}

int sys_fork(cpu_regs_syscall *frame)
{
    if (!frame || frame->intNum != 128 || (frame->cs & 3U) != 3U ||
        !current_task || current_task->mode != TASK_USER ||
        !current_process || !current_process->vm_env ||
        current_process->vm_env->priv != USER) {
        return -1;
    }

    process_t *parent_proc = current_process;
    process_t *child_proc = create_empty_process(parent_proc->name);

    if (!child_proc)
        return -1;

    if (proccess_copy_resources(child_proc, parent_proc) < 0) {
        discard_unstarted_process(child_proc);
        return -1;
    }

    task_t *child_task = clone_task(child_proc, current_task, frame);
    if (!child_task) {
        discard_unstarted_process(child_proc);
        return -1;
    }

    child_proc->main_task = child_task;
    child_proc->task_table[0] = child_task;
    child_proc->parent = parent_proc;
    child_proc->next_sibling = parent_proc->children;
    parent_proc->children = child_proc;
    child_task->state = TASK_READY;

    return (int)child_proc->pid;
}

static process_t *find_wait_child(process_t *parent, int pid)
{
    process_t *first_match = NULL;
    for (process_t *child = parent->children; child;
         child = child->next_sibling) {
        if (pid != -1 && child->pid != (uint32_t)pid)
            continue;
        if (child->exited)
            return child;
        if (!first_match)
            first_match = child;
    }
    return first_match;
}

static void unlink_wait_child(process_t *parent, process_t *child)
{
    process_t **link = &parent->children;
    while (*link && *link != child)
        link = &(*link)->next_sibling;
    if (*link)
        *link = child->next_sibling;
    child->parent = NULL;
    child->next_sibling = NULL;
}

int sys_waitpid(int pid, uint32_t status_address, int options)
{
    if (!current_process || !current_task || current_task->mode != TASK_USER ||
        !current_process->vm_env || current_process->vm_env->priv != USER)
        return -WAIT_ECHILD;
    if (pid == 0 || pid < -1 || (options & ~WAIT_OPTION_NOHANG))
        return -WAIT_EINVAL;

    process_t *parent = current_process;
    task_t *waiter = current_task;

    for (;;) {
        process_t *child = find_wait_child(parent, pid);
        if (!child)
            return -WAIT_ECHILD;

        if (child->exited) {
            uint32_t wait_status = child->wait_status;
            if (status_address &&
                vmm_copy_to_env(parent->vm_env, status_address, &wait_status,
                                sizeof(wait_status)) < 0)
                return -WAIT_EFAULT;

            int child_pid = (int)child->pid;
            unlink_wait_child(parent, child);
            if (child->vm_env && child->vm_env != getSupervisorVmEnv())
                vm_env_destroy(child->vm_env);
            if (child->cwd)
                inode_unref(child->cwd);
            if (process_count > 0)
                process_count--;
            kfree(child);
            return child_pid;
        }

        if (options & WAIT_OPTION_NOHANG)
            return 0;
        if (parent->waiter && parent->waiter != waiter)
            return -WAIT_EINVAL;

        parent->waiter = waiter;
        waiter->state = TASK_BLOCKED;
        int interrupted_syscall = inSyscall;
        inSyscall = -1;
        trigger_schedule();
        inSyscall = interrupted_syscall;
        if (parent->waiter == waiter)
            parent->waiter = NULL;
    }
}

static int exec_user_string_length(vm_env_t *vm_env, uint32_t user_string,
                                   uint32_t max_length, int too_long_error,
                                   uint32_t *length)
{
    uint8_t buffer[EXEC_COPY_CHUNK];
    uint32_t offset = 0;

    while (offset < max_length) {
        uint64_t address64 = (uint64_t)user_string + offset;
        if (address64 > UINT32_MAX)
            return -EXEC_EFAULT;

        uint32_t address = (uint32_t)address64;
        uint32_t page_left = PAGE_SIZE - (address & (PAGE_SIZE - 1));
        uint32_t chunk = max_length - offset;
        if (chunk > sizeof(buffer))
            chunk = sizeof(buffer);
        if (chunk > page_left)
            chunk = page_left;

        if (vmm_copy_from_user(vm_env, buffer, address, chunk) < 0)
            return -EXEC_EFAULT;

        for (uint32_t i = 0; i < chunk; i++) {
            if (buffer[i] == '\0') {
                *length = offset + i + 1;
                return 0;
            }
        }
        offset += chunk;
    }

    return -too_long_error;
}

static int collect_exec_vector(vm_env_t *vm_env, uint32_t user_vector,
                               exec_vector_t *vector, uint32_t *total_bytes)
{
    if (!user_vector)
        return -EXEC_EFAULT;

    vector->count = 0;
    for (uint32_t i = 0; i <= EXEC_MAX_VECTOR_COUNT; i++) {
        uint64_t slot64 = (uint64_t)user_vector + i * sizeof(uint32_t);
        if (slot64 > UINT32_MAX)
            return -EXEC_EFAULT;

        uint32_t string_address;
        if (vmm_copy_from_user(vm_env, &string_address, (uint32_t)slot64,
                              sizeof(string_address)) < 0)
            return -EXEC_EFAULT;
        if (!string_address)
            return 0;
        if (i == EXEC_MAX_VECTOR_COUNT)
            return -EXEC_E2BIG;

        uint32_t remaining = EXEC_MAX_ARGUMENT_BYTES - *total_bytes;
        if (!remaining)
            return -EXEC_E2BIG;

        uint32_t string_length;
        int result = exec_user_string_length(vm_env, string_address,
                                             remaining, EXEC_E2BIG,
                                             &string_length);
        if (result < 0)
            return result;

        vector->source[i] = string_address;
        vector->length[i] = string_length;
        vector->count++;
        *total_bytes += string_length;
    }

    return -EXEC_E2BIG;
}

static int copy_exec_string(vm_env_t *source_vm, vm_env_t *dest_vm,
                            uint32_t source, uint32_t dest, uint32_t length)
{
    uint8_t buffer[EXEC_COPY_CHUNK];
    uint32_t offset = 0;

    while (offset < length) {
        uint32_t source_address = source + offset;
        uint32_t dest_address = dest + offset;
        uint32_t chunk = length - offset;
        uint32_t source_page_left =
            PAGE_SIZE - (source_address & (PAGE_SIZE - 1));
        uint32_t dest_page_left = PAGE_SIZE - (dest_address & (PAGE_SIZE - 1));
        if (chunk > sizeof(buffer))
            chunk = sizeof(buffer);
        if (chunk > source_page_left)
            chunk = source_page_left;
        if (chunk > dest_page_left)
            chunk = dest_page_left;

        if (vmm_copy_from_user(source_vm, buffer, source_address, chunk) < 0 ||
            vmm_copy_to_env(dest_vm, dest_address, buffer, chunk) < 0)
            return -EXEC_EFAULT;
        offset += chunk;
    }

    const uint8_t terminator = '\0';
    if (length == 0 ||
        vmm_copy_to_env(dest_vm, dest + length - 1, &terminator, 1) < 0)
        return -EXEC_EFAULT;
    return 0;
}

static int copy_exec_vector(vm_env_t *source_vm, vm_env_t *dest_vm,
                            exec_vector_t *vector, uint32_t *stack_cursor,
                            uint32_t stack_bottom)
{
    for (uint32_t i = vector->count; i > 0; i--) {
        uint32_t index = i - 1;
        uint32_t length = vector->length[index];
        if (length > *stack_cursor - stack_bottom)
            return -EXEC_E2BIG;

        uint32_t destination = *stack_cursor - length;
        int result = copy_exec_string(source_vm, dest_vm,
                                      vector->source[index], destination,
                                      length);
        if (result < 0)
            return result;

        vector->source[index] = destination;
        *stack_cursor = destination;
    }
    return 0;
}

static int build_exec_stack(vm_env_t *source_vm, vm_env_t *dest_vm,
                            exec_vector_t *argv, exec_vector_t *envp,
                            uint32_t *user_stack_pointer)
{
    uint32_t stack_bottom = USER_STACK_TOP - USER_STACK_SIZE;
    uint32_t cursor = USER_STACK_TOP;
    uint32_t words[1 + 2 * (EXEC_MAX_VECTOR_COUNT + 1)];
    uint32_t word_count = 0;

    int result = copy_exec_vector(source_vm, dest_vm, envp, &cursor,
                                  stack_bottom);
    if (result < 0)
        return result;
    result = copy_exec_vector(source_vm, dest_vm, argv, &cursor,
                              stack_bottom);
    if (result < 0)
        return result;

    words[word_count++] = argv->count;
    for (uint32_t i = 0; i < argv->count; i++)
        words[word_count++] = argv->source[i];
    words[word_count++] = 0;
    for (uint32_t i = 0; i < envp->count; i++)
        words[word_count++] = envp->source[i];
    words[word_count++] = 0;

    uint32_t words_size = word_count * sizeof(uint32_t);
    if (words_size > cursor - stack_bottom)
        return -EXEC_E2BIG;

    uint32_t initial_stack = (cursor - words_size) & ~0xFU;
    if (initial_stack < stack_bottom ||
        vmm_copy_to_env(dest_vm, initial_stack, words, words_size) < 0)
        return -EXEC_EFAULT;

    *user_stack_pointer = initial_stack;
    return 0;
}

int sys_execve(const char *user_path, char *const user_argv[],char *const user_envp[], cpu_regs_syscall *frame)
{
    if (!frame || frame->intNum != 128 || (frame->cs & 3U) != 3U ||(frame->ss & 3U) != 3U || !current_task ||
        current_task->mode != TASK_USER || !current_process ||
        !current_process->vm_env || current_process->vm_env->priv != USER)
        return -EXEC_EINVAL;
    if (!user_path || !user_argv || !user_envp)
        return -EXEC_EFAULT;

    char path[EXEC_MAX_PATH];
    uint32_t path_length;
    int result = exec_user_string_length(current_process->vm_env,
        (uint32_t)(uintptr_t)user_path, sizeof(path), EXEC_ENAMETOOLONG,
        &path_length);
    if (result < 0)
        return result;
    if (path_length == 1)
        return -EXEC_ENOENT;
    if (vmm_copy_from_user(current_process->vm_env, path,
                           (uint32_t)(uintptr_t)user_path, path_length) < 0)
        return -EXEC_EFAULT;

    exec_vector_t argv;
    exec_vector_t envp;
    uint32_t total_argument_bytes = 0;
    result = collect_exec_vector(current_process->vm_env,
        (uint32_t)(uintptr_t)user_argv, &argv, &total_argument_bytes);
    if (result < 0)
        return result;
    result = collect_exec_vector(current_process->vm_env,
        (uint32_t)(uintptr_t)user_envp, &envp, &total_argument_bytes);
    if (result < 0)
        return result;

    vm_env_t *new_vm = allocUserVmEnv();
    if (!new_vm)
        return -EXEC_ENOMEM;

    elf_load_result_t load_result;
    result = elf_load(path, new_vm, &load_result);
    if (result < 0) {
        vm_env_destroy(new_vm);
        return result;
    }

    new_vm->vheap.start = load_result.heap_start;
    new_vm->vheap.end = load_result.heap_start;
    new_vm->vheap.current = load_result.heap_start;
    new_vm->vheap.max = USER_STACK_BASE - USER_STACK_SIZE;

    uint32_t user_stack_pointer;
    result = build_exec_stack(current_process->vm_env, new_vm, &argv, &envp,
                              &user_stack_pointer);
    if (result < 0) {
        vm_env_destroy(new_vm);
        return result;
    }

    process_t *process = current_process;
    vm_env_t *old_vm = process->vm_env;

    __asm__ volatile ("cli" : : : "memory");
    for (uint32_t i = 0; i < MAX_PROCESS_TASKS; i++) {
        task_t *task = process->task_table[i];
        if (task && task != current_task)
            task->state = TASK_EXITED;
        process->task_table[i] = NULL;
    }
    process->task_table[0] = current_task;
    process->main_task = current_task;
    current_task->user_stack_top = USER_STACK_TOP;
    current_task->mode = TASK_USER;
    process->vm_env = new_vm;
    const char *program_name = vfs_path_last(path);
    strncpy(process->name, program_name, MAX_PROCESS_NAME_LEN - 1);
    process->name[MAX_PROCESS_NAME_LEN - 1] = '\0';

    frame->edi = 0;
    frame->esi = 0;
    frame->ebp = 0;
    frame->esp_dummy = 0;
    frame->ebx = 0;
    frame->edx = 0;
    frame->ecx = 0;
    frame->eax = 0;
    frame->eip = load_result.entry;
    frame->cs = USER_CODE_SELECTOR;
    frame->eflags = INITIAL_EFLAGS;
    frame->useresp = user_stack_pointer;
    frame->ss = USER_DATA_SELECTOR;
    frame->gs = USER_DATA_SELECTOR;
    frame->fs = USER_DATA_SELECTOR;
    frame->es = USER_DATA_SELECTOR;
    frame->ds = USER_DATA_SELECTOR;

    switch_page_directory(new_vm->pd_addr);
    vm_env_destroy(old_vm);
    return 0;
}