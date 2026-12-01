

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stddef.h>

/*
 * Configure these to match your kernel's heap configuration.
 */
#define HEAP_START_ADDR  0x100000
#define HEAP_END_ADDR    0x200000

#define HEAP_START ((uintptr_t)HEAP_START_ADDR)
#define HEAP_END   ((uintptr_t)HEAP_END_ADDR)

extern void *_sbrk(ptrdiff_t increment);

static void print_size(const char *label, uintptr_t size)
{
    printf("%-24s %lu bytes (%.2f KB)\n",
           label,
           (unsigned long)size,
           (double)size / 1024.0);
}

static void check_heap(void)
{
    /*
     * Calling _sbrk(0) returns the current program break
     * without requesting additional memory.
     */
    void *current = _sbrk(0);

    if (current == (void *)-1) {
        printf("ERROR: Could not retrieve heap break\n");
        return;
    }

    uintptr_t current_addr = (uintptr_t)current;

    if (current_addr < HEAP_START || current_addr > HEAP_END) {
        printf("ERROR: Heap break outside configured bounds!\n");
       
    }

    uintptr_t total = HEAP_END - HEAP_START;
    uintptr_t used = current_addr - HEAP_START;
    uintptr_t available = HEAP_END - current_addr;

    printf("\n");
    printf("====================================\n");
    printf("           HEAP STATUS\n");
    printf("====================================\n");

    printf("Heap start:              %p\n", (void *)HEAP_START);
    printf("Current break:           %p\n", current);
    printf("Heap end:                %p\n", (void *)HEAP_END);

    printf("\n");

    print_size("Total heap capacity:", total);
    print_size("Heap space requested:", used);
    print_size("Remaining heap space:", available);

    printf("\n");

    printf("Heap usage:              %.2f%%\n",
           total ? ((double)used / total) * 100.0 : 0.0);

    printf("Heap remaining:          %.2f%%\n",
           total ? ((double)available / total) * 100.0 : 0.0);

    printf("====================================\n");
}

int main(void)
{
    check_heap();

    printf("\nTesting heap growth...\n");

    void *before = _sbrk(0);
    void *allocation = malloc(4096);
    void *after = _sbrk(0);

    if (!allocation) {
        printf("malloc(4096) failed\n");
    } else {
        printf("malloc(4096) succeeded\n");

        printf("Heap before:             %p\n", before);
        printf("Heap after:              %p\n", after);

        printf("Heap growth:             %lu bytes\n",
               (unsigned long)((uintptr_t)after -
                               (uintptr_t)before));

        free(allocation);
    }

    printf("\nHeap status after test:\n");

    check_heap();

    return 0;
}
