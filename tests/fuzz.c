/* The cartridge loaders take untrusted bytes, so feed them deterministic
   mutations of the authored fixtures. The corpus is generated from (seed,
   case) with a counter-based generator: nothing binary is committed, and a
   failing case replays exactly with --seed S --case I. A crash, a hang, a
   bound overrun or a sanitizer report is the failure. */
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE /* mkdtemp */
#include "save.h"

#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

#define GOLDEN UINT64_C(0x9e3779b97f4a7c15)
#define CASE_MICROSECONDS 100000 /* the per-case bound */
#define TOTAL_BUDGET_MS 60000
#define MEMORY_LIMIT_BYTES 268435456

#if defined(__SANITIZE_ADDRESS__)
#define GS_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define GS_ASAN 1
#endif
#endif

typedef struct {
    uint8_t *bytes;
    size_t size;
} case_input;

typedef void (*group_fn)(const char *name, const char *directory, unsigned cases, bool single,
                         unsigned case_index, uint64_t seed);

typedef struct {
    const char *name;
    group_fn run;
} target_entry;

static uint64_t g_seed = 1;
static size_t cases_run;
static size_t target_count;
static struct timespec run_start;
static char timeout_message[192];
static volatile sig_atomic_t timeout_message_length;

/* splitmix64: fixed, portable and stateless between cases. The libc random
   number generator and the wall clock are never used for case bytes. */
