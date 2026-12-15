// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/ui/cpu_monitor.hpp>

namespace pun::ui {

void CpuMonitor::second(float worst, float mean) noexcept
{
    worst_ = worst;
    history_[head_] = worst;
    head_ = (head_ + 1) % history_seconds;
    if (count_ < history_seconds) {
        ++count_;
    }
    if (mean >= cpu_alarm) {
        raise(); // a whole second at 85% or more
    }
}

void CpuMonitor::dropouts(std::uint64_t total) noexcept
{
    if (total < total_) {
        // The counter restarted (a new device): start from it.
        total_ = total;
        cleared_at_ = total;
        return;
    }
    if (total > total_) {
        total_ = total;
        raise();
    }
}

void CpuMonitor::raise() noexcept
{
    if (!alarm_) {
        ++alarms_; // a new alarm, not one already on
    }
    alarm_ = true;
}

void CpuMonitor::clear() noexcept
{
    alarm_ = false;
    cleared_at_ = total_;
}

CpuLevel CpuMonitor::level() const noexcept
{
    if (alarm_) {
        return CpuLevel::alarm;
    }
    return worst_ >= cpu_high ? CpuLevel::high : CpuLevel::ok;
}

float CpuMonitor::history(std::size_t ago) const noexcept
{
    if (ago >= count_) {
        return 0.0f;
    }
    return history_[(head_ + history_seconds - 1 - ago) % history_seconds];
}

} // namespace pun::ui
