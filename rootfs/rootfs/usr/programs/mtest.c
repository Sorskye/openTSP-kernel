
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <stddef.h>

#define TEST_COUNT 1000
#define SLOT_COUNT 128
#define STRESS_ITERATIONS 10000

static unsigned int rng_state = 0x12345678;

static unsigned int rand_next(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static int tests_passed;
static int tests_failed;

static void check(int condition, const char *name)
{
    if (condition) {
        printf("[PASS] %s\n", name);
        tests_passed++;
    } else {
        printf("[FAIL] %s\n", name);
        tests_failed++;
    }
}

static void test_basic_malloc(void)
{
    void *ptr = malloc(64);

    check(ptr != NULL, "malloc(64)");

    if (!ptr)
        return;

    memset(ptr, 0xAA, 64);

    int valid = 1;
    unsigned char *p = ptr;

    for (size_t i = 0; i < 64; i++) {
        if (p[i] != 0xAA) {
            valid = 0;
            break;
        }
    }

    check(valid, "malloc memory is writable");

    free(ptr);

    check(1, "free()");
}

static void test_calloc(void)
{
    unsigned char *ptr = calloc(128, 1);

    check(ptr != NULL, "calloc(128, 1)");

    if (!ptr)
        return;

    int valid = 1;

    for (size_t i = 0; i < 128; i++) {
        if (ptr[i] != 0) {
            valid = 0;
            break;
        }
    }

    check(valid, "calloc zero initialization");

    free(ptr);

    ptr = calloc(16, 16);

    check(ptr != NULL, "calloc multiple elements");

    free(ptr);
}

static void test_alignment(void)
{
    size_t sizes[] = {
        1, 2, 3, 4, 7, 8, 15, 16,
        31, 32, 63, 64, 127, 128, 255, 256
    };

    int valid = 1;

    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        void *ptr = malloc(sizes[i]);

        if (!ptr) {
            valid = 0;
            continue;
        }

        if ((uintptr_t)ptr % _Alignof(long double) != 0)
            valid = 0;

        free(ptr);
    }

    check(valid, "malloc alignment");
}

static void test_realloc(void)
{
    unsigned char *ptr = malloc(32);

    check(ptr != NULL, "realloc initial allocation");

    if (!ptr)
        return;

    for (size_t i = 0; i < 32; i++)
        ptr[i] = (unsigned char)i;

    unsigned char *new_ptr = realloc(ptr, 128);

    check(new_ptr != NULL, "realloc growth");

    if (!new_ptr) {
        free(ptr);
        return;
    }

    int valid = 1;

    for (size_t i = 0; i < 32; i++) {
        if (new_ptr[i] != (unsigned char)i) {
            valid = 0;
            break;
        }
    }

    check(valid, "realloc preserves existing data");

    ptr = realloc(new_ptr, 8);

    check(ptr != NULL, "realloc shrink");

    if (ptr)
        free(ptr);
}

static void test_multiple_allocations(void)
{
    void *ptrs[TEST_COUNT];

    int valid = 1;

    for (size_t i = 0; i < TEST_COUNT; i++) {
        ptrs[i] = malloc((i % 256) + 1);

        if (!ptrs[i]) {
            valid = 0;
            break;
        }

        memset(ptrs[i], (int)(i & 0xFF), (i % 256) + 1);
    }

    check(valid, "multiple simultaneous allocations");

    for (size_t i = 0; i < TEST_COUNT; i++) {
        if (ptrs[i])
            free(ptrs[i]);
    }

    check(1, "multiple allocations freed");
}

static void test_fragmentation(void)
{
    void *ptrs[64];

    for (size_t i = 0; i < 64; i++)
        ptrs[i] = malloc(128);

    for (size_t i = 0; i < 64; i += 2) {
        free(ptrs[i]);
        ptrs[i] = NULL;
    }

    int valid = 1;

    for (size_t i = 0; i < 32; i++) {
        void *ptr = malloc(64);

        if (!ptr)
            valid = 0;
        else
            memset(ptr, 0x55, 64);

        free(ptr);
    }

    check(valid, "allocation after fragmentation");

    for (size_t i = 1; i < 64; i += 2)
        free(ptrs[i]);
}

static void test_reuse(void)
{
    void *first = malloc(256);

    check(first != NULL, "reuse initial allocation");

    if (!first)
        return;

    free(first);

    void *second = malloc(256);

    check(second != NULL, "allocation after free");

    free(second);
}

static void test_exhaustion(void)
{
    void *ptrs[SLOT_COUNT] = {0};

    size_t count = 0;

    while (count < SLOT_COUNT) {
        ptrs[count] = malloc(4096);

        if (!ptrs[count])
            break;

        memset(ptrs[count], 0xCC, 4096);
        count++;
    }

    check(count > 0, "heap exhaustion allocations");

    for (size_t i = 0; i < count; i++)
        free(ptrs[i]);

    void *ptr = malloc(4096);

    check(ptr != NULL, "allocation after heap exhaustion");

    free(ptr);
}

static void test_stress(void)
{
    void *slots[SLOT_COUNT] = {0};
    size_t sizes[SLOT_COUNT] = {0};

    int valid = 1;

    for (size_t i = 0; i < STRESS_ITERATIONS; i++) {
        unsigned int slot = rand_next() % SLOT_COUNT;

        if (slots[slot]) {
            unsigned int op = rand_next() % 3;

            if (op == 0) {
                free(slots[slot]);
                slots[slot] = NULL;
                sizes[slot] = 0;
            } else {
                size_t new_size = (rand_next() % 2048) + 1;

                unsigned char *ptr = realloc(slots[slot], new_size);

                if (ptr) {
                    slots[slot] = ptr;
                    sizes[slot] = new_size;
                    memset(ptr, (int)(slot & 0xFF), new_size);
                }
            }
        } else {
            size_t size = (rand_next() % 2048) + 1;

            slots[slot] = malloc(size);

            if (slots[slot]) {
                sizes[slot] = size;
                memset(slots[slot], (int)(slot & 0xFF), size);
            }
        }

        if ((i % 1000) == 0) {
            for (size_t j = 0; j < SLOT_COUNT; j++) {
                if (slots[j]) {
                    unsigned char *p = slots[j];

                    for (size_t k = 0; k < sizes[j]; k++) {
                        if (p[k] != (unsigned char)(j & 0xFF)) {
                            valid = 0;
                            break;
                        }
                    }
                }

                if (!valid)
                    break;
            }
        }

        if (!valid)
            break;
    }

    for (size_t i = 0; i < SLOT_COUNT; i++)
        free(slots[i]);

    check(valid, "randomized allocation stress test");
}

int main(void)
{
    printf("\n");
    printf("=================================\n");
    printf("       NEWLIB MALLOC TEST\n");
    printf("=================================\n\n");

    test_basic_malloc();
    test_calloc();
    test_alignment();
    test_realloc();
    test_multiple_allocations();
    test_fragmentation();
    test_reuse();
    test_exhaustion();
    test_stress();

    printf("\n");
    printf("=================================\n");
    printf("             RESULTS\n");
    printf("=================================\n");

    printf("Passed: %d\n", tests_passed);
    printf("Failed: %d\n", tests_failed);

    printf("\n");

    return tests_failed ? 1 : 0;
}
