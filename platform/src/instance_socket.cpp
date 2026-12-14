// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/instance_socket.hpp>

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace pun::platform {

namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

constexpr char yes = '+';                         // the answer: taken
constexpr std::size_t message_bytes_max = 16384;  // a path is at most 4096 (PATH_MAX)
constexpr milliseconds read_timeout{1000};        // a start that connects sends at once
constexpr milliseconds retry_after{20};

int ms_left(Clock::time_point deadline)
{
    const auto left = std::chrono::ceil<milliseconds>(deadline - Clock::now()).count();
    return static_cast<int>(std::clamp<std::int64_t>(left, 0, 60'000));
}

// The folder is this user's and nobody else can open it. lstat: a link
// somebody put there doesn't count.
bool is_private(const std::string& folder)
{
    struct stat s{};
    return ::lstat(folder.c_str(), &s) == 0 && S_ISDIR(s.st_mode) && s.st_uid == ::geteuid()
        && (s.st_mode & (S_IRWXG | S_IRWXO)) == 0;
}

bool same_user(int connection)
{
    ucred peer{};
    socklen_t size = sizeof(peer);
    return ::getsockopt(connection, SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 && peer.uid == ::geteuid();
}

// The group as a file name: letters, digits, '.', '-' stay, the rest is %XX
// (so two ids never share a name, and none leaves the folder).
std::string file_name(std::string_view group)
{
    constexpr std::string_view hex = "0123456789ABCDEF";
    std::string name;
    for (const char c : group) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-') {
            name += c;
        } else {
            const auto byte = static_cast<unsigned char>(c);
            name += '%';
            name += hex[byte >> 4];
            name += hex[byte & 15];
        }
    }
    return name;
}

sockaddr_un address_of(const std::string& path)
{
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    std::copy_n(path.begin(), std::min(path.size(), sizeof(a.sun_path) - 1), a.sun_path);
    return a;
}

UniqueFd new_socket() { return UniqueFd(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0)); }

// One message, up to its 0. False: it never came whole.
bool read_message(int connection, int stop, std::string& message)
{
    const auto deadline = Clock::now() + read_timeout;
    std::array<char, 4096> buffer{};
    while (message.size() <= message_bytes_max) {
        std::array<pollfd, 2> wait{{{connection, POLLIN, 0}, {stop, POLLIN, 0}}};
        const int ready = ::poll(wait.data(), wait.size(), ms_left(deadline));
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready <= 0 || wait[1].revents != 0) {
            return false;
        }
        const auto n = ::recv(connection, buffer.data(), buffer.size(), 0);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
            continue;
        }
        if (n <= 0) {
            return false; // gone before the end
        }
        message.append(buffer.data(), static_cast<std::size_t>(n));
        if (const auto end = message.find('\0'); end != std::string::npos) {
            message.resize(end);
            return true;
        }
    }
    return false;
}

enum class Sent { taken, gone, timed_out };

// The later start's side: the message out, then the answer.
Sent send_message(int connection, const std::string& set_file, Clock::time_point deadline)
{
    const std::string message = set_file + '\0';
    std::size_t sent = 0;
    for (;;) {
        const bool sending = sent < message.size();
        pollfd wait{connection, static_cast<short>(sending ? POLLOUT : POLLIN), 0};
        const int ready = ::poll(&wait, 1, ms_left(deadline));
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready <= 0) {
            return Sent::timed_out;
        }
        char answer = 0;
        const auto n = sending ? ::send(connection, message.data() + sent, message.size() - sent, MSG_NOSIGNAL)
                               : ::recv(connection, &answer, 1, 0);
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) {
            continue;
        }
        if (n <= 0) {
            return Sent::gone; // the running app closed it without taking it
        }
        if (!sending) {
            return answer == yes ? Sent::taken : Sent::gone;
        }
        sent += static_cast<std::size_t>(n);
    }
}

} // namespace

UniqueFd& UniqueFd::operator=(UniqueFd&& other) noexcept
{
    if (this != &other) {
        reset();
        fd_ = other.release();
    }
    return *this;
}

int UniqueFd::release() noexcept { return std::exchange(fd_, -1); }

void UniqueFd::reset() noexcept
{
    if (fd_ >= 0) {
        const int error = errno; // the caller may still ask why it failed
        (void)::close(std::exchange(fd_, -1));
        errno = error;
    }
}

bool HandedOver::take()
{
    const UniqueFd connection = std::move(connection_);
    return connection.valid() && ::send(connection.get(), &yes, 1, MSG_NOSIGNAL) == 1;
}

std::vector<std::filesystem::path> InstanceSocket::default_folders()
{
    const std::string uid = std::to_string(::geteuid());
    std::vector<std::filesystem::path> folders;
    if (const char* runtime = std::getenv("XDG_RUNTIME_DIR"); runtime != nullptr && *runtime == '/') {
        folders.emplace_back(runtime);
    }
    folders.emplace_back("/run/user/" + uid);
    folders.emplace_back("/tmp/" + std::string("pun.ktu.red.3-") + uid);
    return folders;
}

