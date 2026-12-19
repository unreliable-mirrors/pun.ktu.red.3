// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/instance_pipe.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <aclapi.h>
#include <sddl.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <system_error>

#ifdef _MSC_VER
#pragma comment(lib, "advapi32") // the user's SID and the pipe's rights
#pragma comment(lib, "user32")   // AllowSetForegroundWindow
#endif

namespace pun::platform {

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr char yes = '+';                        // the answer: taken
constexpr std::size_t message_bytes_max = 131072; // a path is at most 32767 UTF-16 units, each at most 3 bytes
constexpr milliseconds read_timeout{1000};       // a start that connects sends at once
constexpr milliseconds retry_after{20};

DWORD ms_left(Clock::time_point deadline)
{
    const auto left = std::chrono::ceil<milliseconds>(deadline - Clock::now()).count();
    return static_cast<DWORD>(std::clamp<std::int64_t>(left, 0, 60'000));
}

// Freed with LocalFree, as the security functions want it.
struct LocalFreed {
    void operator()(void* p) const noexcept { (void)::LocalFree(p); }
};
template <typename T>
using LocalPtr = std::unique_ptr<T, LocalFreed>;

std::string sid_text(PSID sid)
{
    char* text = nullptr;
    if (::ConvertSidToStringSidA(sid, &text) == 0) {
        return {};
    }
    const LocalPtr<char> owned(text);
    return text;
}

std::string this_users_sid()
{
    HANDLE raw = nullptr;
    if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &raw) == 0) {
        return {};
    }
    const UniqueHandle token(raw);
    alignas(TOKEN_USER) std::array<std::byte, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> buffer{};
    DWORD size = 0;
    if (::GetTokenInformation(token.get(), TokenUser, buffer.data(), static_cast<DWORD>(buffer.size()), &size) == 0) {
        return {};
    }
    return sid_text(reinterpret_cast<const TOKEN_USER*>(buffer.data())->User.Sid);
}

// Whether the pipe belongs to this user: its name could have been taken by
// another one's program.
bool is_users(HANDLE pipe, const std::string& sid)
{
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR raw = nullptr;
    if (::GetSecurityInfo(pipe, SE_KERNEL_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr, &raw)
        != ERROR_SUCCESS) {
        return false;
    }
    const LocalPtr<void> owned(raw);
    return owner != nullptr && sid_text(owner) == sid;
}

// An object's rights: this user's, all of them, and nobody else's.
class OnlyThisUser {
public:
    explicit OnlyThisUser(const std::string& sid)
    {
        const std::string sddl = "O:" + sid + "D:P(A;;GA;;;" + sid + ")";
        PSECURITY_DESCRIPTOR raw = nullptr;
        if (!sid.empty()
            && ::ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl.c_str(), SDDL_REVISION_1, &raw, nullptr) != 0) {
            descriptor_.reset(raw);
        }
        attributes_.nLength = sizeof(attributes_);
        attributes_.lpSecurityDescriptor = raw;
    }
    [[nodiscard]] SECURITY_ATTRIBUTES* get() noexcept { return descriptor_ != nullptr ? &attributes_ : nullptr; }

private:
    LocalPtr<void> descriptor_;
    SECURITY_ATTRIBUTES attributes_{};
};

// The group in a name: a '\' would be a folder of the object names.
std::wstring name_part(std::string_view group)
{
    std::u8string utf8(group.begin(), group.end());
    std::replace(utf8.begin(), utf8.end(), u8'\\', u8'/');
    return std::filesystem::path(utf8).wstring();
}

// One overlapped read, write or connect.
enum class Io { done, gone, timed_out };
class Operation {
public:
    Operation() : event_(::CreateEventW(nullptr, TRUE, FALSE, nullptr)) { overlapped_.hEvent = event_.get(); }
    [[nodiscard]] OVERLAPPED* get() noexcept { return &overlapped_; }

