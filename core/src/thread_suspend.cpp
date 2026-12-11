#include "hook_memory.hpp"

#if VISE_NEAR_HOOK_WIN64

#include <tlhelp32.h>

namespace vise::core::hook_memory {

// false: a thread could not be listed or suspended; none is left suspended.
bool OtherThreadsSuspended::suspend() noexcept
{
    const DWORD pid = GetCurrentProcessId();
    const DWORD self = GetCurrentThreadId();
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return false;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (!Thread32First(snapshot, &entry)) {
        (void)CloseHandle(snapshot);
        return false;
    }
    bool listed = true;
    do {
        if (entry.th32OwnerProcessID == pid && entry.th32ThreadID != self &&
            (count_ == threads_.size() || !suspend_one(pid, entry.th32ThreadID))) {
            listed = false;
            break;
        }
        entry.dwSize = sizeof(entry);
        SetLastError(ERROR_SUCCESS);
    } while (Thread32Next(snapshot, &entry));
    listed = listed && GetLastError() == ERROR_NO_MORE_FILES;
    (void)CloseHandle(snapshot);
    if (!listed)
        resume();
    return listed;
}

// Whether a suspended thread's next instruction lies in (lo, hi): inside
// the bytes about to change, past their first. GetThreadContext also waits
// for the suspension to take effect. A thread whose place can't be read
// counts as inside, unless it has exited.
bool OtherThreadsSuspended::any_inside(std::uintptr_t lo, std::uintptr_t hi) const noexcept
{
    for (std::size_t i = 0; i < count_; ++i) {
        CONTEXT context{};
        context.ContextFlags = CONTEXT_CONTROL;
        if (!GetThreadContext(threads_[i], &context)) {
            if (WaitForSingleObject(threads_[i], 0) == WAIT_OBJECT_0)
                continue;
            return true;
        }
        const auto rip = static_cast<std::uintptr_t>(context.Rip);
        if (rip > lo && rip < hi)
            return true;
    }
    return false;
}

void OtherThreadsSuspended::resume() noexcept
{
    for (std::size_t i = 0; i < count_; ++i) {
        (void)ResumeThread(threads_[i]);
        (void)CloseHandle(threads_[i]);
    }
    count_ = 0;
}

// Suspends one of this process's threads and records it. True also when
// the thread has exited since the snapshot; false when a live thread could
// not be suspended, so the patch must not go in.
bool OtherThreadsSuspended::suspend_one(DWORD pid, DWORD id) noexcept
{
    HANDLE thread = OpenThread(SYNCHRONIZE | THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                                   THREAD_QUERY_LIMITED_INFORMATION,
                               FALSE, id);
    if (thread == nullptr)
        return GetLastError() == ERROR_INVALID_PARAMETER; // no thread has this id now
    const DWORD owner = GetProcessIdOfThread(thread);
    if (owner != pid) {
        // Another process's thread reusing the id means ours has exited;
        // 0 means the owner is unknown, so it can't be skipped safely.
        (void)CloseHandle(thread);
        return owner != 0u;
    }
    if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
        threads_[count_++] = thread;
        return true;
    }
    const bool exited = WaitForSingleObject(thread, 0) == WAIT_OBJECT_0;
    (void)CloseHandle(thread);
    return exited;
}

} // namespace vise::core::hook_memory

#endif
