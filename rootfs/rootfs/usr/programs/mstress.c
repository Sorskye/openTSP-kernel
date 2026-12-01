
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#define ALLOC_SIZE (4096)
#define MAX_ALLOCS (1024 * 1024)

int main(void)
{
    void **allocations = malloc(MAX_ALLOCS * sizeof(void *));

    if (!allocations) {
        printf("Failed to allocate tracking array\n");
        return 1;
    }

    size_t count = 0;
    size_t total = 0;

    printf("Starting heap exhaustion test\n");

    while (count < MAX_ALLOCS) {
        unsigned char *ptr = malloc(ALLOC_SIZE);

        if (!ptr) {
            printf("\nOut of memory!\n");
            break;
        }

        allocations[count] = ptr;

        /*
         * Write to every byte.
         * This forces the OS to back the virtual pages
         * with physical memory if using demand paging.
         */
        memset(ptr, (int)(count & 0xFF), ALLOC_SIZE);

        /*
         * Verify the written memory.
         */
        for (size_t i = 0; i < ALLOC_SIZE; i++) {
            if (ptr[i] != (unsigned char)(count & 0xFF)) {
                printf("\nMemory corruption detected!\n");
                printf("Allocation: %lu\n", (unsigned long)count);
                return 2;
            }
        }

        count++;
        total += ALLOC_SIZE;

        if ((count % 256) == 0) {
            printf("Allocations: %lu | Memory: %lu KB\n",
                   (unsigned long)count,
                   (unsigned long)(total / 1024));
        }
    }

    printf("\n");
    printf("================================\n");
    printf("       TEST FINISHED\n");
    printf("================================\n");

    printf("Allocations: %lu\n", (unsigned long)count);
    printf("Total allocated: %lu KB\n",
           (unsigned long)(total / 1024));

    printf("\nFreeing allocations...\n");

    for (size_t i = 0; i < count; i++)
        free(allocations[i]);

    free(allocations);

    printf("All allocations freed.\n");

    return 0;
}
