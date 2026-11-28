// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include <pun/platform/input_manager.hpp>

#include <algorithm>

namespace pun::platform {

double input_clock_seconds() noexcept
{
    return juce::Time::getMillisecondCounterHiRes() * 0.001;
}

// One source, and the sink it posts into.
class InputManager::Slot final : public InputSink {
public:
    Slot(InputManager& owner, std::uint32_t id, juce::String kind, std::unique_ptr<InputSource> source,
         std::size_t queue_capacity)
        : owner_(owner), id_(id), kind_(std::move(kind)), source_(std::move(source)), queue_(queue_capacity)
    {
    }

    void post(engine::ControlEvent event) override
    {
        JUCE_ASSERT_MESSAGE_THREAD
        event.source = id_;
        owner_.map(*this, event);
    }

    bool post_from_device_thread(engine::ControlEvent event) noexcept override
    {
        event.source = id_;
        if (!queue_.try_push(event)) {
            owner_.dropped_events_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        owner_.triggerAsyncUpdate(); // posts a message (not for the audio thread; fine here)
        return true;
    }

    void device_connected(std::uint32_t device, const juce::String& name) override
    {
        JUCE_ASSERT_MESSAGE_THREAD
        devices_[device] = name;
    }

    void device_disconnected(std::uint32_t device) override
    {
        JUCE_ASSERT_MESSAGE_THREAD
        owner_.drain(*this); // its last events first, so a late note on cannot stick
        devices_.erase(device);
        owner_.mapper_.release_device(id_, device, owner_.scratch_);
        owner_.push_pending(this, 0.0);
    }

    void release_all() override
    {
        JUCE_ASSERT_MESSAGE_THREAD
        owner_.drain(*this);
        owner_.mapper_.release_source(id_, owner_.scratch_);
        owner_.push_pending(this, 0.0);
    }

    InputManager& owner_;
    const std::uint32_t id_;
    const juce::String kind_;
    std::unique_ptr<InputSource> source_;
    engine::SpscQueue<engine::ControlEvent> queue_; // device thread -> message thread
    std::map<std::uint32_t, juce::String> devices_;
    Latency latency_;
    bool started_ = false;
};

InputManager::InputManager(CommandSink sink, engine::Mapping mapping)
    : InputManager(std::move(sink), std::move(mapping), Options{})
{
}

InputManager::InputManager(CommandSink sink, engine::Mapping mapping, Options options)
    : sink_(std::move(sink)), options_(options), mapper_(std::move(mapping))
{
    scratch_.reserve(64);
}

InputManager::~InputManager()
{
    cancelPendingUpdate();
    for (auto& slot : slots_) {
        if (slot->started_) {
            slot->source_->stop();
            slot->started_ = false;
        }
    }
    process_pending();
    release_all();
}

void InputManager::register_factory(const juce::String& kind, InputSourceFactory factory)
{
    factories_[kind] = std::move(factory);
}

juce::StringArray InputManager::kinds() const
{
    juce::StringArray result;
    for (const auto& entry : factories_) {
        result.add(entry.first);
    }
    return result;
}

InputSource* InputManager::add_source(const juce::String& kind)
{
    JUCE_ASSERT_MESSAGE_THREAD
    const auto it = factories_.find(kind);
    if (it == factories_.end() || !it->second) {
        return nullptr;
    }
    std::unique_ptr<InputSource> source = it->second();
    if (source == nullptr) {
        return nullptr;
    }
    const auto id = static_cast<std::uint32_t>(slots_.size() + 1); // 0 = no source
    slots_.push_back(std::make_unique<Slot>(*this, id, kind, std::move(source), options_.device_queue_capacity));
    Slot& slot = *slots_.back();
    slot.source_->start(slot);
    slot.started_ = true;
    return slot.source_.get();
}

void InputManager::add_all_sources()
{
    for (const auto& entry : factories_) {
        const bool exists = std::any_of(slots_.begin(), slots_.end(),
                                        [&](const auto& slot) { return slot->kind_ == entry.first; });
        if (!exists) {
            (void)add_source(entry.first);
        }
    }
}

std::vector<InputSource*> InputManager::sources() const
{
    std::vector<InputSource*> result;
    for (const auto& slot : slots_) {
        result.push_back(slot->source_.get());
    }
    return result;
}

void InputManager::set_mapping(engine::Mapping mapping)
{
    JUCE_ASSERT_MESSAGE_THREAD
    process_pending(); // events that arrived under the old mapping map under it
    mapper_.set_mapping(std::move(mapping));
}

void InputManager::process_pending()
{
    JUCE_ASSERT_MESSAGE_THREAD
    for (auto& slot : slots_) {
        drain(*slot);
    }
}

void InputManager::drain(Slot& slot)
{
    engine::ControlEvent event;
    while (slot.queue_.try_pop(event)) {
        map(slot, event);
    }
}

void InputManager::post(InputSource& from, engine::ControlEvent event)
{
    if (Slot* slot = slot_of(from)) {
        slot->post(event);
    }
}

void InputManager::release_all()
{
    JUCE_ASSERT_MESSAGE_THREAD
    mapper_.release_all(scratch_);
    push_pending(nullptr, 0.0);
}

void InputManager::map(Slot& slot, const engine::ControlEvent& event)
{
    ++stats_.events;
    last_event_ = event;
    if (intercept && intercept(event)) {
        return; // MIDI learn took it (issue #79)
    }
    mapper_.handle(event, scratch_, &app_scratch_);
    push_pending(&slot, event.time);
    if (!app_scratch_.empty()) {
        std::vector<engine::AppAction> actions;
        actions.swap(app_scratch_);
        for (const auto& action : actions) {
            if (on_app_action) {
                on_app_action(action);
            }
        }
    }
}

void InputManager::push_pending(Slot* slot, double event_time)
{
    if (scratch_.empty()) {
        return;
    }
    for (const engine::Command& command : scratch_) {
        if (sink_ && sink_(command)) {
            ++stats_.commands;
        } else {
            ++stats_.dropped_commands;
        }
    }
    scratch_.clear();
    if (slot != nullptr && event_time > 0.0) {
        const double ms = std::max(0.0, (input_clock_seconds() - event_time) * 1000.0);
        Latency& l = slot->latency_;
        ++l.count;
        l.last_ms = ms;
        l.max_ms = std::max(l.max_ms, ms);
        l.total_ms += ms;
    }
}

InputManager::Slot* InputManager::slot_of(const InputSource& source) const
{
    for (const auto& slot : slots_) {
        if (slot->source_.get() == &source) {
            return slot.get();
        }
    }
    return nullptr;
}

std::vector<InputManager::Device> InputManager::devices() const
{
    std::vector<Device> result;
    for (const auto& slot : slots_) {
        for (const auto& [device, name] : slot->devices_) {
            result.push_back({slot->source_->name(), device, name});
        }
    }
    return result;
}

InputManager::Stats InputManager::stats() const noexcept
{
    Stats s = stats_;
    s.dropped_events = dropped_events_.load(std::memory_order_relaxed);
    return s;
}

InputManager::Latency InputManager::latency(const InputSource& source) const
{
    const Slot* slot = slot_of(source);
    return slot != nullptr ? slot->latency_ : Latency{};
}

juce::String InputManager::source_name(std::uint32_t source) const
{
    if (source == 0 || source > slots_.size()) {
        return {};
    }
    return slots_[source - 1]->source_->name();
}

} // namespace pun::platform