    // After the call that began it: waits for its end, `deadline` (none:
    // for good) or `stop`. It never goes on after this returns.
    [[nodiscard]] Io finish(HANDLE pipe, BOOL began, const Clock::time_point* deadline, HANDLE stop, DWORD& bytes)
    {
        if (began == 0) {
            const DWORD error = ::GetLastError();
            if (error == ERROR_PIPE_CONNECTED) {
                return Io::done; // a client was there before the connect
            }
            if (error != ERROR_IO_PENDING) {
                return Io::gone;
            }
        }
        const std::array<HANDLE, 2> wait{event_.get(), stop};
        DWORD woken = WAIT_TIMEOUT;
        do {
            // A timed wait can wake a fraction of a millisecond early: wait
            // again until the deadline has really passed (issue #378).
            woken = ::WaitForMultipleObjects(stop != nullptr ? 2 : 1, wait.data(), FALSE,
                                             deadline != nullptr ? ms_left(*deadline) : INFINITE);
        } while (woken == WAIT_TIMEOUT && deadline != nullptr && Clock::now() < *deadline);
        if (woken != WAIT_OBJECT_0) {
            (void)::CancelIoEx(pipe, &overlapped_);
        }
        // Waits for the cancel too; one that ended just before it counts.
        if (::GetOverlappedResult(pipe, &overlapped_, &bytes, TRUE) != 0) {
            return Io::done;
        }
        return ::GetLastError() == ERROR_OPERATION_ABORTED ? Io::timed_out : Io::gone;
    }

private:
    UniqueHandle event_;
    OVERLAPPED overlapped_{};
};

Io write_all(HANDLE pipe, std::string_view bytes, Clock::time_point deadline)
{
    while (!bytes.empty()) {
        Operation op;
        DWORD n = 0;
        const BOOL began = ::WriteFile(pipe, bytes.data(), static_cast<DWORD>(bytes.size()), nullptr, op.get());
        if (const Io io = op.finish(pipe, began, &deadline, nullptr, n); io != Io::done) {
            return io;
        }
        bytes.remove_prefix(n);
    }
    return Io::done;
}

// One message, up to its 0. False: it never came whole.
bool read_message(HANDLE pipe, HANDLE stop, std::string& message)
{
    const auto deadline = Clock::now() + read_timeout;
    std::array<char, 4096> buffer{};
    while (message.size() <= message_bytes_max) {
        Operation op;
        DWORD n = 0;
        const BOOL began = ::ReadFile(pipe, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, op.get());
        if (op.finish(pipe, began, &deadline, stop, n) != Io::done || n == 0) {
            return false;
        }
        message.append(buffer.data(), n);
        if (const auto end = message.find('\0'); end != std::string::npos) {
            message.resize(end);
            return true;
        }
    }
    return false;
}

// The later start's side: the message out, then the answer.
Io send_message(HANDLE pipe, const std::string& set_file, Clock::time_point deadline)
{
    if (const Io io = write_all(pipe, std::string_view(set_file.c_str(), set_file.size() + 1), deadline); io != Io::done) {
        return io;
    }
    Operation op;
    char answer = 0;
    DWORD n = 0;
    const BOOL began = ::ReadFile(pipe, &answer, 1, nullptr, op.get());
    const Io io = op.finish(pipe, began, &deadline, nullptr, n);
    return io == Io::done && (n != 1 || answer != yes) ? Io::gone : io;
}

// Only an absolute path, or nothing: never a flag.
bool is_acceptable(const std::string& message)
{
    try {
        return message.empty() || std::filesystem::path(std::u8string(message.begin(), message.end())).is_absolute();
    } catch (const std::system_error&) {
        return false; // not UTF-8
    }
}

} // namespace

UniqueHandle::UniqueHandle(void* handle) noexcept : handle_(handle == INVALID_HANDLE_VALUE ? nullptr : handle) {}

