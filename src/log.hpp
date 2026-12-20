#pragma once

// Levels match the UnityOrbisBridge log: 0 DEBUG, 1 INFO, 2 WARNING, 3 ERROR, 4 CRITICAL.
enum LogLevel
{
    LOG_DEBUG = 0,
    LOG_INFO = 1,
    LOG_WARN = 2,
    LOG_ERROR = 3,
    LOG_CRIT = 4
};

#ifndef LOG_FILE
#define LOG_FILE "/data/FPKGi/fpkgi-v2.log"
#endif
#ifndef LOG_FILE_OLD
#define LOG_FILE_OLD "/data/FPKGi/fpkgi-v2.old.log" // the previous log, kept once LOG_FILE passes 4 MB at start
#endif

void LogFmt(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

// Debug mode (Settings): the log file is only written while it is on. Lines logged before the
// config is read are held and written or dropped by the first call. Host test builds always log.
void LogSetFileEnabled(bool on);
bool LogFileEnabled();

// Writes lines kept while the log file couldn't be opened (call after the jailbreak).
void LogFlush();
// Breadcrumb for the crash handler + an INFO line.
void LogStep(const char *step);
const char *LogCurrentStep();
// SIGSEGV/SIGBUS/SIGILL/SIGFPE/SIGABRT: log the last step before dying.
void LogInstallCrashHandlers();

// Same name as the plugin so the adapted download engine reads unchanged.
#define printAndLogFmt LogFmt
