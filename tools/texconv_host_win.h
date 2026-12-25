/* Minimal Windows equivalents used only by the host-side BioShock texture converter. */
#ifndef BS2_TEXCONV_HOST_WIN_H
#define BS2_TEXCONV_HOST_WIN_H
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <direct.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <string>
#include <unordered_map>
#include <mutex>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#endif
#define open(path, flags, ...) _open((path), (flags) | _O_BINARY, ##__VA_ARGS__)
#define close _close
#define fstat _fstat64
#define stat _stat64
#define mkdir(path, mode) ((void)(mode), _mkdir(path))
#define unlink _unlink
#define fsync _commit
#define ftruncate(fd, size) _chsize_s((fd), (size))
#define strdup _strdup
#define setenv(name, value, overwrite) ((void)(overwrite), _putenv_s((name), (value)))
#define SEEK_SET 0
#define O_CLOEXEC 0
#define PROT_READ 1
#define MAP_PRIVATE 2
#define MAP_FAILED ((void *)-1)
typedef long long ssize_t;

static inline long long bs2_pread(int fd, void *buffer, size_t size, off_t offset) {
    if (_lseeki64(fd, offset, SEEK_SET) < 0) return -1;
    unsigned char *p = (unsigned char *)buffer;
    size_t done = 0;
    while (done < size) {
        unsigned chunk = (unsigned)((size - done) > 0x7ffff000u ? 0x7ffff000u : size - done);
        int n = _read(fd, p + done, chunk);
        if (n < 0) return done ? (long long)done : -1;
        if (!n) break;
        done += (size_t)n;
    }
    return (long long)done;
}
static inline long long bs2_pwrite(int fd, const void *buffer, size_t size, off_t offset) {
    if (_lseeki64(fd, offset, SEEK_SET) < 0) return -1;
    const unsigned char *p = (const unsigned char *)buffer;
    size_t done = 0;
    while (done < size) {
        unsigned chunk = (unsigned)((size - done) > 0x7ffff000u ? 0x7ffff000u : size - done);
        int n = _write(fd, p + done, chunk);
        if (n <= 0) return done ? (long long)done : -1;
        done += (size_t)n;
    }
    return (long long)done;
}
#define pread bs2_pread
#define pwrite bs2_pwrite

struct statvfs { unsigned long long f_bavail, f_frsize; };
static inline int statvfs(const char *path, struct statvfs *out) {
    ULARGE_INTEGER available, total, free_bytes;
    if (!GetDiskFreeSpaceExA(path, &available, &total, &free_bytes)) return -1;
    out->f_bavail = available.QuadPart;
    out->f_frsize = 1;
    return 0;
}

struct dirent { char d_name[MAX_PATH]; };
struct DIR { intptr_t search; struct __finddata64_t item; bool first; struct dirent current; };
static inline DIR *opendir(const char *path) {
    std::string pattern(path);
    if (!pattern.empty() && pattern.back() != '/' && pattern.back() != '\\') pattern += '\\';
    pattern += '*';
    DIR *d = new DIR{};
    d->search = _findfirst64(pattern.c_str(), &d->item);
    if (d->search == -1) { delete d; return nullptr; }
    d->first = true;
    return d;
}
static inline struct dirent *readdir(DIR *d) {
    if (!d) return nullptr;
    if (d->first) d->first = false;
    else if (_findnext64(d->search, &d->item)) return nullptr;
    strncpy_s(d->current.d_name, d->item.name, _TRUNCATE);
    return &d->current;
}
static inline int closedir(DIR *d) {
    if (!d) return -1;
    _findclose(d->search);
    delete d;
    return 0;
}

static std::mutex bs2_map_lock;
static std::unordered_map<void *, HANDLE> bs2_map_handles;
static inline void *mmap(void *, size_t length, int, int, int fd, off_t offset) {
    HANDLE file = (HANDLE)_get_osfhandle(fd);
    HANDLE mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!mapping) return MAP_FAILED;
    void *view = MapViewOfFile(mapping, FILE_MAP_READ, (DWORD)((unsigned long long)offset >> 32), (DWORD)offset, length);
    if (!view) { CloseHandle(mapping); return MAP_FAILED; }
    { std::lock_guard<std::mutex> lock(bs2_map_lock); bs2_map_handles.emplace(view, mapping); }
    return view;
}
static inline int munmap(void *view, size_t) {
    if (!UnmapViewOfFile(view)) return -1;
    std::lock_guard<std::mutex> lock(bs2_map_lock);
    auto it = bs2_map_handles.find(view);
    if (it != bs2_map_handles.end()) { CloseHandle(it->second); bs2_map_handles.erase(it); }
    return 0;
}

struct flock { short l_type, l_whence; long long l_start, l_len; };
#define F_WRLCK 1
#define F_OFD_SETLK 1
static inline int fcntl(int fd, int, struct flock *) {
    HANDLE file = (HANDLE)_get_osfhandle(fd);
    OVERLAPPED ov{};
    if (LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov)) return 0;
    errno = EACCES;
    return -1;
}
static inline int usleep(unsigned usec) { Sleep((usec + 999u) / 1000u); return 0; }
static inline int bs2_rename(const char *old_path, const char *new_path) {
    if (MoveFileExA(old_path, new_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return 0;
    errno = EACCES;
    return -1;
}
#define rename bs2_rename

#endif
