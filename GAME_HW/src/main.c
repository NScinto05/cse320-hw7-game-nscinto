#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>

#include "global.h"
#include "log.h"
#include "server.h"

static int parse_num(const char *str, unsigned long min, unsigned long max, unsigned long *out) {
    if (!str || !*str) return -1;
    for (const char *p = str; *p; ++p) if (*p < '0' || *p > '9') return -1;
    char *end;
    errno = 0;
    unsigned long value = strtoul(str, &end, 10);
    if (errno == ERANGE || *end || value < min || value > max) return -1;
    *out = value;
    return 0;
}

int main(int argc, char **argv)
{
    server_config_t cfg = { .port = NULL, .map_path = NULL, .tick_rate = DEFAULT_TICK_RATE, 
        .workers = DEFAULT_WORKERS, .duration = 0, .seed = (unsigned int)time(NULL), .verbose = 0 };
    int opt;
    unsigned long value;
    opterr = 0;
    while ((opt = getopt(argc, argv, ":hp:m:t:w:d:s:v")) != -1) {
        switch (opt) {
            case 'h': PRINT_USAGE(argv[0]); return EXIT_SUCCESS;
            case 'p': if (parse_num(optarg, 1, 65535, &value) == -1) goto bad_val; 
                          cfg.port=optarg; break;
            case 'm': cfg.map_path = optarg; break;
            case 't': if (parse_num(optarg, 1, MAX_TICK_RATE, &value) == -1) goto bad_val; 
                          cfg.tick_rate =(int)value; break;
            case 'w': if (parse_num(optarg, 1, MAX_WORKERS, &value) == -1) goto bad_val;
                          cfg.workers = (int)value; break;
            case 'd': if (parse_num(optarg, 0, INT_MAX, &value) == -1) goto bad_val;
                          cfg.duration = (int)value; break;
            case 's': if (parse_num(optarg, 0, UINT_MAX, &value) == -1) goto bad_val;
                          cfg.seed = (unsigned int)value; break;
            case 'v': cfg.verbose = 1; break;
            case ':': PRINT_ERROR_REQUIRES_ARG(optopt); return EXIT_FAILURE;
            case '?': PRINT_ERROR_UNKNOWN_OPTION(optopt); return EXIT_FAILURE;
        }
    }
    if (optind < argc) { 
        fprintf(stderr, "Error: Unexpected argument %s\n", argv[optind]); 
        return EXIT_FAILURE; 
    }
    if (!cfg.port) { PRINT_ERROR_MISSING_PORT(); return EXIT_FAILURE; }
    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) { perror("signal"); return EXIT_FAILURE; }
    log_init(cfg.verbose);
    if (cfg.map_path) { 
        game_map_t map; 
        if (game_load_map(cfg.map_path, &map) == -1) { PRINT_ERROR_MAP(cfg.map_path); return EXIT_FAILURE;}
    }
        
    server_t server;

    if (server_init(&server, &cfg) == -1) {
        PRINT_ERROR_LISTEN(cfg.port);
        return EXIT_FAILURE;
    }

    PRINT_LISTENING(cfg.port, cfg.tick_rate, cfg.workers);
    fflush(stdout);
    server_run(&server);
    server_destroy(&server);
    return EXIT_SUCCESS;
bad_val:
    PRINT_ERROR_BAD_VALUE(opt, optarg);
    return EXIT_FAILURE;
}
