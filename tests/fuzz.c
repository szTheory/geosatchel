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

typedef enum { CARTRIDGE_COLOR, CARTRIDGE_ORIGINAL } cartridge_kind;

/* The 4 MB seed joins the Color rotation for at most one case in eight. The
   Original profile accepts only the 512 KB diagnostic. */
typedef struct {
    cartridge_kind kind;
    const char *firmware_name;
    const char *cart_name;
    const char *big_cart_name; /* NULL when the target has one seed */
} cartridge_spec;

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

/* One generator step fills eight bytes, which keeps a 4 MB extension case well
   inside the 100 ms per-case bound under a sanitizer build. */
static void fill_from_prng(uint8_t *bytes, size_t size, uint64_t *state)
{
    size_t i = 0;
    while (i < size) {
        uint64_t value = next_value(state);
        for (unsigned b = 0; b < 8 && i < size; ++b, ++i)
            bytes[i] = (uint8_t)(value >> (8 * b));
    }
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

static void set_entry(uint8_t *bytes, size_t size, uint32_t entry)
{
    if (size < 0x20)
        return;
    bytes[0x1c] = (uint8_t)entry;
    bytes[0x1d] = (uint8_t)(entry >> 8);
    bytes[0x1e] = (uint8_t)(entry >> 16);
    bytes[0x1f] = (uint8_t)(entry >> 24);
}

/* Most cases use an exact geometry size; the Original profile stays at 512 KB
   apart from a small unsupported-geometry minority. */
static size_t declared_size(cartridge_kind kind, unsigned case_index, size_t seed_bytes)
{
    if (kind == CARTRIDGE_COLOR) {
        if (seed_bytes == GS_CART_32MBIT_BYTES)
            return GS_CART_32MBIT_BYTES;
        switch (case_index % 16u) {
        case 3: return GS_CART_8MBIT_BYTES;
        case 4: return GS_CART_16MBIT_BYTES;
        case 5: return GS_CART_32MBIT_BYTES;
        default: return GS_CART_BYTES;
        }
    }
    if (case_index % 16u == 3)
        return GS_CART_8MBIT_BYTES;
    return GS_CART_BYTES;
}

/* Every byte of the result is determined by (seed, case): the seed is copied,
   any extension beyond it is generated, then one to eight bytes change and the
   target-specific fields are set. The declared size always equals the
   allocated size, so the harness never lies about its buffer. */
static case_input mutate_case(cartridge_kind kind, const uint8_t *seed_buffer, size_t seed_bytes,
                              unsigned case_index, size_t out_capacity)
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
        fill_from_prng(input.bytes, input.size, &state);
        return input;
    }

    if (variant == 0) {
        /* An unmutated seed at its exact size reaches the load path. */
        input.size = seed_bytes;
    } else if (variant == 1) {
        /* One byte either side of a geometry size exercises the size gate. */
        input.size = (next_value(&state) & 1) ? seed_bytes + 1 : seed_bytes - 1;
    } else {
        input.size = declared_size(kind, case_index, seed_bytes);
    }
    CHECK(input.size <= out_capacity);
    input.bytes = malloc(input.size);
    CHECK(input.bytes != NULL);
    size_t copied = input.size < seed_bytes ? input.size : seed_bytes;
    memcpy(input.bytes, seed_buffer, copied);
    if (input.size > copied)
        fill_from_prng(input.bytes + copied, input.size - copied, &state);

    if (variant != 0) {
        unsigned changes = (unsigned)(next_value(&state) % 8) + 1;
        for (unsigned i = 0; i < changes; ++i) {
            size_t offset = (size_t)(next_value(&state) % input.size);
            input.bytes[offset] ^= (uint8_t)(next_value(&state) | 1);
        }
        if (kind == CARTRIDGE_COLOR) {
            /* The entry range and the 0x23 profile byte are the last checks
               before the image is copied, so set them explicitly. */
            switch (case_index % 8u) {
            case 0:
                set_entry(input.bytes, input.size, 0x200040u);
                if (input.size > 0x23)
                    input.bytes[0x23] = 0x10;
                break;
            case 1:
                set_entry(input.bytes, input.size, 0x200040u);
                if (input.size > 0x23)
                    input.bytes[0x23] = 0x00;
                break;
            case 2:
                set_entry(input.bytes, input.size, 0x200040u);
                if (input.size > 0x23)
                    input.bytes[0x23] = 0x20; /* unsupported profile */
                break;
            case 3:
                set_entry(input.bytes, input.size, 0x20003fu); /* one below the base */
                break;
            case 4:
                set_entry(input.bytes, input.size, 0x200041u);
                break;
            default:
                break;
            }
        } else if (input.size >= 7) {
            /* The Original profile validates the GSDI signature, version,
               profile and geometry byte before it copies the image. */
            switch (case_index % 8u) {
            case 0: input.bytes[0] = 0x00; break; /* signature */
            case 1: input.bytes[4] = 0x00; break; /* signature version */
            case 2: input.bytes[5] = 0x01; break; /* Color profile */
            case 3: input.bytes[6] = 0x00; break; /* geometry byte */
            default: break;
            }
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

static void check_case_count(unsigned cases, bool single, size_t targets)
{
    size_t expected = (single ? 1u : cases) * targets;
    /* Independent checks: a zero-case request cannot satisfy the expected
       count, and a skipped target cannot satisfy it either. */
    CHECK(cases_run > 0);
    CHECK(cases_run == expected);
}

static void run_cartridge(const char *name, const char *directory, unsigned cases, bool single,
                          unsigned case_index, uint64_t seed, const cartridge_spec *spec)
{
    uint8_t *firmware = load_fixture(directory, spec->firmware_name, GS_FIRMWARE_BYTES);
    uint8_t *cart = load_fixture(directory, spec->cart_name, GS_CART_BYTES);
    uint8_t *big = spec->big_cart_name ?
        load_fixture(directory, spec->big_cart_name, GS_CART_32MBIT_BYTES) : NULL;
    gs_machine *machine = gs_create();
    CHECK(machine != NULL);
    /* One machine per target group, reloaded with its seed cartridge first. A
       successful case mutates the machine, but every parser input is the
       separate mutated buffer below. */
    gs_status seed_status = spec->kind == CARTRIDGE_COLOR ?
        gs_load_color(machine, firmware, GS_FIRMWARE_BYTES, cart, GS_CART_BYTES) :
        gs_load_original_diagnostic(machine, firmware, GS_FIRMWARE_BYTES, cart, GS_CART_BYTES);
    CHECK(seed_status == GS_OK);

    unsigned first = single ? case_index : 0;
    unsigned count = single ? 1u : cases;
    for (unsigned i = 0; i < count; ++i) {
        unsigned index = first + i;
        if (elapsed_ms() > TOTAL_BUDGET_MS) {
            fprintf(stderr, "fuzz: total budget exceeded target=%s seed=%llu case=%u\n",
                    name, (unsigned long long)seed, index);
            exit(1);
        }
        const uint8_t *seed_buffer = cart;
        size_t seed_bytes = GS_CART_BYTES;
        if (big != NULL && index % 8u == 7u) {
            seed_buffer = big;
            seed_bytes = GS_CART_32MBIT_BYTES;
        }
        case_input input = mutate_case(spec->kind, seed_buffer, seed_bytes, index,
                                       GS_CART_MAX_BYTES + 8);
        int length = snprintf(timeout_message, sizeof timeout_message,
                              "fuzz: timeout target=%s seed=%llu case=%u\n",
                              name, (unsigned long long)seed, index);
        CHECK(length > 0 && (size_t)length < sizeof timeout_message);
        timeout_message_length = (sig_atomic_t)strlen(timeout_message);
        arm_case();
        gs_status status = spec->kind == CARTRIDGE_COLOR ?
            gs_load_color(machine, firmware, GS_FIRMWARE_BYTES, input.bytes, input.size) :
            gs_load_original_diagnostic(machine, firmware, GS_FIRMWARE_BYTES,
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
    free(big);
}

static void run_cartridge_color(const char *name, const char *directory, unsigned cases,
                                bool single, unsigned case_index, uint64_t seed)
{
    static const cartridge_spec spec = {
        CARTRIDGE_COLOR, "geosatchel-boot.bios", "boot-witness.ngc", "progress-32mbit-witness.ngc"
    };
    run_cartridge(name, directory, cases, single, case_index, seed, &spec);
}

static void run_cartridge_original(const char *name, const char *directory, unsigned cases,
                                   bool single, unsigned case_index, uint64_t seed)
{
    static const cartridge_spec spec = {
        CARTRIDGE_ORIGINAL, "original-diagnostic.bios", "original-diagnostic.ngp", NULL
    };
    run_cartridge(name, directory, cases, single, case_index, seed, &spec);
}

static void run_targets(const char *directory, unsigned cases, bool single, unsigned case_index,
                        uint64_t seed)
{
    static const target_entry targets[] = {
        {"cartridge-color", run_cartridge_color},
        {"cartridge-original", run_cartridge_original},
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
