#include "util.hpp"
#include "log.hpp"
#include <sys/stat.h>
#include <unistd.h>
#include <time.h>
#include <fcntl.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <orbis/libkernel.h>

int64_t NowMs()
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void SleepMs(int ms)
{
    if (ms > 0)
        sceKernelUsleep((uint32_t)ms * 1000);
}

// File metadata. The toolchain's <sys/stat.h> is musl's (Linux layout) but the kernel fills in
// FreeBSD's struct stat, so st_size/st_mode read other fields (a 7.95 GB package was reported with
// its block count as size and BGFT refused it). Sizes come from lseek; types from the kernel's own
// stat with the FreeBSD layout below (checked against lseek at start-up, see StatSelfCheck).
#ifndef HOST_SMOKE
struct BsdStat
{
    uint32_t dev, ino;
    uint16_t mode, nlink;
    uint32_t uid, gid, rdev;
    struct timespec atim, mtim, ctim;
    int64_t size, blocks;
    uint32_t blksize, flags, gen;
    int32_t lspare;
    struct timespec birthtim;
};
static_assert(sizeof(BsdStat) == 120, "FreeBSD amd64 struct stat is 120 bytes");

static bool KernelStat(const std::string &path, BsdStat *st)
{
    return sceKernelStat(path.c_str(), (OrbisKernelStat *)st) == 0;
}

static int FileType(const std::string &path)
{
    BsdStat st;
    return KernelStat(path, &st) ? (st.mode & 0170000) : -1;
}

int64_t FileMTime(const std::string &path)
{
    BsdStat st;
    return KernelStat(path, &st) ? (int64_t)st.mtim.tv_sec : -1;
}
#else
static int FileType(const std::string &path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 ? (int)(st.st_mode & S_IFMT) : -1;
}

int64_t FileMTime(const std::string &path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 ? (int64_t)st.st_mtime : -1;
}
#endif

bool FileExists(const std::string &path)
{
    return FileType(path) == 0100000; // S_IFREG
}

bool DirExists(const std::string &path)
{
    return FileType(path) == 0040000; // S_IFDIR
}

int64_t FdSize(int fd)
{
    off_t cur = lseek(fd, 0, SEEK_CUR);
    off_t end = lseek(fd, 0, SEEK_END);
    if (cur >= 0)
        lseek(fd, cur, SEEK_SET);
    return end < 0 ? -1 : (int64_t)end;
}

int64_t FileSize(const std::string &path)
{
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0)
        return -1;
    int64_t size = FdSize(fd);
    close(fd);
    return size;
}

void StatSelfCheck(const std::string &path)
{
    int64_t viaSeek = FileSize(path);
    struct stat musl;
    long long viaMusl = stat(path.c_str(), &musl) == 0 ? (long long)musl.st_size : -1;
#ifndef HOST_SMOKE
    BsdStat st;
    long long viaKernel = KernelStat(path, &st) ? (long long)st.size : -1;
    unsigned mode = KernelStat(path, &st) ? st.mode : 0;
#else
    long long viaKernel = viaMusl;
    unsigned mode = 0;
#endif
    LogFmt(viaKernel == viaSeek ? LOG_INFO : LOG_ERROR,
           "stat check on %s: lseek size %lld, FreeBSD stat size %lld (mode 0%o), musl stat size %lld%s", path.c_str(),
           (long long)viaSeek, viaKernel, mode, viaMusl, viaMusl == viaSeek ? "" : " (musl's struct doesn't match: not used)");
}

void MkdirP(const std::string &path)
{
    std::string current;
    for (size_t i = 0; i < path.size(); i++)
    {
        current += path[i];
        if ((path[i] == '/' && i > 0) || i + 1 == path.size())
            mkdir(current.c_str(), 0777);
    }
}

bool ReadWholeFile(const std::string &path, std::string &out)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    out.clear();
    std::string buf(64 * 1024, '\0'); // heap, not the (small) thread stack
    size_t n;
    while ((n = fread(&buf[0], 1, buf.size(), f)) > 0)
        out.append(buf.data(), n);
    fclose(f);
    return true;
}

