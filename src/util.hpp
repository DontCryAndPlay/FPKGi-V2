#pragma once

#include <stdint.h>
#include <string>

int64_t NowMs();
void SleepMs(int ms);

bool FileExists(const std::string &path);
bool DirExists(const std::string &path);
int64_t FileSize(const std::string &path); // via lseek (the toolchain's struct stat doesn't match the kernel's)
int64_t FileMTime(const std::string &path); // seconds, -1 if missing (the kernel's own stat layout, see util.cpp)
int64_t FdSize(int fd);
// Logs lseek size vs the kernel's FreeBSD stat vs musl's stat for path (start-up self-check).
void StatSelfCheck(const std::string &path); // -1 if missing
void MkdirP(const std::string &path);
bool ReadWholeFile(const std::string &path, std::string &out);
bool WriteWholeFile(const std::string &path, const std::string &data); // via .tmp + rename

std::string ToUpper(std::string s);
std::string ToLower(std::string s);
std::string Trim(const std::string &s);
bool StartsWith(const std::string &s, const char *prefix);

// "1.5 GB" style, decimal units like FPKGi's FormatByteString.
std::string FormatBytes(uint64_t bytes);
// Bits per second like FPKGi's FormatSpeed: "12.34 Mb/s".
std::string FormatSpeedBits(double bytesPerSecond);
std::string FormatSpeedBytes(double bytesPerSecond); // "1.23 MB/s"
std::string FormatTimeLeft(int64_t seconds);         // "12 min left", "" when unknown
std::string FormatDuration(int64_t seconds);           // hh:mm:ss
std::string SanitizeFilename(const std::string &name, bool strict);
uint64_t ParseU64(const std::string &s);
