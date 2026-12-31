/* memfill PROCESSES MB: each process takes MB of memory, keeps it from being swapped out, fills it and reads it back twice. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/mman.h>

int main(int argc, char **argv) {
    int n = atoi(argv[1]), i, round, bad = 0, status;
    size_t words = (size_t)atoi(argv[2]) << 18, w;
    for (i = 0; i < n; ++i)
        if (fork() == 0) {
            unsigned *m = (unsigned *)malloc(words * 4), seed = 0x9E3779B1u * (i + 1);
            int wrong = 0;
            if (!m || mpin((caddr_t)m, words * 4)) { perror("BAD memory"); _exit(1); }
            for (round = 0; round < 2; ++round) {
                for (w = 0; w < words; ++w) m[w] = (w * 0x01000193u) ^ seed ^ round;
                sleep(2);
                for (w = 0; w < words; ++w) wrong += m[w] != ((w * 0x01000193u) ^ seed ^ round);
            }
            printf("%s process %d: %d MB, %d wrong\n", wrong ? "BAD" : "ok", i, atoi(argv[2]), wrong);
            fflush(stdout);
            _exit(wrong != 0);
        }
    while (wait(&status) > 0) bad += status != 0;
    printf("%s all %d processes\n", bad ? "BAD" : "ok", n);
    return bad;
}
