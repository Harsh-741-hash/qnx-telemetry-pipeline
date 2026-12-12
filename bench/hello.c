#define _QNX_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <sys/utsname.h>

int main(void)
{
    struct utsname info;

    if (uname(&info) != 0) {
        perror("uname");
        return EXIT_FAILURE;
    }

    printf("QNX Telemetry Pipeline Target Check\n");
    printf("  sysname : %s\n", info.sysname);
    printf("  nodename: %s\n", info.nodename);
    printf("  release : %s\n", info.release);
    printf("  version : %s\n", info.version);
    printf("  machine : %s\n", info.machine);

    return EXIT_SUCCESS;
}
