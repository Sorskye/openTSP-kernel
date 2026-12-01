#include <string.h>
#include <unistd.h>

int main(void)
{
    const char *message =
        "Hello from user space!\n";

    const char *text =
        "The kernel is running my program.";

    const char *search =
        "kernel";

    /*
     * Test our user-space strlen().
     */
    unsigned int length = strlen(message);

    write(1, message, length);

    /*
     * Test our user-space strstr().
     */
    char *found = strstr(text, search);

    if (found != 0)
    {
        const char *success =
            "strstr() found 'kernel'!\n";

        write(1, success, strlen(success));
    }
    else
    {
        const char *failure =
            "strstr() failed!\n";

        write(1, failure, strlen(failure));
    }

    return 0;
}