static uint64_t mix(uint64_t x)
{
    x += GOLDEN;
    x = (x ^ (x >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    x = (x ^ (x >> 27)) * UINT64_C(0x94d049bb133111eb);
    return x ^ (x >> 31);
}

static uint64_t next_value(uint64_t *state)
{
    uint64_t value = mix(*state);
    *state += GOLDEN;
    return value;
}

static uint8_t *load_fixture(const char *directory, const char *name, size_t expected_bytes)
{
    char path[1024];
    int length = snprintf(path, sizeof path, "%s/%s", directory, name);
    CHECK(length > 0 && (size_t)length < sizeof path);
    FILE *file = fopen(path, "rb");
    CHECK(file != NULL);
    uint8_t *buffer = malloc(expected_bytes);
    CHECK(buffer != NULL);
    CHECK(fread(buffer, 1, expected_bytes, file) == expected_bytes);
    CHECK(fgetc(file) == EOF); /* a longer file is a fixture defect */
    CHECK(fclose(file) == 0);
    return buffer;
}

/* Every byte of the result is determined by (seed, case): the seed is copied,
   any extension beyond it is generated, then one to eight bytes change. The
   declared size always equals the allocated size, so the harness never lies
   about its buffer. */
static case_input mutate_case(const uint8_t *seed_buffer, size_t seed_bytes, unsigned case_index,
                              size_t out_capacity)
{
    case_input input;
    uint64_t state = mix(g_seed ^ ((uint64_t)case_index * GOLDEN));
    unsigned variant = case_index % 16u;

    if (variant == 2) {
        /* A fully random buffer, sized up to just past the largest geometry. */
        input.size = (size_t)(next_value(&state) % (GS_CART_MAX_BYTES + 8)) + 1;
        CHECK(input.size <= out_capacity);
        input.bytes = malloc(input.size);
        CHECK(input.bytes != NULL);
        for (size_t i = 0; i < input.size; ++i)
            input.bytes[i] = (uint8_t)next_value(&state);
        return input;
    }

    if (variant == 1) {
        /* One to eight bytes below or above the seed size. */
        size_t delta = (size_t)(next_value(&state) % 8) + 1;
        if (next_value(&state) & 1)
            input.size = seed_bytes + delta;
        else
            input.size = seed_bytes > delta ? seed_bytes - delta : seed_bytes - 1;
    } else {
        input.size = seed_bytes;
    }
    CHECK(input.size <= out_capacity);
    input.bytes = malloc(input.size);
    CHECK(input.bytes != NULL);
    size_t copied = input.size < seed_bytes ? input.size : seed_bytes;
    memcpy(input.bytes, seed_buffer, copied);
    for (size_t i = copied; i < input.size; ++i)
        input.bytes[i] = (uint8_t)next_value(&state);

    if (variant != 0) {
        unsigned changes = (unsigned)(next_value(&state) % 8) + 1;
        for (unsigned i = 0; i < changes; ++i) {
            size_t offset = (size_t)(next_value(&state) % input.size);
            input.bytes[offset] ^= (uint8_t)(next_value(&state) | 1);
        }
    }
    return input;
}

static void on_alarm(int sig)
{
    (void)sig;
    if (timeout_message_length > 0) {
        ssize_t written = write(STDERR_FILENO, timeout_message, (size_t)timeout_message_length);
        (void)written;
    }
    _exit(3);
}

/* The repeating interval form fires on this macOS host where a one-shot does
   not; it is disarmed after every call. */
static void arm_case(void)
{
    struct itimerval timer;
    memset(&timer, 0, sizeof timer);
    timer.it_value.tv_usec = CASE_MICROSECONDS;
    timer.it_interval.tv_usec = CASE_MICROSECONDS;
    CHECK(setitimer(ITIMER_REAL, &timer, NULL) == 0);
}

static void disarm_case(void)
{
    struct itimerval timer;
    memset(&timer, 0, sizeof timer);
    setitimer(ITIMER_REAL, &timer, NULL);
}

static long long elapsed_ms(void)
{
    struct timespec now;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
    return (long long)(now.tv_sec - run_start.tv_sec) * 1000LL +
           (long long)(now.tv_nsec - run_start.tv_nsec) / 1000000LL;
}

/* ASan reserves a very large shadow address space, so an RLIMIT_AS bound
   aborts it before main runs. The plain build enforces the bound; macOS
   cannot set it at all, so a local run warns instead of failing. */
static void apply_memory_limit(void)
{
#if defined(GS_ASAN)
    puts("memory-limit=skipped-asan");
#else
    struct rlimit limit;
    limit.rlim_cur = MEMORY_LIMIT_BYTES;
    limit.rlim_max = MEMORY_LIMIT_BYTES;
    if (setrlimit(RLIMIT_AS, &limit) == 0) {
        puts("memory-limit=256MB");
    } else {
        puts("memory-limit=unavailable");
        const char *required = getenv("GS_FUZZ_REQUIRE_LIMITS");
        if (required && *required) {
            fprintf(stderr, "fuzz: the memory limit could not be applied\n");
            exit(1);
        }
        fprintf(stderr, "fuzz: warning: the memory limit is unavailable on this host\n");
    }
#endif
}

static void check_case_count(unsigned cases, bool single, size_t target_count)
{
    size_t expected = (single ? 1u : cases) * target_count;
    /* Independent checks: a zero-case request cannot satisfy the expected
       count, and a skipped target cannot satisfy it either. */
    CHECK(cases_run > 0);
    CHECK(cases_run == expected);
}

static void run_cartridge_color(const char *name, const char *directory, unsigned cases, bool single,
                                unsigned case_index, uint64_t seed)
{
    uint8_t *firmware = load_fixture(directory, "geosatchel-boot.bios", GS_FIRMWARE_BYTES);
    uint8_t *cart = load_fixture(directory, "boot-witness.ngc", GS_CART_BYTES);
    gs_machine *machine = gs_create();
    CHECK(machine != NULL);
    /* One machine per target group, seeded once. A successful case mutates the
       machine, but every parser input is the separate mutated buffer below. */
    CHECK(gs_load_color(machine, firmware, GS_FIRMWARE_BYTES, cart, GS_CART_BYTES) == GS_OK);

    unsigned first = single ? case_index : 0;
    unsigned count = single ? 1u : cases;
    for (unsigned i = 0; i < count; ++i) {
        unsigned index = first + i;
        if (elapsed_ms() > TOTAL_BUDGET_MS) {
            fprintf(stderr, "fuzz: total budget exceeded target=%s seed=%llu case=%u\n",
                    name, (unsigned long long)seed, index);
            exit(1);
        }
        case_input input = mutate_case(cart, GS_CART_BYTES, index, GS_CART_MAX_BYTES + 8);
        int length = snprintf(timeout_message, sizeof timeout_message,
                              "fuzz: timeout target=%s seed=%llu case=%u\n",
                              name, (unsigned long long)seed, index);
        CHECK(length > 0 && (size_t)length < sizeof timeout_message);
        timeout_message_length = (sig_atomic_t)strlen(timeout_message);
        arm_case();
        gs_status status = gs_load_color(machine, firmware, GS_FIRMWARE_BYTES,
                                         input.bytes, input.size);
        disarm_case();
        timeout_message_length = 0;
        (void)status; /* any status is survival; a crash or hang is the failure */
        ++cases_run;
        free(input.bytes);
    }

    gs_destroy(machine);
    free(firmware);
    free(cart);
}

static void run_targets(const char *directory, unsigned cases, bool single, unsigned case_index,
                        uint64_t seed)
{
    static const target_entry targets[] = {
        {"cartridge-color", run_cartridge_color},
    };
    target_count = sizeof targets / sizeof targets[0];
    for (size_t i = 0; i < target_count; ++i)
        targets[i].run(targets[i].name, directory, cases, single, case_index, seed);
    check_case_count(cases, single, target_count);
}

static void usage(const char *program)
{
    fprintf(stderr, "usage: %s <fixture-directory> [--seed N] [--cases N] [--case I]\n", program);
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        usage(argv[0]);
        return 2;
    }
    const char *directory = argv[1];
    if (access(directory, R_OK) != 0) {
        usage(argv[0]);
        return 2;
    }
    unsigned cases = 200;
    bool single = false;
    unsigned case_index = 0;
    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            g_seed = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--cases") == 0 && i + 1 < argc) {
            cases = (unsigned)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            single = true;
            case_index = (unsigned)strtoul(argv[++i], NULL, 10);
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = on_alarm;
    sigemptyset(&action.sa_mask);
    CHECK(sigaction(SIGALRM, &action, NULL) == 0);

    apply_memory_limit();
    CHECK(clock_gettime(CLOCK_MONOTONIC, &run_start) == 0);
    run_targets(directory, cases, single, case_index, g_seed);

    printf("fuzz: cases=%zu targets=%zu seed=%llu elapsed_ms=%lld\n", cases_run, target_count,
           (unsigned long long)g_seed, elapsed_ms());
    puts("fuzz: passed");
    return 0;
}
