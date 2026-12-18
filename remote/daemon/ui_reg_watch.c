/* ui_reg_watch.c —— 观察 LCD UI 窗口基址寄存器是否会变（只读） */
#include <fcntl.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>

static long long now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (long long) tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

int main(int argc, char **argv)
{
    int fd = open("/dev/mem", O_RDONLY);
    volatile unsigned int *regs;
    unsigned int last = 0;
    long long t0;
    int secs = argc > 1 ? atoi(argv[1]) : 3;

    if (fd < 0) return 1;
    regs = (volatile unsigned int *) mmap(NULL, 0x1000, PROT_READ, MAP_SHARED, fd, 0x500b0000UL);
    if (regs == MAP_FAILED) return 1;
    close(fd);
    t0 = now_ms();
    while (now_ms() - t0 < secs * 1000LL) {
        unsigned int a = regs[0x920 / 4];
        unsigned int b = regs[0x924 / 4];
        if (a != last) {
            printf("%lld ms: 0x920=0x%08x 0x924=0x%08x\n", now_ms() - t0, a, b);
            last = a;
        }
        usleep(20000);
    }
    printf("done\n");
    munmap((void *) regs, 0x1000);
    return 0;
}