InstanceSocket::InstanceSocket(std::string_view group, std::vector<std::filesystem::path> folders)
{
    const std::string name = file_name(group);
    for (std::size_t i = 0; i < folders.size(); ++i) {
        const std::string folder = folders[i].string();
        if (i + 1 == folders.size()) {
            (void)::mkdir(folder.c_str(), S_IRWXU); // there already: is_private says if it's ours
        }
        const std::string socket_path = folder + "/" + name + ".sock";
        if (is_private(folder) && socket_path.size() < sizeof(sockaddr_un::sun_path)) {
            lock_path_ = folder + "/" + name + ".lock";
            socket_path_ = socket_path;
            return;
        }
    }
}

InstanceSocket::~InstanceSocket()
{
    if (thread_.joinable()) {
        const std::uint64_t one = 1;
        (void)!::write(stop_.get(), &one, sizeof(one));
        thread_.join();
    }
    if (socket_.valid()) {
        (void)::unlink(socket_path_.c_str()); // before the lock goes: it is still ours
    }
}

// The lock file stays there for good: removing it could leave two starts
// each holding "the" lock.
bool InstanceSocket::lock()
{
    UniqueFd file(::open(lock_path_.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, S_IRUSR | S_IWUSR));
    if (!file.valid() || ::flock(file.get(), LOCK_EX | LOCK_NB) != 0) {
        return false;
    }
    // The sticky bit: clean-ups of XDG_RUNTIME_DIR and /tmp leave it alone.
    (void)::fchmod(file.get(), S_ISVTX | S_IRUSR | S_IWUSR);
    lock_ = std::move(file);
    return true;
}

bool InstanceSocket::open_socket()
{
    UniqueFd s = new_socket();
    const sockaddr_un address = address_of(socket_path_);
    (void)::unlink(socket_path_.c_str()); // one left by a crash: the lock is ours, so nobody listens there
    if (!s.valid() || ::bind(s.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) {
        return false;
    }
    (void)::chmod(socket_path_.c_str(), S_ISVTX | S_IRUSR | S_IWUSR);
    if (::listen(s.get(), 16) != 0) {
        (void)::unlink(socket_path_.c_str());
        return false;
    }
    socket_ = std::move(s);
    return true;
}

InstanceSocket::Result InstanceSocket::start(const std::string& set_file, milliseconds timeout)
{
    if (lock_path_.empty()) {
        return Result::unavailable;
    }
    const auto deadline = Clock::now() + timeout;
    const sockaddr_un address = address_of(socket_path_);
    for (;;) {
        if (lock()) {
            if (open_socket()) {
                return Result::first;
            }
            lock_.reset();
            return Result::unavailable;
        }
        if (errno != EWOULDBLOCK && errno != EINTR) {
            return Result::unavailable; // the lock file can't be opened
        }
        // One runs. Not listening yet, its queue full, or quitting right now:
        // again, until the time is up (if it quits, this start is the first).
        const UniqueFd connection = new_socket();
        if (connection.valid()
            && ::connect(connection.get(), reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0) {
            switch (send_message(connection.get(), set_file, deadline)) {
            case Sent::taken:
                return Result::handed_over;
            case Sent::timed_out:
                return Result::no_answer;
            case Sent::gone:
                break;
            }
        }
        if (Clock::now() >= deadline) {
            return Result::no_answer;
        }
        std::this_thread::sleep_for(retry_after);
    }
}

void InstanceSocket::listen(Handler handler)
{
    if (!socket_.valid() || thread_.joinable()) {
        return;
    }
    stop_ = UniqueFd(::eventfd(0, EFD_CLOEXEC));
    if (!stop_.valid()) {
        return;
    }
    handler_ = std::move(handler);
    thread_ = std::thread([this] { serve(); });
}

void InstanceSocket::serve() const
{
    for (;;) {
        std::array<pollfd, 2> wait{{{socket_.get(), POLLIN, 0}, {stop_.get(), POLLIN, 0}}};
        if (::poll(wait.data(), wait.size(), -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        if (wait[1].revents != 0) {
            return;
        }
        UniqueFd connection(::accept4(socket_.get(), nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK));
        if (!connection.valid()) {
            if (errno == EMFILE || errno == ENFILE || errno == ENOMEM || errno == ENOBUFS) {
                std::this_thread::sleep_for(retry_after); // the connection still waits: not a busy loop
            }
            continue;
        }
        std::string message;
        // Only an absolute path, or nothing: never a flag.
        if (same_user(connection.get()) && read_message(connection.get(), stop_.get(), message)
            && (message.empty() || message.front() == '/')) {
            handler_(std::make_shared<HandedOver>(std::move(message), std::move(connection)));
        }
    }
}

} // namespace pun::platform
