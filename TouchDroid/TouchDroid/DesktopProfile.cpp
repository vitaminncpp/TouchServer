#include "pch.h"
#include "MainWindow.xaml.h"
#include <winrt/Windows.Storage.h>
#include <iterator>

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace touchdroid::receiver;

namespace {
    hstring fingerprint(touchdroid::protocol::DeviceId const& id, size_t count = 32)
    {
        constexpr wchar_t hex[] = L"0123456789ABCDEF";
        std::wstring text;
        for (size_t i = 0; i < count; ++i) {
            if (i && i % 2 == 0) text += L' ';
            text += hex[id[i] >> 4];
            text += hex[id[i] & 15];
        }
        return hstring(text);
    }
}

namespace winrt::TouchDroid::implementation
{
    // Only one profile operation may be outstanding. The UI uses a snapshot
    // while CNG, DPAPI and disk operations are running on the thread pool.
    fire_and_forget MainWindow::updateProfile(Change change, unsigned grants)
    {
        if (exiting_ || pairingBusy_ || (profileBusy_ && change != Change::open)) co_return;
        auto lifetime = get_strong();
        auto profile = profile_;
        auto name = keyName_;
        auto selected = selectedPeer();
        auto listener = listener_;
        auto generation = generation_.value;
        std::uint64_t ticket{};
        Profile::Id pin{};
        Profile::Record peer{};
        if (change == Change::edit || change == Change::forget) {
            if (!selected) co_return;
            pin = *selected;
            peer = peers_.at(pin);
            peer.grants = grants;
        }

        const bool peerMutation = (change == Change::edit || change == Change::forget);
        profileBusy_ = true;
        if (peerMutation) {
            // Only block and invalidate the affected pin; leave unrelated controllers intact.
            if (listener) ticket = listener->request_block(pin, change == Change::forget
                ? session::close_revoked : session::close_forbidden);
        } else {
            host_->apply(Command::profile_blocked);
        }
        render();
        apartment_context ui;
        co_await resume_background();
        bool success = false;
        Profile::Records snapshot;
        Profile::Id desktopId{};
        try {
            if (change == Change::open) {
                auto folder = Windows::Storage::ApplicationData::Current().LocalFolder().Path();
                profile = std::make_shared<Profile>(folder.c_str(), name);
                success = true;
            } else if (profile) {
                if (peerMutation) {
                    if (listener) listener->wait_for_command(ticket);
                    profile->set_pin_blocked(pin, true);
#ifdef TD_HOST_SMOKE
                    if (smoke_ && editGate_) co_await resume_on_signal(editGate_.get(), std::chrono::seconds(5));
#endif
                }
                if (change == Change::renew) success = profile->renew();
                if (change == Change::forget) success = profile->forget(pin);
                if (change == Change::edit) success = profile->save(pin, peer);
            }
            if (profile) {
                desktopId = profile->device_id();
                if (profile->ready()) snapshot = profile->peers_snapshot();
            }
        } catch (...) {
            success = false;
        }

        try { co_await ui; }
        catch (hresult_error const&) { co_return; } // The dispatcher shut down.
        profileBusy_ = false;
        if (exiting_) { completeExit(); co_return; }
        if (peerMutation) {
            if (success) failedPeers_.erase(pin);
            else failedPeers_.insert(pin);
            if (success && listener_ && generation_.current(generation)) {
                if (change == Change::forget) listener_->notify_peer_forgotten(pin);
                else listener_->notify_peer_updated(pin, peer.grants);
            }
        } else {
            profileFailed_ = !success;
            if (success && change == Change::open) failedPeers_.clear();
        }
        desktopId_ = desktopId;
        profile_ = std::move(profile);
        if (success || peerMutation) peers_ = std::move(snapshot);
        if (!peerMutation && success && profile_->ready() && !preferenceFailed_)
            host_->apply(Command::profile_ready);
        refreshPeers(selected);
        render();
        if (change == Change::open) profileLoaded();
    }

    void MainWindow::checkIdentity()
    {
        if (exiting_ || profileBusy_ || pairingBusy_ || !profile_) return;
        if (host_->snapshot().profile_ready && !profile_->ready()) {
            host_->apply(Command::profile_blocked);
            peers_.clear();
            refreshPeers(std::nullopt);
            render();
        }
    }

