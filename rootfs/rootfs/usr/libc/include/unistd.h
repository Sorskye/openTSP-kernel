#ifndef OPENTSP_UNISTD_H
#define OPENTSP_UNISTD_H

#include_next <unistd.h>

void yield(void);
int getdents(int fd, void *buffer, size_t size);

#endif
