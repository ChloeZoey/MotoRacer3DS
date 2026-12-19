// Nintendo 3DS adapters (docs/notes/30-3ds-port.md): no usable virtual memory for a 4 GB guest (32-bit
// host), so the compact guest layout; newlib files on the SD card; the game runs on a thread of its own.
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <malloc.h>

#include <3ds.h>

#include "platform.h"
#include "runtime.h"
#include "buffered_file.h"

// ---------- memory: the application heap / linear heap split (before main) ----------
// libctru's default gives the application heap at most 24 MB when the linear heap would exceed 32 MB,
// and half of the memory otherwise. Here: the guest block (~24 MB, memalign from the application
// heap), the runtime's own data and newlib's malloc need the application heap; the GPU (textures,
// vertex / command buffers, frame buffers) and the DSP (wave buffers) need linear memory. The linear
// heap gets a fixed share and the application heap the rest:
//   - old 3DS from the Homebrew Launcher (64 MB, ~56 MB left after the program): 20 MB linear;
//   - more memory (New 3DS: 124 MB, ~116 MB left): 40 MB linear.
// Decided before main (the environment file is read later); the figures are logged at start
// (n3ds::log_memory).
extern "C" {
extern u32 __ctru_heap, __ctru_heap_size, __ctru_linear_heap, __ctru_linear_heap_size;
extern char *fake_heap_start, *fake_heap_end;
u32 n3ds_mem_remaining = 0;

void __system_allocateHeaps(void) {
    Handle reslimit = 0;
    s64 max_commit = 0, cur_commit = 0;
    ResourceLimitType type = RESLIMIT_COMMIT;
    if (R_FAILED(svcGetResourceLimit(&reslimit, CUR_PROCESS_HANDLE))) svcBreak(USERBREAK_PANIC);
    svcGetResourceLimitLimitValues(&max_commit, reslimit, &type, 1);
    svcGetResourceLimitCurrentValues(&cur_commit, reslimit, &type, 1);
    svcCloseHandle(reslimit);
    const u32 remaining = static_cast<u32>(max_commit - cur_commit) & ~0xFFFu;
    n3ds_mem_remaining = remaining;
    u32 linear = remaining >= (80u << 20) ? (40u << 20) : (20u << 20);
    if (linear > remaining / 2) linear = (remaining / 2) & ~0xFFFu;
    __ctru_linear_heap_size = linear;
    __ctru_heap_size = remaining - linear;
    if (R_FAILED(svcControlMemory(&__ctru_heap, OS_HEAP_AREA_BEGIN, 0, __ctru_heap_size, MEMOP_ALLOC,
                                  static_cast<MemPerm>(MEMPERM_READ | MEMPERM_WRITE))))
        svcBreak(USERBREAK_PANIC);
    if (R_FAILED(svcControlMemory(&__ctru_linear_heap, 0, 0, __ctru_linear_heap_size, MEMOP_ALLOC_LINEAR,
                                  static_cast<MemPerm>(MEMPERM_READ | MEMPERM_WRITE))))
        svcBreak(USERBREAK_PANIC);
    mappableInit(OS_MAP_AREA_BEGIN, OS_MAP_AREA_END);
    fake_heap_start = reinterpret_cast<char *>(__ctru_heap);
    fake_heap_end = fake_heap_start + __ctru_heap_size;
}
}

namespace n3ds {
// FPSCR for every thread that runs game code: the kernel starts threads with 0x03C00000 (flush to
// zero, default NaN, round toward ZERO); the x87 code expects round to nearest, so RMode = 0. Flush
// to zero and default NaN stay (RunFast: the VFP11 never bounces to its support code), every
// exception trap stays disabled (x87 exceptions are masked in the game too).
constexpr uint32_t kFpscr = 0x03000000;
uint32_t fpscr() {
    uint32_t v;
    asm volatile("vmrs %0, fpscr" : "=r"(v));
    return v;
}
void fpscr_set_game() {
    uint32_t v = kFpscr;
    asm volatile("vmsr fpscr, %0" : : "r"(v));
}

void log_memory(const char *when) {
    struct mallinfo mi = mallinfo();
    bool n3ds = false;
    APT_CheckNew3DS(&n3ds);
    rt::log("memory (%s): %s 3DS, application region %.1f MB, left at start %.1f MB -> app heap %.1f MB "
            "(malloc in use %.2f MB, arena %.2f MB), linear heap %.1f MB (free %.2f MB)\n",
            when, n3ds ? "New" : "old", osGetMemRegionSize(MEMREGION_APPLICATION) / 1048576.0, n3ds_mem_remaining / 1048576.0,
            __ctru_heap_size / 1048576.0, mi.uordblks / 1048576.0, mi.arena / 1048576.0,
            __ctru_linear_heap_size / 1048576.0, linearSpaceFree() / 1048576.0);
}
}  // namespace n3ds

