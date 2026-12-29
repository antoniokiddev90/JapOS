#include <stdio.h>
#include <stdlib.h>
#include <time.h>
int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: sleep <seconds>\n");
        return 1;
    }
    double seconds = strtod(argv[1], NULL);
    struct timespec request;
    request.tv_sec = (time_t)seconds;
    request.tv_nsec = (long)((seconds - (double)request.tv_sec) * 1000000000.0);
    nanosleep(&request, NULL);
    return 0;
}
