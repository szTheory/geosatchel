/* The cartridge loaders take untrusted bytes, so feed them deterministic
   mutations of the authored fixtures. The corpus is generated from (seed,
   case) with a counter-based generator: nothing binary is committed, and a
   failing case replays exactly with --seed S --case I. A crash, a hang, a
   bound overrun or a sanitizer report is the failure. */
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE /* MAP_ANONYMOUS on glibc < 2.39 */
#define _DARWIN_C_SOURCE /* mkdtemp */
#include "pocket.h"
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
/* The per-case bound catches a true hang. It is generous on purpose: a loaded
   host can deschedule a case past 100 ms, and the 60 s total budget below is
   what catches a run that is genuinely stuck. */
#define CASE_MICROSECONDS 1000000 /* the per-case hang bound */
#define TOTAL_BUDGET_MS 60000
#define MEMORY_LIMIT_BYTES 268435456

/* The console state layout from src/console.c: an eight-byte header, 16 KB of
   RAM, the I/O block and the CPU registers. The console file adds a 72-byte
   header; the save file adds its own 72-byte header. */
enum {
    CONSOLE_RAM_AT = 8,
    CONSOLE_IO_AT = CONSOLE_RAM_AT + 0x4000,
    CONSOLE_CPU_AT = CONSOLE_IO_AT + 0xc0,
    CONSOLE_FILE_HEADER = 72,
    CONSOLE_FILE_BYTES = CONSOLE_FILE_HEADER + GS_CONSOLE_BYTES,
    SAVE_FILE_HEADER = 72,
    SAVE_FILE_BYTES = SAVE_FILE_HEADER + GS_CART_BYTES
};
_Static_assert(CONSOLE_FILE_BYTES == 16811, "console file size");
_Static_assert(SAVE_FILE_BYTES == 524360, "save file size");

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
static char crash_message[192];
static volatile sig_atomic_t crash_message_length;
static char plant_message[128];
static volatile sig_atomic_t plant_message_length;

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
   well inside the per-case hang bound under a sanitizer build. */
static void fill_from_prng(uint8_t *bytes, size_t size, uint64_t *state)
{
    size_t i = 0;
    while (i < size) {
        uint64_t value = next_value(state);
        for (unsigned b = 0; b < 8 && i < size; ++b, ++i)
            bytes[i] = (uint8_t)(value >> (8 * b));
    }
}

static uint8_t *read_file(const char *path, size_t expected_bytes)
{
    FILE *file = fopen(path, "rb");
    CHECK(file != NULL);
    uint8_t *buffer = malloc(expected_bytes);
    CHECK(buffer != NULL);
    CHECK(fread(buffer, 1, expected_bytes, file) == expected_bytes);
    CHECK(fgetc(file) == EOF); /* a longer file is a seed defect */
    CHECK(fclose(file) == 0);
    return buffer;
}

static uint8_t *load_fixture(const char *directory, const char *name, size_t expected_bytes)
{
    char path[1024];
    int length = snprintf(path, sizeof path, "%s/%s", directory, name);
    CHECK(length > 0 && (size_t)length < sizeof path);
    return read_file(path, expected_bytes);
}

static void write_file(const char *path, const uint8_t *bytes, size_t size)
{
    FILE *file = fopen(path, "wb");
    CHECK(file != NULL);
    CHECK(fwrite(bytes, 1, size, file) == size);
    CHECK(fclose(file) == 0);
}

/* Removes the target file and its private directory. */
static void cleanup_temp_dir(const char *file_path, const char *directory)
{
    CHECK(unlink(file_path) == 0);
    CHECK(rmdir(directory) == 0);
}

/* Creates a private directory under TMPDIR, the same root the gate uses. */
static void make_temp_dir(char *root, size_t size, const char *kind)
{
    const char *tmp = getenv("TMPDIR");
    if (tmp == NULL || *tmp == '\0')
        tmp = "/tmp";
    int length = snprintf(root, size, "%s/geosatchel-fuzz-%s-XXXXXX", tmp, kind);
    CHECK(length > 0 && (size_t)length < size);
    CHECK(mkdtemp(root) != NULL);
}

/* Maps a buffer whose declared size spills one byte into a PROT_NONE guard
   page, so a parser that reads every declared byte takes a fatal signal. The
   accessible region is declared_bytes - 1 bytes and starts at guard -
   accessible; a read of the last declared byte faults. */
