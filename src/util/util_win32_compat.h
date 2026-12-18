#pragma once

#ifndef _WIN32

#include <windows.h>

#ifdef __APPLE__
#include <pthread/qos.h>
#endif

#include "log/log.hpp"

#define THREAD_PRIORITY_TIME_CRITICAL 15
#define THREAD_PRIORITY_ABOVE_NORMAL 1
#define THREAD_PRIORITY_NORMAL 0
#define THREAD_PRIORITY_BELOW_NORMAL (-1)

inline HANDLE GetCurrentProcess() {
  dxmt::Logger::warn("GetCurrentProcess not implemented.");
  return nullptr;
}

inline HANDLE GetCurrentThread() {
#ifdef __APPLE__
  return reinterpret_cast<HANDLE>(static_cast<uintptr_t>(-2));
#else
  dxmt::Logger::warn("GetCurrentThread not implemented.");
  return nullptr;
#endif
}

inline DWORD GetCurrentProcessId() {
  dxmt::Logger::warn("GetCurrentProcessId not implemented.");
  return 0;
}

inline BOOL ProcessIdToSessionId(DWORD pid, DWORD *id) {
  dxmt::Logger::warn("ProcessIdToSessionId not implemented.");
  *id = 0;
  return FALSE;
}

inline BOOL SetThreadPriority(HANDLE hThread, int nPriority) {
#ifdef __APPLE__
  if (hThread != GetCurrentThread())
    return FALSE;
  qos_class_t qos = QOS_CLASS_DEFAULT;
  switch (nPriority) {
  case THREAD_PRIORITY_TIME_CRITICAL:
    qos = QOS_CLASS_USER_INTERACTIVE;
    break;
  case THREAD_PRIORITY_ABOVE_NORMAL:
    qos = QOS_CLASS_USER_INITIATED;
    break;
  case THREAD_PRIORITY_NORMAL:
    qos = QOS_CLASS_DEFAULT;
    break;
  case THREAD_PRIORITY_BELOW_NORMAL:
    qos = QOS_CLASS_UTILITY;
    break;
  default:
    return FALSE;
  }
  return pthread_set_qos_class_self_np(qos, 0) == 0 ? TRUE : FALSE;
#else
  dxmt::Logger::warn("SetThreadPriority not implemented.");
  return FALSE;
#endif
}

inline HANDLE GetModuleHandle(LPCSTR lpModuleName) {
  dxmt::Logger::warn("GetModuleHandle not implemented.");
  return nullptr;
}

inline void ExitThread(DWORD dwExitCode) {
  dxmt::Logger::warn("ExitThread not implemented.");
}

#define WM_SIZE 0

inline LONG SendMessage(HWND hWnd, UINT Msg, UINT_PTR wParam, LONG_PTR lParam) {
  dxmt::Logger::warn("SendMessage not implemented.");
  return 0;
}

inline DWORD GetProcessId(HANDLE Process) {
  dxmt::Logger::warn("GetProcessId not implemented.");
  return 0;
}

inline DWORD GetWindowThreadProcessId(HWND hWnd, LPDWORD lpdwProcessId) {
  dxmt::Logger::warn("GetWindowThreadProcessId not implemented.");
  *lpdwProcessId = 0;
  return 0;
}

inline DWORD MAKELONG(WORD a, WORD b) {
  return (((DWORD)a) << 16) | ((DWORD)b);
}

typedef SECURITY_ATTRIBUTES *LPSECURITY_ATTRIBUTES;

inline HANDLE CreateSemaphore(LPSECURITY_ATTRIBUTES lpSemaphoreAttributes,
                              LONG                  lInitialCount,
                              LONG                  lMaximumCount,
                              LPCSTR                lpName) {
  dxmt::Logger::warn("CreateSemaphore not implemented.");
  return nullptr;
}

inline BOOL ReleaseSemaphore(HANDLE hSemaphore,
                             LONG   lReleaseCount,
                             LPLONG lpPreviousCount) {
  dxmt::Logger::warn("ReleaseSemaphore not implemented.");
  return FALSE;
}

inline BOOL SetEvent(HANDLE hEvent) {
  dxmt::Logger::warn("SetEvent not implemented.");
  return FALSE;
}

inline BOOL CloseHandle(HANDLE hObject) {
  dxmt::Logger::warn("CloseHandle not implemented.");
  return FALSE;
}

inline BOOL DuplicateHandle(HANDLE   hSourceProcessHandle,
                            HANDLE   hSourceHandle,
                            HANDLE   hTargetProcessHandle,
                            LPHANDLE lpTargetHandle,
                            DWORD    dwDesiredAccess,
                            BOOL     bInheritHandle,
                            DWORD    dwOptions)
{
  dxmt::Logger::warn("DuplicateHandle not implemented.");
  return FALSE;
}


#define ARRAYSIZE(a) (sizeof(a)/sizeof(*(a)))

#endif