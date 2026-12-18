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

void game_thread(void *arg) {
    void (*fn)() = reinterpret_cast<void (*)()>(arg);
    rt::log("game thread started\n");
    fn();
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
    bool start_sampler(uint32_t, void (*)()) override { return false; }
};

class CtrCrashReporter final : public CrashReporter {
public:
    void install(void (*)(const Fault &)) override {}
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
