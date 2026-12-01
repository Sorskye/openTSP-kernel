#include <stdio.h>

typedef void (*entry_t)(void);
#define KADDR 0xC0800000U

int main()
{
	
	char* PROJECT_NAME = "openTSP";
	uint32_t i = 0;
	while (1){
		printf("welcome to %s from userspace! iteration: %d\n", PROJECT_NAME, i);
		i++;
		
		if (i > 10000){
			break;
		}
	}
	
	

	void test_read(void)
	{
		volatile unsigned int *p = (volatile unsigned int *)KADDR;
		unsigned int x = *p;          // should page-fault from user mode
		(void)x;
	}

	void test_write(void)
	{
		volatile unsigned int *p = (volatile unsigned int *)KADDR;
		*p = 0xDEADBEEF;              // should page-fault from user mode
	}

	void test_exec(void)
	{
		((void (*)(void))KADDR)();    // should page-fault (instruction fetch)
	}
	
	printf("testing read..\n");
	test_read();
	
	printf("testing write..\n");
	test_write();
	
	printf("testing exec..\n");
	test_exec();
		
    return 0;
}
