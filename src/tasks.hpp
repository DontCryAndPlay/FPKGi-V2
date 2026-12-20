#pragma once

#include <stdint.h>
#include <string>
#include <vector>

#include "content.hpp"

enum TaskPhase
{
    PHASE_IDLE,
    PHASE_QUEUED,
    PHASE_DOWNLOADING,
    PHASE_INSTALLING,
    PHASE_DONE,
    PHASE_FAILED,
    PHASE_CANCELLED
};

struct TaskStatus
{
    bool active = false;      // a task is being processed
    int phase = PHASE_IDLE;
    std::string name;
    std::string titleId;
    std::string coverUrl;
    std::string url;          // of the current task
    std::string message;      // last status line ("Installing", error text...)
    int64_t downloaded = 0;
    int64_t total = 0;
    int64_t speedBps = 0;
    int connections = 0;
    int installPercent = -1;  // -1 unknown
    int queued = 0;           // waiting behind the current one
    int done = 0, failed = 0, cancelled = 0;
    std::vector<std::string> upcoming; // next few names
    std::vector<std::string> history;  // last results, newest first
};

// Downloads and installs run strictly one after the other on a single worker thread.
void TasksStart();
void TasksEnqueue(const Item &item);
void TasksCancelCurrent();
void TasksCancelAll();
bool TasksBusy();
bool TasksIsQueued(const std::string &url); // queued or running
TaskStatus TasksGetStatus();

// Where a direct download of item is (or would be) stored; FPKGi's naming.
std::string TaskPackagePath(const Item &item);
bool TaskPackageDownloaded(const Item &item); // a finished .pkg is already there
// Free space the item's task will ask for (install_paths.hpp rule): install only when the pkg is
// already downloaded or the console downloads it itself, otherwise download (less a partial file).
uint64_t TaskSpaceNeeded(const Item &item);
