#include "args.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <errno.h>
#include <stdint.h>
#include <inttypes.h>

#ifdef __APPLE__
#include <sys/types.h>
#include <sys/sysctl.h>
#endif

static int parse_integer(const char *value, int *result)
{
    if (!value || !*value || !result)
        return -1;

    char *endptr;
    errno = 0;

    long parsed = strtol(value, &endptr, 10);

    if (errno != 0 || *endptr != '\0' ||
        parsed < 0 || parsed > INT_MAX)
        return -1;

    *result = (int)parsed;
    return 0;
}

static int parse_port(const char *value, int *result)
{
    int port;

    if (parse_integer(value, &port) < 0 ||
        port < 1 || port > 65535)
        return -1;

    *result = port;
    return 0;
}

static long get_cpu_count(void)
{
    long count = sysconf(_SC_NPROCESSORS_ONLN);

    return count > 0 ? count : -1;
}

static uint64_t get_physical_ram_bytes(void)
{
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGESIZE);

    if (pages > 0 && page_size > 0) {
        return (uint64_t)pages * (uint64_t)page_size;
    }

#ifdef __APPLE__
    uint64_t memory_size = 0;
    size_t size = sizeof(memory_size);

    if (sysctlbyname("hw.memsize", &memory_size, &size,
                     NULL, 0) == 0) {
        return memory_size;
    }
#endif

    return 0;
}

static int clamp_resources(WorkerConfig *config)
{
    long actual_cores = get_cpu_count();

    if (actual_cores <= 0) {
        fprintf(stderr, "Unable to determine available CPU cores\n");
        return -1;
    }

    if ((long)config->cores > actual_cores) {
        fprintf(stderr,
                "[WARNING] Requested cores (%d) exceed available "
                "cores (%ld). Clamping to %ld.\n",
                config->cores, actual_cores, actual_cores);

        config->cores = (int)actual_cores;
    }

    uint64_t ram_bytes = get_physical_ram_bytes();

    if (ram_bytes == 0) {
        fprintf(stderr, "Unable to determine physical RAM\n");
        return -1;
    }

    uint64_t actual_ram_mb = ram_bytes / (1024ULL * 1024ULL);

    if (actual_ram_mb == 0) {
        fprintf(stderr, "Detected physical RAM is less than 1 MB\n");
        return -1;
    }

    if ((uint64_t)config->ram_mb > actual_ram_mb) {
        int clamped_ram = actual_ram_mb > INT_MAX
                        ? INT_MAX
                        : (int)actual_ram_mb;

        fprintf(stderr,
                "[WARNING] Requested RAM (%d MB) exceeds available "
                "RAM (%" PRIu64 " MB). Clamping to %d MB.\n",
                config->ram_mb, actual_ram_mb, clamped_ram);

        config->ram_mb = clamped_ram;
    }

    return 0;
}

int parse_arguments(int argc, char *argv[], WorkerConfig *config)
{
    if (!config)
        return -1;

    config->scheduler_ip = NULL;
    config->scheduler_port = 0;
    config->cores = 0;
    config->ram_mb = 0;
    config->gpu = 0;
    config->discovery_port = 0;
    config->discovery_port_set = 0;

    int scheduler_ip_set = 0;
    int scheduler_port_set = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--scheduler-ip") == 0) {
            if (i + 1 >= argc || argv[i + 1][0] == '\0') {
                fprintf(stderr, "Missing scheduler IP\n");
                return -1;
            }

            config->scheduler_ip = argv[++i];
            scheduler_ip_set = 1;
        }
        else if (strcmp(argv[i], "--scheduler-port") == 0) {
            if (i + 1 >= argc ||
                parse_port(argv[++i], &config->scheduler_port) < 0) {
                fprintf(stderr, "Invalid scheduler port\n");
                return -1;
            }

            scheduler_port_set = 1;
        }
        else if (strcmp(argv[i], "--cores") == 0) {
            if (i + 1 >= argc ||
                parse_integer(argv[++i], &config->cores) < 0 ||
                config->cores <= 0) {
                fprintf(stderr, "Invalid cores value\n");
                return -1;
            }
        }
        else if (strcmp(argv[i], "--ram") == 0) {
            if (i + 1 >= argc ||
                parse_integer(argv[++i], &config->ram_mb) < 0 ||
                config->ram_mb <= 0) {
                fprintf(stderr, "Invalid RAM value\n");
                return -1;
            }
        }
        else if (strcmp(argv[i], "--gpu") == 0) {
            if (i + 1 >= argc ||
                parse_integer(argv[++i], &config->gpu) < 0) {
                fprintf(stderr, "Invalid GPU value\n");
                return -1;
            }
        }
        else if (strcmp(argv[i], "--discovery-port") == 0) {
            if (i + 1 >= argc ||
                parse_port(argv[++i], &config->discovery_port) < 0) {
                fprintf(stderr, "Invalid discovery port\n");
                return -1;
            }

            config->discovery_port_set = 1;
        }
        else {
            fprintf(stderr, "Unknown or incomplete argument: %s\n",
                    argv[i]);
            return -1;
        }
    }

    if (scheduler_ip_set != scheduler_port_set) {
        fprintf(stderr,
                "Fallback requires both --scheduler-ip and --scheduler-port\n");
        return -1;
    }

    if (config->cores <= 0 || config->ram_mb <= 0) {
        fprintf(stderr,
                "Both --cores and --ram must be specified and positive\n");
        return -1;
    }

    if (clamp_resources(config) < 0)
        return -1;

    return 0;
}
