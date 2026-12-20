#pragma once

#include <string>

#include <atomic>
#include <stdint.h>

// Shared state of the (single) running download, written by the engine and read by the UI.
extern std::atomic<bool> cancelDownload;
extern std::atomic<bool> downloadActive;
extern std::atomic<int64_t> downloadStartMs;
extern std::atomic<int> downloadProgress;      // 0..100
extern std::atomic<int64_t> totalFileSize;     // bytes, 0 if unknown
extern std::atomic<int64_t> currentSize;       // bytes received (including the resumed prefix)
extern std::atomic<int64_t> downloadSpeedBps;  // smoothed bytes/s
extern std::atomic<bool> hasDownloadCompleted;
extern std::atomic<bool> downloadErrorOccured;
extern std::atomic<bool> downloadUsedRanges;   // true when the parallel ranged path is used
extern std::atomic<int> downloadConnectionsInUse;
extern std::atomic<long> downloadLastHttpError; // last HTTP status >= 400 seen (0 if none)

void EnsureCurlGlobalInit();
// download_options.txt "heap=system": debug option, the system allocator instead of musl + cache.
bool DownloadOptionsWantSystemHeap();
// Text value of a download_options.txt key, "" if absent.
std::string DownloadOptionString(const char *key);
// download_options.txt "ui_idle=1" and a download running: the UI draws about once a second.
bool DownloadUiIdle();
void SetDownloadConnections(int count);
int GetDownloadConnections();

// Downloads url to pathWithFile (via pathWithFile + ".resume") on the calling thread.
// Honours cancelDownload. Returns true when the file is complete.
bool BeginDownload(const char *url, const char *pathWithFile);
