// ABYSS server entry. M1: arg parsing stub; transport/sim land per issue.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv) {
    int port = 7000;
    unsigned long long seed = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--port") && i + 1 < argc) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--seed") && i + 1 < argc) seed = strtoull(argv[++i], NULL, 10);
        else { fprintf(stderr, "usage: %s --port N --seed S\n", argv[0]); return 2; }
    }
    printf("abyss-server: port %d seed %llu (M1 stub)\n", port, seed);
    return 0;
}
