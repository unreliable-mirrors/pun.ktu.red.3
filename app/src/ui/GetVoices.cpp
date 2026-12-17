// SPDX-License-Identifier: AGPL-3.0-only
// Copyright (C) 2026 unreliable-mirrors

#include "GetVoices.h"

#include "TextCache.h"
#include "Theme.h"

#include <pun/ui/instruments.hpp>

#include <algorithm>
#include <chrono>
#include <exception>
#include <utility>

namespace pun::app {

namespace {

juce::String str(std::string_view s)
{
    return juce::String(juce::CharPointer_UTF8(s.data()), s.size());
}

juce::Rectangle<int> to_juce(const ui::Rect& r)
{
    return {r.x, r.y, r.w, r.h};
}

template <class T>
bool ready(const std::future<T>& f)
{
    return f.valid() && f.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

ui::VoicePackRow row_of(const platform::VoiceIndexPack& p, platform::VoicePackState state)
{
    using S = platform::VoiceLicenceStatus;
    ui::VoicePackRow r;
    r.name = p.name;
    r.size = p.size;
    r.voices = p.voices.size();
    r.nc = p.count(S::non_commercial);
    r.research = p.count(S::research);
    r.reserved = p.count(S::reserved);
    r.unknown = p.count(S::unknown);
    r.state = state == platform::VoicePackState::installed ? ui::VoicePackRowState::installed
              : state == platform::VoicePackState::update  ? ui::VoicePackRowState::update
                                                           : ui::VoicePackRowState::get;
    return r;
}

} // namespace

GetVoicesPanel::GetVoicesPanel()
{
    setOpaque(true);
    setWantsKeyboardFocus(false); // the instrument keys keep playing
    setMouseClickGrabsKeyboardFocus(false);
    for (auto* b : {&cancel_, &up_, &down_, &close_}) {
        b->set_colour(theme::green);
        b->setWantsKeyboardFocus(false);
        b->setMouseClickGrabsKeyboardFocus(false);
        addChildComponent(*b);
    }
    close_.setVisible(true);
    cancel_.on_tap = [this] { cancel(); };
    close_.on_tap = [this] { close(); };
    up_.on_tap = [this] { turn(-1); };
    down_.on_tap = [this] { turn(1); };
}

GetVoicesPanel::~GetVoicesPanel()
{
    if (progress_ != nullptr) {
        progress_->cancel = true;
    }
    if (download_.valid()) {
        download_.wait();
    }
    if (removal_.valid()) {
        removal_.wait();
    }
    if (listing_.valid()) {
        listing_.wait();
    }
}

void GetVoicesPanel::open()
{
    if (!open_) {
        open_ = true;
        if (!listing_.valid()) {
            start_listing(); // each open reads the list again
        }
        refresh();
        if (on_open_changed) {
            on_open_changed(true);
        }
    }
    setVisible(true);
    toFront(false);
}

void GetVoicesPanel::close()
{
    if (!open_) {
        return;
    }
    open_ = false;
    setVisible(false);
    if (on_open_changed) {
        on_open_changed(false);
    }
}

void GetVoicesPanel::start_listing()
{
    offline_ = false;
    listing_ = std::async(std::launch::async, [where = index_, folder = voices_folder_, fetch = opener] {
        Listing l;
        try {
            l.index = platform::fetch_voice_index(where, fetch);
            l.installed = platform::installed_voice_packs(folder);
        } catch (const std::exception&) {
            l.index.reason = std::string(platform::voice_download_reason::unreachable);
        }
        return l;
    });
}

void GetVoicesPanel::finish_listing()
{
    if (listing_.valid()) {
        listing_.wait();
        take_listing();
    }
}

void GetVoicesPanel::take_listing()
{
    Listing l = listing_.get();
    if (!l.index.ok()) {
        offline_ = true;
        // A list read before stays (a download or a removal may be running from it).
        if (!downloading() && !removing()) {
            asking_.reset();
            packs_.clear();
            rows_.clear();
        }
    } else if (!downloading() && !removing()) {
        asking_.reset(); // the rows may have moved
        packs_ = std::move(l.index.packs);
        rebuild_rows(l.installed);
    } else {
        rebuild_rows(l.installed); // the list as it was: the download's row stays put
    }
    page_ = std::min(page_, pages() - 1);
    refresh();
}

void GetVoicesPanel::rebuild_rows(const std::vector<platform::InstalledVoicePack>& installed)
{
    rows_.clear();
    for (const auto& p : packs_) {
        rows_.push_back(row_of(p, platform::voice_pack_state(p, installed)));
    }
}

bool GetVoicesPanel::get(std::size_t index)
{
    if (index >= packs_.size()) {
        return false;
    }
    if (downloading()) {
        set_line(str(ui::get_voices_busy), true);
        return false;
    }
    if (removing()) {
        set_line(str(ui::get_voices_wait), true);
        return false;
    }
    asking_.reset();
    const platform::VoiceIndexPack pack = packs_[index];
    getting_ = index;
    getting_name_ = pack.name;
    progress_ = std::make_shared<Progress>();
    progress_->total = pack.size;
    shown_done_ = ~std::uint64_t{0};
    download_ = std::async(std::launch::async, [pack, folder = voices_folder_, fetch = opener, list = list_voices,
                                                data_use = data_folder_use, progress = progress_] {
        Outcome o;
        try {
            o.result = platform::get_voice_pack(
                pack, folder,
                [&progress](std::uint64_t done, std::uint64_t total) {
                    progress->total = total;
                    progress->done = done;
                    return !progress->cancel.load();
                },
                [&progress](std::size_t done, std::size_t total) {
                    progress->installing = true;
                    progress->voices = total;
                    progress->checked = done;
                },
                fetch, data_use);
            if (o.result.ok && list) {
                o.voice_items = list();
            }
        } catch (const std::exception&) {
            o.result.reason = "OUT OF MEMORY";
        }
        o.installed = platform::installed_voice_packs(folder);
        return o;
    });
    set_line(str(ui::downloading_text(pack.name, 0, pack.size)), false);
    refresh();
    return true;
}

void GetVoicesPanel::cancel()
{
    if (progress_ != nullptr && !progress_->installing.load()) {
        progress_->cancel = true;
    }
}

void GetVoicesPanel::finish_download()
{
    if (download_.valid()) {
        download_.wait();
        take_download();
    }
}

void GetVoicesPanel::take_download()
{
    Outcome o = download_.get();
    progress_.reset();
    const std::string name = getting_name_;
    getting_.reset();
    rebuild_rows(o.installed);
    const auto& r = o.result;
    juce::String t;
    bool ok = false;
    if (r.ok && r.installed.has_value()) {
        ok = true;
        const auto& info = r.installed->info;
        t = str(ui::voice_pack_installed_text(info.name, info.version, info.voices.size(), info.licensed_to));
        if (o.voice_items && on_voices_installed) {
            on_voices_installed(std::move(*o.voice_items));
        }
    } else if (r.cancelled) {
        t = str(ui::download_cancelled_text(name));
    } else if (r.downloaded) {
        t = str(ui::pack_not_installed_text(r.reason, r.detail));
    } else {
        t = str(ui::download_failed_text(name, r.reason, r.detail));
    }
    say(t, !ok && !r.cancelled);
    refresh();
}

bool GetVoicesPanel::ask_remove(std::size_t index)
{
    if (index >= packs_.size() || index >= rows_.size() || !ui::voice_pack_removable(rows_[index].state) ||
        getting_ == index) {
        return false;
    }
    if (downloading() || removing()) {
        asking_.reset();
        set_line(str(ui::get_voices_wait), true);
        refresh();
        return false;
    }
    asking_ = index; // another row's armed bin goes back to the bin (refresh)
    set_line(str(ui::remove_pack_question(rows_[index])), false);
    refresh();
    return true;
}

void GetVoicesPanel::cancel_remove()
{
    if (!asking_.has_value()) {
        return;
    }
    const std::size_t asked = *asking_;
    asking_.reset();
    if (asked < rows_.size() && line_ == str(ui::remove_pack_question(rows_[asked]))) {
        set_line({}, false);
    }
    refresh();
}

bool GetVoicesPanel::remove(std::size_t index)
{
    asking_.reset();
    if (index >= packs_.size() || index >= rows_.size() || !ui::voice_pack_removable(rows_[index].state) ||
        getting_ == index) {
        return false;
    }
    if (downloading() || removing()) {
        set_line(str(ui::get_voices_wait), true);
        refresh();
        return false;
    }
    const std::string name = packs_[index].name;
    removing_ = index;
    removing_name_ = name;
    removal_ = std::async(std::launch::async, [name, folder = voices_folder_, list = list_voices,
                                               data_use = data_folder_use, release = release_voices, to_trash = trash] {
        Removal o;
        try {
            o.result = platform::remove_voice_pack(folder, name, data_use, to_trash);
            if (release) {
                for (const auto& f : o.result.removed) {
                    release(f);
                }
            }
            if (!o.result.removed.empty() && list) {
                o.voice_items = list();
            }
        } catch (const std::exception&) {
            o.result.ok = false;
            o.result.reason = "OUT OF MEMORY";
        }
        o.installed = platform::installed_voice_packs(folder);
        return o;
    });
    set_line(str(ui::get_voices_removing) + " " + str(name), false);
    refresh();
    return true;
}

void GetVoicesPanel::finish_removal()
{
    if (removal_.valid()) {
        removal_.wait();
        take_removal();
    }
}

void GetVoicesPanel::take_removal()
{
    Removal o = removal_.get();
    const std::string name = removing_name_;
    removing_.reset();
    rebuild_rows(o.installed);
    if (o.voice_items && on_voices_installed) {
        on_voices_installed(std::move(*o.voice_items)); // the VOICE list without its voices
    }
    const auto& r = o.result;
    if (r.ok) {
        say(str(ui::pack_removed_text(name)), false);
    } else {
        say(str(ui::pack_not_removed_text(name, r.reason, r.detail)), true);
    }
    refresh();
}

void GetVoicesPanel::tick(bool shown)
{
    if (open_ && !shown) {
        close();
    }
    if (ready(listing_)) {
        take_listing();
    }
    if (ready(removal_)) {
        take_removal();
    }
    if (ready(download_)) {
        take_download();
    } else if (download_.valid() && progress_ != nullptr) {
        // The progress, when it moved.
        const std::uint64_t done =
            progress_->done.load() +
            (progress_->installing.load() ? (std::uint64_t{1} << 62) + progress_->checked.load() : std::uint64_t{0});
        if (done != shown_done_) {
            shown_done_ = done;
            if (progress_->installing.load()) {
                set_line(str(ui::pack_checking_text(progress_->checked.load(), progress_->voices.load(), true)), false);
            } else {
                set_line(str(ui::downloading_text(getting_name_, progress_->done.load(), progress_->total.load())),
                         false);
            }
            refresh();
        }
    }
}

std::size_t GetVoicesPanel::pages() const noexcept
{
    return ui::get_voices_pages(rows_.size(), layout_.rows.size());
}

void GetVoicesPanel::turn(int by)
{
    const auto n = static_cast<int>(pages());
    const int p = std::clamp(static_cast<int>(page_) + by, 0, n - 1);
    page_ = static_cast<std::size_t>(p);
    cancel_remove(); // an armed bin's row is gone from the page
    refresh();
}

TapButton* GetVoicesPanel::row_key(std::size_t i) noexcept
{
    const std::size_t at = page_ * layout_.rows.size() + i;
    return i < keys_.size() && at < rows_.size() ? keys_[i].get() : nullptr;
}

DeleteButton* GetVoicesPanel::remove_bin(std::size_t i) noexcept
{
    return i < bins_.size() && bins_[i]->isVisible() ? bins_[i].get() : nullptr;
}

juce::Rectangle<int> GetVoicesPanel::row_bounds(std::size_t i) const
{
    return i < layout_.rows.size() ? to_juce(layout_.rows[i]) : juce::Rectangle<int>();
}

void GetVoicesPanel::set_line(const juce::String& text, bool warn)
{
    line_ = text;
    line_warn_ = warn;
    repaint();
}

void GetVoicesPanel::say(const juce::String& text, bool warn)
{
    set_line(text, warn);
    if (post_message) {
        post_message(text, warn ? ui::MessageKind::failure : ui::MessageKind::info);
    }
}

void GetVoicesPanel::refresh()
{
    const std::size_t per = layout_.rows.size();
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        auto& k = *keys_[i];
        const std::size_t at = page_ * per + i;
        const bool shown = at < rows_.size();
        k.setVisible(shown);
        if (!shown) {
            continue;
        }
        const bool mine = getting_ == at && progress_ != nullptr;
        const bool gone = removing_ == at;
        if (mine) {
            k.set_text(progress_->installing.load()
                           ? juce::String("INSTALLING")
                           : str(ui::download_percent_text(progress_->done.load(), progress_->total.load())));
            k.set_selected(true);
            k.set_dim(false);
        } else if (gone) {
            k.set_text(str(ui::get_voices_removing)); // issue #428: the removal's progress on its row
            k.set_selected(true);
            k.set_dim(false);
        } else {
            k.set_text(str(ui::voice_pack_state_text(rows_[at].state)));
            k.set_selected(false);
            k.set_dim(rows_[at].state == ui::VoicePackRowState::installed || downloading() || removing());
        }
    }
    // Issue #426, #428: the bin on an installed pack's row; not on the one
    // downloading, installing or being removed; dim while another job runs.
    // Only the asked pack's bin stays armed.
    const bool busy = downloading() || removing();
    for (std::size_t i = 0; i < bins_.size(); ++i) {
        auto& b = *bins_[i];
        const std::size_t at = page_ * per + i;
        const bool shown = at < rows_.size() && ui::voice_pack_removable(rows_[at].state) && getting_ != at &&
                           removing_ != at;
        if (!shown || busy || asking_ != at) {
            b.reset();
        }
        b.setVisible(shown);
        b.set_dim(busy);
    }
    const bool paged = pages() > 1;
    up_.setVisible(paged);
    down_.setVisible(paged);
    up_.set_unavailable(page_ > 0 ? "" : "FIRST");
    down_.set_unavailable(page_ + 1 < pages() ? "" : "LAST");
    cancel_.setVisible(downloading());
    cancel_.set_unavailable(progress_ != nullptr && progress_->installing.load() ? "INSTALLING" : "");
    repaint();
}

void GetVoicesPanel::resized()
{
    const int pad = ui::get_voices::pad;
    layout_ = ui::layout_get_voices({pad, pad, std::max(0, getWidth() - 2 * pad), std::max(0, getHeight() - 2 * pad)});
    cancel_.setBounds(to_juce(layout_.cancel));
    up_.setBounds(to_juce(layout_.up));
    down_.setBounds(to_juce(layout_.down));
    close_.setBounds(to_juce(layout_.close));
    while (keys_.size() > layout_.rows.size()) {
        keys_.pop_back();
    }
    while (keys_.size() < layout_.rows.size()) {
        const std::size_t i = keys_.size();
        auto k = std::make_unique<TapButton>("");
        k->set_colour(theme::green);
        k->set_text_height(18.0f);
        k->setWantsKeyboardFocus(false);
        k->setMouseClickGrabsKeyboardFocus(false);
        k->on_tap = [this, i] {
            const std::size_t at = page_ * layout_.rows.size() + i;
            if (at >= rows_.size() || getting_ == at || removing_ == at) {
                return;
            }
            if (rows_[at].state == ui::VoicePackRowState::installed) {
                set_line(str(rows_[at].name) + " IS INSTALLED", false);
                return;
            }
            (void)get(at);
        };
        addChildComponent(*k);
        keys_.push_back(std::move(k));
    }
    while (bins_.size() > layout_.rows.size()) {
        bins_.pop_back();
    }
    while (bins_.size() < layout_.rows.size()) {
        const std::size_t i = bins_.size();
        auto b = std::make_unique<DeleteButton>();
        b->set_colour(theme::lavender); // what goes: not the green of GET
        b->set_word("REMOVE");          // framed whole: wide at rest, never narrow
        b->setWantsKeyboardFocus(false);
        b->setMouseClickGrabsKeyboardFocus(false);
        b->on_arm = [this, i] { return ask_remove(page_ * layout_.rows.size() + i); };
        b->on_disarm = [this] { cancel_remove(); };
        b->on_delete = [this, i] { (void)remove(page_ * layout_.rows.size() + i); };
        addChildComponent(*b);
        bins_.push_back(std::move(b));
    }
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        const auto parts = ui::layout_get_voices_row(layout_.rows[i]);
        keys_[i]->setBounds(to_juce(parts.key));
        bins_[i]->setBounds(to_juce(parts.bin));
    }
    page_ = std::min(page_, pages() - 1);
    refresh();
}

