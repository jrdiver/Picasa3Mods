#pragma once

void LogInit(const wchar_t* exeName);
void LogInitAppend(const wchar_t* tag, unsigned long sessionId);
void LogShutdown();
bool LogIsVerbose();
void LogSetVerbose(bool verbose);
void LogPrintf(const char* fmt, ...);
void LogPrintfW(const wchar_t* fmt, ...);
void LogVerbosePrintf(const char* fmt, ...);
void LogVerbosePrintfW(const wchar_t* fmt, ...);