    std::optional<MainWindow::Profile::Id> MainWindow::selectedPeer()
    {
        auto index = PeerChoice().SelectedIndex();
        if (index <= 0 || static_cast<size_t>(index) > peers_.size()) return {};
        return std::next(peers_.begin(), index - 1)->first;
    }

    void MainWindow::refreshPeers(std::optional<Profile::Id> selected)
    {
        rendering_ = true;
        auto items = PeerChoice().Items();
        items.Clear();
        items.Append(box_value(L"Select a paired phone"));
        for (auto const& [pin, record] : peers_)
            items.Append(box_value(to_hstring(record.label) + L"  \u00b7  " + fingerprint(pin, 8)));
        PeerChoice().SelectedIndex(selected_index(peers_, selected));
        rendering_ = false;
    }

    void MainWindow::changeGrants(unsigned bit)
    {
        if (profileBusy_ || !host_->snapshot().profile_ready) return;
        int index = PeerChoice().SelectedIndex();
        if (index > 0 && static_cast<size_t>(index) <= peers_.size()) {
            auto it = std::next(peers_.begin(), index - 1);
            updateProfile(Change::edit, it->second.grants ^ (1u << bit));
        }
    }

    void MainWindow::renderProfile(Snapshot const& state)
    {
        auto index = PeerChoice().SelectedIndex();
        bool real = index > 0 && static_cast<size_t>(index) <= peers_.size();
        auto selected = real ? std::next(peers_.begin(), index - 1) : peers_.end();
        const bool editable = state.profile_ready && real && !profileBusy_ && !pairingBusy_;
        unsigned grants = real ? selected->second.grants : 0;
        for (unsigned i = 0; i < grants_.size(); ++i) {
            grants_[i].IsEnabled(editable);
            grants_[i].IsChecked((grants & (1u << i)) != 0);
        }
        PhoneName().Text(real ? to_hstring(selected->second.label) : hstring(L"No phone selected"));
        if (real) {
            bool blocked = failedPeers_.count(selected->first) != 0;
            bool activeMatch = session_.occupied() && session_.peer_id == selected->first;
            hstring rowState = blocked ? L"Access blocked (storage error)" :
                activeMatch ? (session_.state == SessionState::unresponsive ? L"Unresponsive" : L"Connected") :
                L"Offline";
            PhoneDetail().Text(rowState + L"  \u00b7  " + fingerprint(selected->first));
        } else {
            PhoneDetail().Text(L"Pair a phone from Overview or select a saved phone.");
        }
        PeerChoice().IsEnabled(!profileBusy_ && !peers_.empty());
        Forget().IsEnabled(editable);
        Renew().IsEnabled(!profileBusy_ && !pairingBusy_ && profile_ && !profileFailed_);
        RetryProfile().Visibility(profileFailed_ && !preferenceFailed_ ? Visibility::Visible : Visibility::Collapsed);
        RetryProfile().IsEnabled(!profileBusy_);
        Fingerprint().Text(profileBusy_ ? hstring(L"Checking local identity") :
            profile_ ? fingerprint(desktopId_) : hstring(L"Unavailable"));
        ProfileNotice().IsOpen(inputHealth_.has_failure || (!profileBusy_ && (!state.profile_ready || !failedPeers_.empty())));
        ProfileNotice().Title(inputHealth_.has_failure ? L"Input stopped" :
            !failedPeers_.empty() ? L"Phone access blocked" : L"Receiver unavailable");
        ProfileNotice().Message(preferenceFailed_ ? L"Could not access local settings. Check your Windows profile and restart." :
            inputHealth_.unresolved_release ? L"Remote input could not be completely released. Check for stuck keys or mouse buttons before resuming." :
            inputHealth_.has_failure ? L"Remote input stopped after a Windows injection failure. No commands were replayed." :
            !failedPeers_.empty() ? L"A phone could not be saved. Retry the change in Paired devices or pair again. Affected access stays blocked." :
            profileFailed_ ? L"The identity or paired devices could not be loaded or saved. Check your Windows profile and retry. No identity was replaced." :
            L"Certificate outside its validity period. Check the clock or renew the certificate in Settings.");
    }

    void MainWindow::saveSetting(wchar_t const* key, bool value)
    {
        try {
            Windows::Storage::ApplicationData::Current().LocalSettings().Values().Insert(key, box_value(value));
        } catch (hresult_error const&) {
            preferenceFailed_ = true;
            host_->apply(Command::profile_blocked);
        }
    }
}
