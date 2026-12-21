// SPDX-License-Identifier: GPL-3.0-or-later
#include "arm11host/host.hpp"

namespace arm11host {

// Names after 3dbrew.org "SVC".
const char* svc_name(unsigned n) {
    static const char* names[0x7E] = {
        nullptr, "ControlMemory", "QueryMemory", "ExitProcess", "GetProcessAffinityMask", "SetProcessAffinityMask", "GetProcessIdealProcessor",
        "SetProcessIdealProcessor", "CreateThread", "ExitThread", "SleepThread", "GetThreadPriority", "SetThreadPriority", "GetThreadAffinityMask",
        "SetThreadAffinityMask", "GetThreadIdealProcessor", "SetThreadIdealProcessor", "GetCurrentProcessorNumber", "Run", "CreateMutex", "ReleaseMutex",
        "CreateSemaphore", "ReleaseSemaphore", "CreateEvent", "SignalEvent", "ClearEvent", "CreateTimer", "SetTimer", "CancelTimer", "ClearTimer",
        "CreateMemoryBlock", "MapMemoryBlock", "UnmapMemoryBlock", "CreateAddressArbiter", "ArbitrateAddress", "CloseHandle", "WaitSynchronization1",
        "WaitSynchronizationN", "SignalAndWait", "DuplicateHandle", "GetSystemTick", "GetHandleInfo", "GetSystemInfo", "GetProcessInfo", "GetThreadInfo",
        "ConnectToPort", "SendSyncRequest1", "SendSyncRequest2", "SendSyncRequest3", "SendSyncRequest4", "SendSyncRequest", "OpenProcess", "OpenThread",
        "GetProcessId", "GetProcessIdOfThread", "GetThreadId", "GetResourceLimit", "GetResourceLimitLimitValues", "GetResourceLimitCurrentValues",
        "GetThreadContext", "Break", "OutputDebugString", "ControlPerformanceCounter", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        nullptr, "CreateSessionToPort", "CreateSession", "AcceptSession", "ReplyAndReceive1", "ReplyAndReceive2", "ReplyAndReceive3", "ReplyAndReceive4",
        "ReplyAndReceive", "BindInterrupt", "UnbindInterrupt", "InvalidateProcessDataCache", "StoreProcessDataCache", "FlushProcessDataCache",
        "StartInterProcessDma", "StopDma", "GetDmaState", "RestartDma", "SetGpuProt", "SetWifiEnabled", nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
        "BreakDebugProcess", "TerminateDebugProcess", "GetProcessDebugEvent", "ContinueDebugEvent", "GetProcessList", "GetThreadList",
        "GetDebugThreadContext", "SetDebugThreadContext", "QueryDebugProcessMemory", "ReadProcessMemory", "WriteProcessMemory", "SetHardwareBreakPoint",
        "GetDebugThreadParam", nullptr, nullptr, nullptr, "MapProcessMemory", "UnmapProcessMemory", "CreateCodeSet", "RandomStub", "CreateProcess",
        "TerminateProcess", "SetProcessResourceLimits", "CreateResourceLimit", "SetResourceLimitLimitValues", "AddCodeSegment", "Backdoor", "KernelSetState",
        "QueryProcessMemory"};
    if (n < sizeof names / sizeof names[0] && names[n]) return names[n];
    return "unknown";
}

}  // namespace arm11host
