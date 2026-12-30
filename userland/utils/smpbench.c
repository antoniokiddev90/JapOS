#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static unsigned long long work(unsigned long long iterations, unsigned long long seed) {
    unsigned long long value = seed | 1ULL;
    for (unsigned long long i = 0; i < iterations; i++) {
        value ^= value << 13;
        value ^= value >> 7;
        value ^= value << 17;
        value += i;
    }
    return value;
}
int main(int argc, char **argv) {
    int workers = argc > 1 ? atoi(argv[1]) : 4;
    unsigned long long iterations = argc > 2 ? strtoull(argv[2], NULL, 10)
                                             : 200000000ULL;
    if (workers < 1) workers = 1;
    if (workers > 64) workers = 64;
    if (iterations == 0) iterations = 1;
    printf("smpbench: workers=%d iterations=%llu\n", workers, iterations);
    fflush(stdout);
    long long start = now_ms();
    int spawned = 0;
    for (int i = 0; i < workers; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            unsigned long long result = work(iterations, 0x9e3779b97f4a7c15ULL + (unsigned long long)i);
            printf("worker %d pid %d checksum %llu\n", i, (int)getpid(), result);
            fflush(stdout);
            _exit(0);
        }
        if (pid < 0) {
            printf("smpbench: fork failed at worker %d\n", i);
            break;
        }
        spawned++;
    }
    int failed = 0;
    for (int i = 0; i < spawned; i++) {
        int status = 0;
        pid_t pid = waitpid(-1, &status, 0);
        if (pid < 0 || status != 0) failed++;
    }
    long long elapsed = now_ms() - start;
    if (elapsed < 1) elapsed = 1;
    printf("smpbench: workers=%d elapsed_ms=%lld total_iterations=%llu failed=%d\n",
           spawned, elapsed, iterations * (unsigned long long)spawned, failed);
    return failed ? 1 : 0;
}