namespace plat {

namespace {

// One zeroed block (compact layout, runtime.h); commit is a no-op.
class CtrVirtualMemory final : public VirtualMemory {
public:
    uint8_t *reserve(uint64_t size) override {
        if (size > 0xFFFFFFFFull) return nullptr;
        void *p = memalign(64, static_cast<size_t>(size));
        if (p) memset(p, 0, static_cast<size_t>(size));
        return static_cast<uint8_t *>(p);
    }
    bool commit(void *, uint64_t) override { return true; }
    bool make_inaccessible(void *, uint64_t) override { return true; }
};

// CPU exceptions (data / prefetch abort, undefined instruction, VFP) on the game thread: the runtime's
// fault handler (FATAL + state in the log) on a stack of its own, before Luma3DS's exception screen.
// Needs the kernel to deliver them to the process (Luma: on unless a debugger is attached).
void (*fault_handler)(const Fault &) = nullptr;
alignas(8) uint8_t exc_stack[32 * 1024];
ERRF_ExceptionData exc_data;

void on_exception(ERRF_ExceptionInfo *info, CpuRegisters *regs) {
    Fault f{};
    switch (info->type) {
    case ERRF_EXCEPTION_DATA_ABORT: f.kind = Fault::MemoryAccess; f.address = info->far; break;
    default: f.kind = Fault::Other; break;
    }
    f.code = info->type;
    rt::log("CPU exception %d at pc %08lx (far %08lx, fsr %08lx, lr %08lx, sp %08lx)\n", info->type,
            static_cast<unsigned long>(regs->pc), static_cast<unsigned long>(info->far),
            static_cast<unsigned long>(info->fsr), static_cast<unsigned long>(regs->lr),
            static_cast<unsigned long>(regs->sp));
    if (fault_handler) fault_handler(f);
    fflush(nullptr);
    svcExitProcess();
}

void game_thread(void *arg) {
    void (*fn)() = reinterpret_cast<void (*)()>(arg);
    if (fault_handler) threadOnException(on_exception, exc_stack + sizeof exc_stack, WRITE_DATA_TO_HANDLER_STACK);
    const uint32_t before = n3ds::fpscr();
    n3ds::fpscr_set_game();
    s32 prio = 0;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    rt::log("game thread started (core %d, priority 0x%lx, FPSCR %08lx -> %08lx)\n", svcGetProcessorID(),
            static_cast<long>(prio), static_cast<unsigned long>(before), static_cast<unsigned long>(n3ds::fpscr()));
    fn();
}

// MOTORACER_PROF: a thread on another core reads prof_region every interval (New 3DS: core 2, next to
// the audio thread; old 3DS: none, the system core is the audio thread's)
struct Sampler { uint32_t us; void (*tick)(); };
// Stopped and joined at exit: libctru frees the heap (the thread's stack) before returning to the
// Homebrew Launcher, and a thread still waking then faults (see net::stop_worker).
volatile bool sampler_stop = false;
Thread sampler = nullptr;
void sampler_thread(void *arg) {
    const Sampler sm = *static_cast<Sampler *>(arg);
    delete static_cast<Sampler *>(arg);
    while (!sampler_stop) {
        svcSleepThread(static_cast<s64>(sm.us) * 1000);
        sm.tick();
    }
}

class CtrExecution final : public Execution {
public:
    // The recompiled code nests one host frame per guest call: a thread with a stack of its own on the
    // application core, at a priority just above the main thread's.
    bool run_on_large_stack(uint64_t bytes, void (*fn)()) override {
        s32 prio = 0x30;
        svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
        Thread t = threadCreate(game_thread, reinterpret_cast<void *>(fn), static_cast<size_t>(bytes),
                                prio > 0x18 ? prio - 1 : prio, 0, false);
        if (!t) return false;
        threadJoin(t, U64_MAX);
        threadFree(t);
        return true;
    }
    bool start_sampler(uint32_t us, void (*tick)()) override {
        bool n3ds = false;
        APT_CheckNew3DS(&n3ds);
        if (!n3ds) return false;
        auto *arg = new Sampler{us, tick};
        // above the audio thread: a sample is a few instructions
        sampler = threadCreate(sampler_thread, arg, 4096, 0x18, 2, false);
        if (sampler) {
            atexit([] {
                sampler_stop = true;
                if (R_SUCCEEDED(threadJoin(sampler, 1000000000ULL))) threadFree(sampler);
            });
            return true;
        }
        delete arg;
        return false;
    }
};

class CtrCrashReporter final : public CrashReporter {
public:
    void install(void (*on_fault)(const Fault &)) override { fault_handler = on_fault; }
    void write_backtrace(FILE *) override {}
};

FileInfo info_from(const struct stat &st) {
    FileInfo i;
    i.exists = true;
    i.is_dir = S_ISDIR(st.st_mode);
    i.size = static_cast<uint64_t>(st.st_size);
    i.mtime = static_cast<int64_t>(st.st_mtime);
    return i;
}

class CtrFile final : public File {
public:
    explicit CtrFile(int fd) : fd_(fd) {}
    ~CtrFile() override { close(fd_); }
    int64_t read(void *dst, uint32_t n) override { return ::read(fd_, dst, n); }
    int64_t write(const void *src, uint32_t n) override { return ::write(fd_, src, n); }
    int64_t seek(int64_t offset, Seek from) override {
        int whence = from == Seek::Begin ? SEEK_SET : from == Seek::Current ? SEEK_CUR : SEEK_END;
        return lseek(fd_, static_cast<off_t>(offset), whence);
    }
    bool truncate_at_position() override {
        off_t pos = lseek(fd_, 0, SEEK_CUR);
        return pos >= 0 && ftruncate(fd_, pos) == 0;
    }
    FileInfo info() override {
        struct stat st;
        return fstat(fd_, &st) == 0 ? info_from(st) : FileInfo{};
    }

private:
    int fd_;
};

class CtrFileSystem final : public FileSystem {
public:
    std::unique_ptr<File> open(const std::string &path, bool rd, bool wr, Disposition disp, FileError *err) override {
        int flags = wr ? (rd ? O_RDWR : O_WRONLY) : O_RDONLY;
        switch (disp) {
        case Disposition::CreateNew: flags |= O_CREAT | O_EXCL; break;
        case Disposition::CreateAlways: flags |= O_CREAT | O_TRUNC; break;
        case Disposition::OpenAlways: flags |= O_CREAT; break;
        case Disposition::TruncateExisting: flags |= O_TRUNC; break;
        case Disposition::OpenExisting: break;
        }
        int fd = ::open(path.c_str(), flags, 0644);
        if (fd < 0) {
            if (err) *err = errno == EEXIST ? FileError::Exists : errno == EACCES ? FileError::AccessDenied : FileError::NotFound;
            return nullptr;
        }
        if (err) *err = FileError::None;
        return buffered_if_read_only(std::make_unique<CtrFile>(fd), wr);
    }
    FileInfo stat(const std::string &path) override {
        struct stat st;
        return ::stat(path.c_str(), &st) == 0 ? info_from(st) : FileInfo{};
    }
    std::vector<std::string> list_dir(const std::string &path) override {
        std::vector<std::string> names;
        if (DIR *d = opendir(path.empty() ? "." : path.c_str())) {
            while (dirent *e = readdir(d)) {
                std::string n = e->d_name;
                if (n != "." && n != "..") names.push_back(std::move(n));
            }
            closedir(d);
        }
        return names;
    }
    bool make_dir(const std::string &path) override { return mkdir(path.c_str(), 0755) == 0 || errno == EEXIST; }
    bool remove_file(const std::string &path) override { return unlink(path.c_str()) == 0; }
    bool rename(const std::string &from, const std::string &to) override { return ::rename(from.c_str(), to.c_str()) == 0; }
    bool set_current_dir(const std::string &path) override { return chdir(path.c_str()) == 0; }
};

// Everything lives in sdmc:/3ds/MotoRacer: the game files in game/, the log and settings next to them.
class CtrPaths final : public HostPaths {
public:
    std::string data_dir() override { return "sdmc:/3ds/MotoRacer"; }
    std::string log_dir() override { return "sdmc:/3ds/MotoRacer"; }
};

class CtrHostInfo final : public HostInfo {
public:
    bool is_steam_deck() override { return false; }
    bool pad_only() override { return true; }
};

class CtrModules final : public Modules {
public:
    void *open(const std::string &, std::string *error) override {
        if (error) *error = "not supported on the 3DS";
        return nullptr;
    }
    void *symbol(void *, const char *) override { return nullptr; }
    const char *suffix() override { return ".so"; }
};

}  // namespace

Host &host() {
    static CtrVirtualMemory memory;
    static CtrExecution execution;
    static CtrCrashReporter crash;
    static CtrFileSystem fs;
    static CtrPaths paths;
    static CtrHostInfo info;
    static CtrModules modules;
    static Host h{memory, execution, crash, fs, paths, info, modules};
    return h;
}

void register_launchers(const std::string &, const std::string &) {}

}  // namespace plat