bool WriteWholeFile(const std::string &path, const std::string &data)
{
    std::string temp = path + ".tmp";
    FILE *f = fopen(temp.c_str(), "wb");
    if (!f)
        return false;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = fclose(f) == 0 && ok;
    if (!ok)
    {
        unlink(temp.c_str());
        return false;
    }
    if (rename(temp.c_str(), path.c_str()) != 0)
    {
        // Some filesystems refuse to rename over an existing file.
        unlink(path.c_str());
        if (rename(temp.c_str(), path.c_str()) != 0)
            return false;
    }
    return true;
}

std::string ToUpper(std::string s)
{
    for (auto &c : s)
        if (c >= 'a' && c <= 'z')
            c -= 32;
    return s;
}

std::string ToLower(std::string s)
{
    for (auto &c : s)
        if (c >= 'A' && c <= 'Z')
            c += 32;
    return s;
}

std::string Trim(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ')
        a++;
    while (b > a && (unsigned char)s[b - 1] <= ' ')
        b--;
    return s.substr(a, b - a);
}

bool StartsWith(const std::string &s, const char *prefix)
{
    return s.compare(0, strlen(prefix), prefix) == 0;
}

static std::string Fixed(double v, int decimals)
{
    char buf[64];
    snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    return buf;
}

std::string FormatBytes(uint64_t bytes)
{
    if (bytes >= 1000000000ULL)
        return Fixed(bytes / 1000000000.0, 2) + " GB";
    if (bytes >= 1000000ULL)
        return Fixed(bytes / 1000000.0, 2) + " MB";
    if (bytes >= 1000ULL)
        return Fixed(bytes / 1000.0, 2) + " KB";
    return std::to_string((unsigned long long)bytes) + " B";
}

std::string FormatSpeedBits(double bytesPerSecond)
{
    static const char *units[] = {"b/s", "Kb/s", "Mb/s", "Gb/s"};
    double speed = bytesPerSecond * 8.0;
    int unit = 0;
    while (speed >= 1024.0 && unit < 3)
    {
        speed /= 1024.0;
        unit++;
    }
    int decimals = unit == 0 ? 0 : unit == 1 ? 1 : 2;
    return Fixed(speed, decimals) + " " + units[unit];
}

std::string FormatSpeedBytes(double bytesPerSecond)
{
    static const char *units[] = {"B/s", "KB/s", "MB/s", "GB/s"};
    double speed = bytesPerSecond;
    int unit = 0;
    while (speed >= 1024.0 && unit < 3)
    {
        speed /= 1024.0;
        unit++;
    }
    int decimals = unit == 0 ? 0 : unit == 1 ? 1 : 2;
    return Fixed(speed, decimals) + " " + units[unit];
}

std::string FormatDuration(int64_t seconds)
{
    if (seconds < 0)
        return "Calculating...";
    char buf[32];
    snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld", (long long)(seconds / 3600),
             (long long)((seconds / 60) % 60), (long long)(seconds % 60));
    return buf;
}

std::string FormatTimeLeft(int64_t seconds)
{
    if (seconds < 0)
        return "";
    char buf[40];
    if (seconds < 60)
        snprintf(buf, sizeof(buf), "less than a minute left");
    else if (seconds < 3600)
        snprintf(buf, sizeof(buf), "%lld min left", (long long)((seconds + 30) / 60));
    else
        snprintf(buf, sizeof(buf), "%lld h %lld min left", (long long)(seconds / 3600), (long long)((seconds % 3600) / 60));
    return buf;
}

std::string SanitizeFilename(const std::string &name, bool strict)
{
    // FPKGi (console build) only drops what Path.GetInvalidFileNameChars returns there ('/' and
    // NUL); strict also drops the Windows set so the file can live on an exFAT USB drive.
    std::string out;
    for (unsigned char c : name)
    {
        if (c == 0 || c == '/')
            continue;
        if (strict && (c < 0x20 || strchr("\\:*?\"<>|", c)))
            continue;
        out += (char)c;
    }
    if (out.size() > 255)
        out.resize(255);
    return out;
}

uint64_t ParseU64(const std::string &s)
{
    const char *p = s.c_str();
    while (*p == ' ')
        p++;
    if (*p < '0' || *p > '9')
        return 0;
    return strtoull(p, nullptr, 10);
}