UniqueHandle& UniqueHandle::operator=(UniqueHandle&& other) noexcept
{
    if (this != &other) {
        reset();
        handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
}

void UniqueHandle::reset() noexcept
{
    if (handle_ != nullptr) {
        (void)::CloseHandle(std::exchange(handle_, nullptr));
    }
}

bool HandedOver::take()
{
    const UniqueHandle connection = std::move(connection_);
    // One byte into an empty buffer: it doesn't wait.
    return connection.valid() && write_all(connection.get(), {&yes, 1}, Clock::now() + read_timeout) == Io::done;
}

InstancePipe::InstancePipe(std::string_view group)
    : sid_(this_users_sid()),
      mutex_name_(name_part(group) + L"-instance"),
      pipe_name_(L"\\\\.\\pipe\\" + name_part(group) + L"-" + std::wstring(sid_.begin(), sid_.end()))
{
}

InstancePipe::~InstancePipe()
{
    if (thread_.joinable()) {
        (void)::SetEvent(stop_.get());
        thread_.join();
    }
}

// It is enough that the mutex exists, as for JUCE's lock: nobody waits on it.
InstancePipe::Lock InstancePipe::lock()
{
    OnlyThisUser rights(sid_);
    for (const wchar_t* space : {L"Global\\", L"Local\\"}) {
        UniqueHandle mutex(::CreateMutexW(rights.get(), TRUE, (space + mutex_name_).c_str()));
        const DWORD error = ::GetLastError();
        if (mutex.valid()) {
            if (error == ERROR_ALREADY_EXISTS) {
                return Lock::another;
            }
            mutex_ = std::move(mutex);
            return Lock::ours;
        }
        // Another user's app has the name on this machine: this session's, then.
    }
    return Lock::failed;
}

UniqueHandle InstancePipe::new_pipe(bool first) const
{
    OnlyThisUser rights(sid_);
    if (rights.get() == nullptr) {
        return {}; // never one that others could open
    }
    return UniqueHandle(::CreateNamedPipeW(
        pipe_name_.c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (first ? static_cast<DWORD>(FILE_FLAG_FIRST_PIPE_INSTANCE) : 0U),
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES, 64, 4096, 0,
        rights.get()));
}

InstancePipe::Result InstancePipe::start(const std::string& set_file, milliseconds timeout)
{
    const auto deadline = Clock::now() + timeout;
    for (;;) {
        switch (lock()) {
        case Lock::ours: {
            // The name may live a moment longer than the app that had it: its
            // last client still holds its end.
            const auto held = Clock::now() + milliseconds{1000};
            do {
                pipe_ = new_pipe(true);
                if (pipe_.valid()) {
                    return Result::first;
                }
                std::this_thread::sleep_for(retry_after);
            } while (!sid_.empty() && Clock::now() < held);
            mutex_.reset();
            return Result::unavailable;
        }
        case Lock::failed:
            return Result::unavailable;
        case Lock::another:
            break;
        }
        // One runs. No pipe yet, each end taken, or quitting right now: again,
        // until the time is up (if it quits, this start is the first). It may
        // not act as this user with what it is told (SECURITY_IDENTIFICATION).
        const UniqueHandle pipe(::CreateFileW(pipe_name_.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                                              FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
        if (pipe.valid() && is_users(pipe.get(), sid_)) {
            // Windows lets only the foreground process give that place away.
            if (ULONG process = 0; ::GetNamedPipeServerProcessId(pipe.get(), &process) != 0) {
                (void)::AllowSetForegroundWindow(process);
            }
            switch (send_message(pipe.get(), set_file, deadline)) {
            case Io::done:
                return Result::handed_over;
            case Io::timed_out:
                return Result::no_answer;
            case Io::gone:
                break;
            }
        }
        if (Clock::now() >= deadline) {
            return Result::no_answer;
        }
        std::this_thread::sleep_for(retry_after);
    }
}

void InstancePipe::listen(Handler handler)
{
    if (!pipe_.valid() || thread_.joinable()) {
        return;
    }
    stop_ = UniqueHandle(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!stop_.valid()) {
        return;
    }
    handler_ = std::move(handler);
    thread_ = std::thread([this, pipe = std::move(pipe_)]() mutable { serve(std::move(pipe)); });
}

void InstancePipe::serve(UniqueHandle pipe) const
{
    for (;;) {
        if (pipe.valid()) {
            Operation op;
            DWORD n = 0;
            const BOOL began = ::ConnectNamedPipe(pipe.get(), op.get());
            const Io io = op.finish(pipe.get(), began, nullptr, stop_.get(), n);
            // The next end first, so the name stays this app's.
            UniqueHandle connection = std::exchange(pipe, new_pipe(false));
            std::string message;
            if (io == Io::done && read_message(connection.get(), stop_.get(), message) && is_acceptable(message)) {
                handler_(std::make_shared<HandedOver>(std::move(message), std::move(connection)));
            }
        } else {
            pipe = new_pipe(false);
        }
        if (::WaitForSingleObject(stop_.get(), pipe.valid() ? 0 : static_cast<DWORD>(retry_after.count())) == WAIT_OBJECT_0) {
            return;
        }
    }
}

} // namespace pun::platform