static uint8_t *guard_input(size_t declared_bytes)
{
    CHECK(declared_bytes > 0);
    long page = sysconf(_SC_PAGESIZE);
    CHECK(page > 0);
    size_t accessible = declared_bytes - 1;
    size_t pages = (accessible + (size_t)page - 1) / (size_t)page + 1;
    uint8_t *base = mmap(NULL, pages * (size_t)page, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(base != MAP_FAILED);
    uint8_t *guard = base + (pages - 1) * (size_t)page;
    CHECK(mprotect(guard, (size_t)page, PROT_NONE) == 0);
    return guard - accessible;
}

/* The documented flash program sequence marks the cartridge changed, so the
   next flush writes a file. The fixture byte at 0x10000 is erased (0xff). */
static void change_flash(gs_machine *machine, const uint8_t *cart)
{
    CHECK(cart[0x10000] == 0xff);
    gs_flash_write(machine, 0x5555, 0xaa);
    gs_flash_write(machine, 0x2aaa, 0x55);
    gs_flash_write(machine, 0x5555, 0xa0);
    gs_flash_write(machine, 0x10000, 0xfe);
    CHECK(gs_flash_changed(machine));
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
        /* One byte either side of every geometry size exercises the size gate;
           the choice is independent of the seed's own size. */
        static const size_t geometry[] = {GS_CART_BYTES, GS_CART_8MBIT_BYTES,
                                          GS_CART_16MBIT_BYTES, GS_CART_32MBIT_BYTES};
        size_t base = geometry[(case_index / 16u) % 4u];
        input.size = (next_value(&state) & 1) ? base + 1 : base - 1;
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
    timer.it_value.tv_sec = CASE_MICROSECONDS / 1000000;
    timer.it_value.tv_usec = CASE_MICROSECONDS % 1000000;
    timer.it_interval = timer.it_value;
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

/* The fatal-signal handler for a corpus crash: format the attribution before
   the call, then write and re-raise with only async-signal-safe calls. It is
   not installed under ASan so ASan's own report is not replaced. */
static void report_failure(const char *target, unsigned case_index)
{
    int length = snprintf(crash_message, sizeof crash_message,
                          "fuzz: crash target=%s seed=%llu case=%u\n",
                          target, (unsigned long long)g_seed, case_index);
    CHECK(length > 0 && (size_t)length < sizeof crash_message);
    crash_message_length = (sig_atomic_t)strlen(crash_message);
}

#if !defined(GS_ASAN)
static void on_crash(int sig)
{
    if (crash_message_length > 0) {
        ssize_t written = write(STDERR_FILENO, crash_message, (size_t)crash_message_length);
        (void)written;
    }
    signal(sig, SIG_DFL);
    raise(sig);
}
#endif

/* A plant faults the parser on purpose; the marker names the target and is
   formatted before the handler is installed. */
static void on_plant_fault(int sig)
{
    if (plant_message_length > 0) {
        ssize_t written = write(STDERR_FILENO, plant_message, (size_t)plant_message_length);
        (void)written;
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

static void install_signal_handler(void (*handler)(int))
{
    static const int fatal[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = handler;
    sigemptyset(&action.sa_mask);
    for (size_t i = 0; i < sizeof fatal / sizeof fatal[0]; ++i)
        CHECK(sigaction(fatal[i], &action, NULL) == 0);
}

static void install_plant_handlers(void)
{
    install_signal_handler(on_plant_fault);
}

static void install_crash_handler(void)
{
#if !defined(GS_ASAN)
    install_signal_handler(on_crash);
#endif
}

/* Each plant places a declared buffer so its last byte lies in a guard page and
   then runs the target. The read of the last declared byte faults; if the
   target returns instead, the plant is not detecting the malformed input. */
static void plant_cartridge(const char *directory)
{
    uint8_t *firmware = load_fixture(directory, "geosatchel-boot.bios", GS_FIRMWARE_BYTES);
    gs_machine *machine = gs_create();
    CHECK(machine != NULL);
    uint8_t *input = guard_input(GS_CART_BYTES);
    /* Pass every validation check so the image copy reaches the guard. */
    set_entry(input, GS_CART_BYTES, 0x200040u);
    input[0x23] = 0x10;
    (void)gs_load_color(machine, firmware, GS_FIRMWARE_BYTES, input, GS_CART_BYTES);
    gs_destroy(machine);
    free(firmware);
}

static void plant_console(const char *directory)
{
    uint8_t *firmware = load_fixture(directory, "geosatchel-boot.bios", GS_FIRMWARE_BYTES);
    uint8_t *cart = load_fixture(directory, "boot-witness.ngc", GS_CART_BYTES);
    gs_machine *machine = gs_create();
    CHECK(machine != NULL);
    CHECK(gs_load_color(machine, firmware, GS_FIRMWARE_BYTES, cart, GS_CART_BYTES) == GS_OK);
    uint8_t *input = guard_input(GS_CONSOLE_BYTES);
    /* Pass the header checks so the CPU copy reaches the guard. */
    input[0] = 'G';
    input[1] = 'S';
    input[2] = 'C';
    input[3] = 'S';
    input[4] = GS_CONSOLE_VERSION;
    input[5] = input[6] = input[7] = 0;
    input[CONSOLE_IO_AT + 0xb8] = 0xaa;
    input[CONSOLE_IO_AT + 0xb9] = 0xaa;
    (void)gs_console_restore(machine, input, GS_CONSOLE_BYTES);
    gs_destroy(machine);
    free(firmware);
    free(cart);
}

static void plant_save(const char *directory)
{
    uint8_t *firmware = load_fixture(directory, "geosatchel-boot.bios", GS_FIRMWARE_BYTES);
    uint8_t *cart = load_fixture(directory, "boot-witness.ngc", GS_CART_BYTES);
    gs_machine *machine = gs_create();
    CHECK(machine != NULL);
    CHECK(gs_load_color(machine, firmware, GS_FIRMWARE_BYTES, cart, GS_CART_BYTES) == GS_OK);
    /* The hash at save.c:82 runs before any path is allocated or file written,
       so the fault leaves only this empty directory behind. */
    char root[1024];
    make_temp_dir(root, sizeof root, "plant");
    uint8_t *input = guard_input(GS_CART_BYTES);
    gs_save save = {0};
    (void)gs_save_open(&save, root, machine, input, GS_CART_BYTES);
    gs_save_close(&save);
    gs_destroy(machine);
    free(firmware);
    free(cart);
}

static void run_plant(const char *target, const char *directory)
{
    int length = snprintf(plant_message, sizeof plant_message,
                          "fuzz: plant=%s faulted\n", target);
    CHECK(length > 0 && (size_t)length < sizeof plant_message);
    plant_message_length = (sig_atomic_t)strlen(plant_message);
    install_plant_handlers();
    if (strcmp(target, "cartridge") == 0)
        plant_cartridge(directory);
    else if (strcmp(target, "console") == 0)
        plant_console(directory);
    else
        plant_save(directory);
    fprintf(stderr, "fuzz: plant=%s did not fault\n", target);
    exit(1);
}

static void check_zero_cases(void)
{
    if (!(cases_run > 0)) {
        fputs("fuzz: no cases ran\n", stderr);
        exit(1);
    }
}

static void check_case_count(unsigned cases, bool single, size_t targets)
{
    size_t expected = (single ? 1u : cases) * targets;
    /* Independent checks: a zero-case request cannot satisfy the expected
       count, and a skipped target cannot satisfy it either. */
    check_zero_cases();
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
        report_failure(name, index);
        arm_case();
        gs_status status = spec->kind == CARTRIDGE_COLOR ?
            gs_load_color(machine, firmware, GS_FIRMWARE_BYTES, input.bytes, input.size) :
            gs_load_original_diagnostic(machine, firmware, GS_FIRMWARE_BYTES,
                                        input.bytes, input.size);
        disarm_case();
        timeout_message_length = 0;
        crash_message_length = 0;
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

/* The same direct-field technique as tests/native.c: a powered-off console
   with a firmware PC, a valid stack and the standby I/O bytes. The seed is
   produced by gs_console_save, never by synthesizing the header. */
static void build_console_seed(gs_machine *machine, const uint8_t *firmware,
                               const uint8_t *cart, uint8_t state[GS_CONSOLE_BYTES])
{
    CHECK(gs_load_color(machine, firmware, GS_FIRMWARE_BYTES, cart, GS_CART_BYTES) == GS_OK);
    CHECK(gs_reset(machine) == GS_OK);
    gs_main_cpu *cpu = &machine->run.main;
    cpu->halted = true;
    cpu->pc = 0xff1128;
    cpu->sp = 0x6c00;
    cpu->sr = 0xdb91;
    cpu->alternate_flags = 0x5a;
    cpu->bank[3][2] = UINT32_C(0x89abcdef);
    cpu->dma_mode[3] = 0x10;
    machine->run.ram[0x2f87] = 1;
    machine->run.ram[0x3fff] = 0x77;
    machine->run.io[0xb8] = machine->run.io[0xb9] = 0xaa;
    CHECK(gs_console_save(machine, state, GS_CONSOLE_BYTES) == GS_OK);
}

/* One byte either side of the state size is the size-gate minority. */
static size_t console_restore_size(unsigned index)
{
    if (index % 8u != 7u)
        return GS_CONSOLE_BYTES;
    return (index & 8u) ? GS_CONSOLE_BYTES + 1u : GS_CONSOLE_BYTES - 1u;
}

/* Every byte is determined by (seed, case). One case in four is the untouched
   seed at the exact size, one in four changes RAM only (which the parser does
   not validate), and the rest change a field the parser rejects. */
static case_input console_restore_case(const uint8_t *seed_state, unsigned index)
{
    case_input input;
    uint64_t state = mix(g_seed ^ ((uint64_t)index * GOLDEN));
    unsigned variant = index % 4u;
    input.size = console_restore_size(index);
    input.bytes = malloc(input.size);
    CHECK(input.bytes != NULL);
    size_t copied = input.size < GS_CONSOLE_BYTES ? input.size : GS_CONSOLE_BYTES;
    memcpy(input.bytes, seed_state, copied);
    if (input.size > copied)
        fill_from_prng(input.bytes + copied, input.size - copied, &state);

    if (variant == 1) {
        /* RAM only: the restore path runs and succeeds with new RAM. */
        unsigned changes = (unsigned)(next_value(&state) % 8u) + 1u;
        for (unsigned i = 0; i < changes; ++i) {
            size_t offset = CONSOLE_RAM_AT +
                (size_t)(next_value(&state) % (size_t)(CONSOLE_IO_AT - CONSOLE_RAM_AT));
            input.bytes[offset] ^= (uint8_t)(next_value(&state) | 1u);
        }
    } else if (variant != 0) {
        unsigned changes = (unsigned)(next_value(&state) % 8u) + 1u;
        for (unsigned i = 0; i < changes; ++i) {
            size_t offset = (size_t)(next_value(&state) % input.size);
            input.bytes[offset] ^= (uint8_t)(next_value(&state) | 1u);
        }
        /* Explicitly touch one validated field so the rejection path is certain. */
        switch ((unsigned)(next_value(&state) % 6u)) {
        case 0: input.bytes[0] ^= 1u; break; /* GSCS magic */
        case 1: input.bytes[4] = (uint8_t)(GS_CONSOLE_VERSION + 1); break;
        case 2: input.bytes[5 + (size_t)(next_value(&state) % 3u)] = 1u; break;
        case 3: input.bytes[CONSOLE_IO_AT + 0xb8] = 0x55; break; /* not standby */
        case 4: input.bytes[CONSOLE_IO_AT + 0xb9] = 0x55; break;
        default: {
            uint32_t pc = FIRMWARE_BASE - 1; /* below the firmware bound */
            for (unsigned b = 0; b < 4; ++b)
                input.bytes[CONSOLE_CPU_AT + b] = (uint8_t)(pc >> (8 * b));
            break;
        }
        }
    }
    return input;
}

static void run_console_restore(const char *name, const char *directory, unsigned cases,
                                bool single, unsigned case_index, uint64_t seed)
{
    uint8_t *firmware = load_fixture(directory, "geosatchel-boot.bios", GS_FIRMWARE_BYTES);
    uint8_t *cart = load_fixture(directory, "boot-witness.ngc", GS_CART_BYTES);
    gs_machine *machine = gs_create();
    CHECK(machine != NULL);
    uint8_t seed_state[GS_CONSOLE_BYTES];
    build_console_seed(machine, firmware, cart, seed_state);

    unsigned first = single ? case_index : 0;
    unsigned count = single ? 1u : cases;
    for (unsigned i = 0; i < count; ++i) {
        unsigned index = first + i;
        if (elapsed_ms() > TOTAL_BUDGET_MS) {
            fprintf(stderr, "fuzz: total budget exceeded target=%s seed=%llu case=%u\n",
                    name, (unsigned long long)seed, index);
            exit(1);
        }
        case_input input = console_restore_case(seed_state, index);
        int length = snprintf(timeout_message, sizeof timeout_message,
                              "fuzz: timeout target=%s seed=%llu case=%u\n",
                              name, (unsigned long long)seed, index);
        CHECK(length > 0 && (size_t)length < sizeof timeout_message);
        timeout_message_length = (sig_atomic_t)strlen(timeout_message);
        report_failure(name, index);
        arm_case();
        gs_status status = gs_console_restore(machine, input.bytes, input.size);
        disarm_case();
        timeout_message_length = 0;
        crash_message_length = 0;
        /* The untouched seed proves the restore path is reached. */
        if (index % 4u == 0)
            CHECK(status == GS_OK);
        ++cases_run;
        free(input.bytes);
    }

    gs_destroy(machine);
    free(firmware);
    free(cart);
}

/* One to eight bytes either side of the file size is the size-gate minority. */
static size_t console_file_size(unsigned index)
{
    if (index % 8u != 7u)
        return CONSOLE_FILE_BYTES;
    unsigned delta = (unsigned)((index / 8u) % 8u) + 1u;
    return (index & 8u) ? CONSOLE_FILE_BYTES + delta : CONSOLE_FILE_BYTES - delta;
}

/* The console file seed is produced by gs_console_store, so the header and
   digest come from the implementation under test. */
static case_input console_file_case(const uint8_t *seed_file, unsigned index)
{
    case_input input;
    uint64_t state = mix(g_seed ^ ((uint64_t)index * GOLDEN));
    unsigned variant = index % 4u;
    input.size = console_file_size(index);
    input.bytes = malloc(input.size);
    CHECK(input.bytes != NULL);
    size_t copied = input.size < CONSOLE_FILE_BYTES ? input.size : CONSOLE_FILE_BYTES;
    memcpy(input.bytes, seed_file, copied);
    if (input.size > copied)
        fill_from_prng(input.bytes + copied, input.size - copied, &state);

    if (variant != 0) {
        unsigned changes = (unsigned)(next_value(&state) % 8u) + 1u;
        for (unsigned i = 0; i < changes; ++i) {
            size_t offset = (size_t)(next_value(&state) % input.size);
            input.bytes[offset] ^= (uint8_t)(next_value(&state) | 1u);
        }
        switch ((index / 4u) % 4u) {
        case 0: input.bytes[0] ^= 1u; break; /* GSCF magic */
        case 1: input.bytes[4] = (uint8_t)(GS_CONSOLE_VERSION + 1); break;
        case 2: input.bytes[CONSOLE_FILE_HEADER + CONSOLE_IO_AT + 0xb8] = 0x55; break;
        default: input.bytes[input.size - 1] ^= 1u; break;
        }
    }
    return input;
}

static void run_console_file(const char *name, const char *directory, unsigned cases,
                             bool single, unsigned case_index, uint64_t seed)
{
    uint8_t *firmware = load_fixture(directory, "geosatchel-boot.bios", GS_FIRMWARE_BYTES);
    uint8_t *cart = load_fixture(directory, "boot-witness.ngc", GS_CART_BYTES);
    gs_machine *machine = gs_create();
    CHECK(machine != NULL);
    uint8_t seed_state[GS_CONSOLE_BYTES];
    build_console_seed(machine, firmware, cart, seed_state);
    gs_destroy(machine);

    char root[1024];
    make_temp_dir(root, sizeof root, "console");
    gs_console_file console = {0};
    CHECK(gs_console_open(&console, root, firmware, GS_FIRMWARE_BYTES));
    CHECK(gs_console_store(&console, seed_state));
    uint8_t *seed_file = read_file(console.path, CONSOLE_FILE_BYTES);
    uint8_t read_state[GS_CONSOLE_BYTES];

    unsigned first = single ? case_index : 0;
    unsigned count = single ? 1u : cases;
    for (unsigned i = 0; i < count; ++i) {
        unsigned index = first + i;
        if (elapsed_ms() > TOTAL_BUDGET_MS) {
            fprintf(stderr, "fuzz: total budget exceeded target=%s seed=%llu case=%u\n",
                    name, (unsigned long long)seed, index);
            exit(1);
        }
        case_input input = console_file_case(seed_file, index);
        write_file(console.path, input.bytes, input.size);
        int length = snprintf(timeout_message, sizeof timeout_message,
                              "fuzz: timeout target=%s seed=%llu case=%u\n",
                              name, (unsigned long long)seed, index);
        CHECK(length > 0 && (size_t)length < sizeof timeout_message);
        timeout_message_length = (sig_atomic_t)strlen(timeout_message);
        report_failure(name, index);
        arm_case();
        gs_console_read result = gs_console_load(&console, read_state);
        disarm_case();
        timeout_message_length = 0;
        crash_message_length = 0;
        /* The untouched seed proves the digest-check path is reached. */
        if (index % 4u == 0)
            CHECK(result == GS_CONSOLE_READ);
        ++cases_run;
        free(input.bytes);
    }

    cleanup_temp_dir(console.path, root);
    gs_console_close(&console);
    free(seed_file);
    free(firmware);
    free(cart);
}

/* The .gsf seed is produced by gs_save_flush after the documented flash
   program sequence, never by synthesizing the header or digests. The machine
   is loaded with the seed cartridge by the caller, and the empty directory
   makes the first open a missing-file success. */
static void build_save_seed(gs_machine *machine, const char *directory, const uint8_t *cart,
                            size_t cart_bytes, gs_save *save, uint8_t *seed, size_t seed_bytes)
{
    CHECK(seed_bytes == SAVE_FILE_HEADER + cart_bytes);
    CHECK(gs_save_open(save, directory, machine, cart, cart_bytes));
    change_flash(machine, cart);
    CHECK(gs_save_flush(save, machine));
    FILE *file = fopen(save->path, "rb");
    CHECK(file != NULL);
    CHECK(fread(seed, 1, seed_bytes, file) == seed_bytes);
    CHECK(fgetc(file) == EOF);
    CHECK(fclose(file) == 0);
}

/* One to eight bytes either side of the file size is the size-gate minority. */
static size_t save_file_size(unsigned index)
{
    if (index % 8u != 7u)
        return SAVE_FILE_BYTES;
    unsigned delta = (unsigned)((index / 8u) % 8u) + 1u;
    return (index & 8u) ? SAVE_FILE_BYTES + delta : SAVE_FILE_BYTES - delta;
}

/* Every byte is determined by (seed, case). One case in four is the untouched
   seed at the exact size, so the loader reaches gs_flash_restore; the rest
   change a header, digest or payload byte so the loader refuses. */
static case_input save_open_case(const uint8_t *seed_file, unsigned index)
{
    case_input input;
    uint64_t state = mix(g_seed ^ ((uint64_t)index * GOLDEN));
    unsigned variant = index % 4u;
    input.size = save_file_size(index);
    input.bytes = malloc(input.size);
    CHECK(input.bytes != NULL);
    size_t copied = input.size < SAVE_FILE_BYTES ? input.size : SAVE_FILE_BYTES;
    memcpy(input.bytes, seed_file, copied);
    if (input.size > copied)
        fill_from_prng(input.bytes + copied, input.size - copied, &state);

    if (variant != 0) {
        unsigned changes = (unsigned)(next_value(&state) % 8u) + 1u;
        for (unsigned i = 0; i < changes; ++i) {
            size_t offset = (size_t)(next_value(&state) % input.size);
            input.bytes[offset] ^= (uint8_t)(next_value(&state) | 1u);
        }
        switch ((index / 4u) % 4u) {
        case 0: input.bytes[0] ^= 1u; break; /* G S F L magic */
        case 1: input.bytes[4] = 2; break; /* signature version */
        case 2: input.bytes[8] ^= 1u; break; /* content digest */
        default: input.bytes[input.size - 1] ^= 1u; break;
        }
    }
    return input;
}

static void run_save_open(const char *name, const char *directory, unsigned cases,
                          bool single, unsigned case_index, uint64_t seed)
{
    uint8_t *firmware = load_fixture(directory, "geosatchel-boot.bios", GS_FIRMWARE_BYTES);
    uint8_t *cart = load_fixture(directory, "boot-witness.ngc", GS_CART_BYTES);
    gs_machine *machine = gs_create();
    CHECK(machine != NULL);
    CHECK(gs_load_color(machine, firmware, GS_FIRMWARE_BYTES, cart, GS_CART_BYTES) == GS_OK);

    char root[1024];
    make_temp_dir(root, sizeof root, "save");
    gs_save save = {0};
    uint8_t *seed_file = malloc(SAVE_FILE_BYTES);
    CHECK(seed_file != NULL);
    build_save_seed(machine, root, cart, GS_CART_BYTES, &save, seed_file, SAVE_FILE_BYTES);
    /* The seed build leaves the programmed flash in the machine. Restore the
       fixture so a later successful restore is observable, not a no-op. */
    CHECK(gs_flash_restore(machine, cart, GS_CART_BYTES) == GS_OK);

    unsigned first = single ? case_index : 0;
    unsigned count = single ? 1u : cases;
    for (unsigned i = 0; i < count; ++i) {
        unsigned index = first + i;
        if (elapsed_ms() > TOTAL_BUDGET_MS) {
            fprintf(stderr, "fuzz: total budget exceeded target=%s seed=%llu case=%u\n",
                    name, (unsigned long long)seed, index);
            exit(1);
        }
        case_input input = save_open_case(seed_file, index);
        write_file(save.path, input.bytes, input.size);
        /* gs_save_open allocates path and directory before restore can fail,
           so every candidate is closed on both the true and false paths. */
        gs_save candidate = {0};
        int length = snprintf(timeout_message, sizeof timeout_message,
                              "fuzz: timeout target=%s seed=%llu case=%u\n",
                              name, (unsigned long long)seed, index);
        CHECK(length > 0 && (size_t)length < sizeof timeout_message);
        timeout_message_length = (sig_atomic_t)strlen(timeout_message);
        report_failure(name, index);
        arm_case();
        bool opened = gs_save_open(&candidate, root, machine, cart, GS_CART_BYTES);
        disarm_case();
        timeout_message_length = 0;
        crash_message_length = 0;
        /* The untouched seed proves gs_flash_restore is reached and applied. */
        if (index % 4u == 0) {
            CHECK(opened);
            CHECK(machine->cart[0x10000] == 0xfe);
        }
        gs_save_close(&candidate);
        ++cases_run;
        free(input.bytes);
    }

    cleanup_temp_dir(save.path, root);
    gs_save_close(&save);
    free(seed_file);
    free(firmware);
    free(cart);
    gs_destroy(machine);
}

static void run_targets(const char *directory, unsigned cases, bool single, unsigned case_index,
                        uint64_t seed)
{
    static const target_entry targets[] = {
        {"cartridge-color", run_cartridge_color},
        {"cartridge-original", run_cartridge_original},
        {"console-restore", run_console_restore},
        {"console-file", run_console_file},
        {"save-open", run_save_open},
    };
    target_count = sizeof targets / sizeof targets[0];
    for (size_t i = 0; i < target_count; ++i)
        targets[i].run(targets[i].name, directory, cases, single, case_index, seed);
    check_case_count(cases, single, target_count);
}

static void usage(const char *program)
{
    fprintf(stderr, "usage: %s <fixture-directory> [--seed N] [--cases N] [--case I] "
                    "[--plant cartridge|console|save]\n", program);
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
    const char *plant = NULL;
    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            g_seed = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--cases") == 0 && i + 1 < argc) {
            cases = (unsigned)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--case") == 0 && i + 1 < argc) {
            single = true;
            case_index = (unsigned)strtoul(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--plant") == 0 && i + 1 < argc) {
            plant = argv[++i];
            if (strcmp(plant, "cartridge") != 0 && strcmp(plant, "console") != 0 &&
                strcmp(plant, "save") != 0) {
                usage(argv[0]);
                return 2;
            }
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    /* Plant mode feeds one target a guard-page-backed input and never runs the
       corpus or the count guard. */
    if (plant != NULL) {
        run_plant(plant, directory);
        return 0;
    }

    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = on_alarm;
    sigemptyset(&action.sa_mask);
    CHECK(sigaction(SIGALRM, &action, NULL) == 0);
    install_crash_handler();

    apply_memory_limit();
    CHECK(clock_gettime(CLOCK_MONOTONIC, &run_start) == 0);
    run_targets(directory, cases, single, case_index, g_seed);

    printf("fuzz: cases=%zu targets=%zu seed=%llu elapsed_ms=%lld\n", cases_run, target_count,
           (unsigned long long)g_seed, elapsed_ms());
    puts("fuzz: passed");
    return 0;
}
