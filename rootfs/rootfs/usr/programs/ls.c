
#include <fcntl.h>
#include <unistd.h>
#include <string.h>

typedef enum {
    INODE_FILE,
    INODE_DEV,
    INODE_DIR,
} inode_type_t;

typedef struct dirent {
    char name[32];
    inode_type_t type;
} dirent_t;
#define BUF_SIZE 128

int main(void)
{
    int fd = open(".", O_RDONLY);
    if (fd < 0)
        return 1;

    dirent_t entries[BUF_SIZE];

    for (;;) {
        int n = getdents(fd, entries, sizeof(entries));

        if (n == 0)
            break;

        if (n < 0) {
            close(fd);
            return 1;
        }

        int count = n / sizeof(dirent_t);

        for (int i = 0; i < count; i++) {
            int len = 0;

            while (len < sizeof(entries[i].name) &&
                   entries[i].name[len] != '\0')
                len++;

			write(STDOUT_FILENO, "$BLUE$", 6);
            write(STDOUT_FILENO, entries[i].name, len);
            write(STDOUT_FILENO, "  ", 2);
        }
    }
    
    write(STDOUT_FILENO, "\n$RESET$", 1);

    close(fd);
    return 0;
}
