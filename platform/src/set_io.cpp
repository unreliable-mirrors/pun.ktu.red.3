// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/set_io.hpp>

#include <utility>

namespace pun::platform {

SetIo::SetIo(std::function<void()> wake) : wake_(std::move(wake)), thread_([this] { run(); }) {}

SetIo::~SetIo()
{
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    changed_.notify_all();
    thread_.join();
}

std::uint64_t SetIo::write(std::filesystem::path path, engine::SetState state)
{
    std::uint64_t ticket = 0;
    {
        std::lock_guard lock(mutex_);
        ticket = next_ticket_++;
        jobs_.push_back(Job{ticket, Kind::write, std::move(path), std::move(state)});
    }
    changed_.notify_all();
    return ticket;
}

std::uint64_t SetIo::read(std::filesystem::path path)
{
    std::uint64_t ticket = 0;
    {
        std::lock_guard lock(mutex_);
        ticket = next_ticket_++;
        jobs_.push_back(Job{ticket, Kind::read, std::move(path), {}});
    }
    changed_.notify_all();
    return ticket;
}

std::uint64_t SetIo::run(std::function<SetWriteResult()> task)
{
    std::uint64_t ticket = 0;
    {
        std::lock_guard lock(mutex_);
        ticket = next_ticket_++;
        jobs_.push_back(Job{ticket, Kind::task, {}, {}, std::move(task)});
    }
    changed_.notify_all();
    return ticket;
}

std::vector<SetIo::Done> SetIo::take_done()
{
    std::vector<Done> out;
    std::lock_guard lock(mutex_);
    out.swap(done_);
    return out;
}

std::size_t SetIo::outstanding() const
{
    std::lock_guard lock(mutex_);
    return jobs_.size() + running_ + done_.size();
}

bool SetIo::wait_idle(std::chrono::milliseconds timeout) const
{
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, timeout, [this] { return jobs_.empty() && running_ == 0 && waking_ == 0; });
}

void SetIo::run()
{
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex_);
            changed_.wait(lock, [this] { return stopping_ || !jobs_.empty(); });
            if (jobs_.empty()) {
                return; // stopping, and every job asked for is done
            }
            job = std::move(jobs_.front());
            jobs_.pop_front();
            ++running_;
        }
        Done done;
        done.ticket = job.ticket;
        done.kind = job.kind;
        const auto start = std::chrono::steady_clock::now();
        if (job.kind == Kind::write) {
            done.written = SetFile::write(job.path, job.state);
        } else if (job.kind == Kind::task) {
            done.written = job.task ? job.task() : SetWriteResult{true, {}};
        } else {
            done.read = SetFile::read(job.path);
        }
        done.ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        done.path = std::move(job.path);
        job.state = {}; // the captured samples go here, off the message thread
        job.task = {};
        {
            std::lock_guard lock(mutex_);
            done_.push_back(std::move(done));
            --running_;
            ++waking_;
        }
        changed_.notify_all();
        if (wake_) {
            wake_(); // outside the lock: it may call take_done()
        }
        {
            std::lock_guard lock(mutex_);
            --waking_;
        }
        changed_.notify_all();
    }
}

} // namespace pun::platform
