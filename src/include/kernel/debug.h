#ifndef KERROR_H
#define KERROR_H
#include "lpcspeak.h"
#include "IDT.h"
void init_debug(const char* font_path);
void KeBugCheck(uint32_t code, char* caller_msg, cpu_regs_with_int_code_t *regs);
void DebugPutChar(char c);
void KeHalt();
int interrupts_disabled(void);
const char* lookup_symbol(uint32_t addr);
void debug_register_page_fault();

extern Char *interruptMessages[];

extern Char *irqMessages[];

extern Char *BugCheckMessages[];


#define ASSERT(condition) \
    do { \
        if (!(condition)) { \
            serial_print("ASSERT FAILED: %s (%s:%d)\n", #condition, __FILE__, __LINE__); \
            speaker_sound_assert(); \
            KeHalt(); \
        } \
    } while (0)

#endif