void GetVoicesPanel::paint(juce::Graphics& g)
{
    g.fillAll(theme::background);
    g.setFont(theme::font(22.0f));
    text_cache::draw(g, str(ui::get_voices_title), to_juce(layout_.title), juce::Justification::centredLeft, true,
                     theme::lavender);
    g.setFont(theme::font(15.0f));
    text_cache::draw_fitted(g, str(ui::get_voices_disclaimer()), to_juce(layout_.disclaimer),
                            juce::Justification::centredLeft, 1, 0.6f, theme::lavender);

    const std::size_t per = layout_.rows.size();
    juce::String empty;
    if (rows_.empty()) {
        empty = listing()  ? str(ui::get_voices_reading)
                : offline_ ? str(ui::get_voices_offline)
                           : str(ui::get_voices_empty);
    }
    if (empty.isNotEmpty() && per > 0) {
        g.setFont(theme::font(17.0f));
        text_cache::draw_fitted(g, empty, to_juce(layout_.rows.front()), juce::Justification::centredLeft, 2, 0.6f,
                                offline_ ? theme::lavender : theme::dim(theme::lavender));
    }
    for (std::size_t i = 0; i < per; ++i) {
        const std::size_t at = page_ * per + i;
        if (at >= rows_.size()) {
            break;
        }
        const auto& row = rows_[at];
        const auto r = to_juce(layout_.rows[i]);
        const auto info = r.withWidth(ui::layout_get_voices_row(layout_.rows[i]).info.w);
        const bool installed = row.state == ui::VoicePackRowState::installed;
        g.setColour(theme::dim(theme::green));
        g.drawRect(info, 1);
        auto in = info.reduced(10, 4);
        g.setFont(theme::font(20.0f));
        text_cache::draw_fitted(g, str(row.name), in.removeFromTop(26), juce::Justification::centredLeft, 1, 0.6f,
                                installed ? theme::dim(theme::green) : theme::green);
        g.setFont(theme::font(14.0f));
        text_cache::draw_fitted(g, str(ui::voice_pack_row_detail(row)), in, juce::Justification::centredLeft, 1, 0.6f,
                                theme::lavender);
    }
    if (offline_ && !rows_.empty()) {
        // A list read before, the index unreachable now: said in the line's place.
        g.setFont(theme::font(15.0f));
        text_cache::draw_fitted(g, str(ui::get_voices_offline), to_juce(layout_.line), juce::Justification::centredLeft,
                                1, 0.6f, theme::lavender);
    } else if (line_.isNotEmpty()) {
        g.setFont(theme::font(16.0f));
        text_cache::draw_fitted(g, line_, to_juce(layout_.line), juce::Justification::centredLeft, 1, 0.6f,
                                line_warn_ ? theme::lavender : theme::green);
    }
}

} // namespace pun::app
