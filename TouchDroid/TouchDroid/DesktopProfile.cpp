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
        if (exiting_ || (profileBusy_ && change != Change::open)) co_return;
        auto lifetime = get_strong();
        auto profile = profile_;
        auto name = keyName_;
        auto selected = PeerChoice().SelectedIndex();
        Profile::Id pin{};
        Profile::Record peer{};
        if (change == Change::edit || change == Change::forget) {
            if (selected <= 0 || static_cast<size_t>(selected) > peers_.size()) co_return;
            auto item = std::next(peers_.begin(), selected - 1);
            pin = item->first;
            peer = item->second;
            peer.grants = grants;
        }

        profileBusy_ = true;
        host_->apply(Command::profile_blocked);
        render();
        apartment_context ui;
        co_await resume_background();
        bool success = false;
        Profile::Records snapshot;
        try {
            if (change == Change::open) {
                auto folder = Windows::Storage::ApplicationData::Current().LocalFolder().Path();
                profile = std::make_shared<Profile>(folder.c_str(), name);
                success = true;
            } else if (profile) {
                if (change == Change::renew) success = profile->renew();
                if (change == Change::forget) success = profile->forget(pin);
                if (change == Change::edit) success = profile->save(pin, peer);
            }
            if (success && profile->ready()) snapshot = profile->peers();
        } catch (...) {
            success = false;
        }

        try { co_await ui; }
        catch (hresult_error const&) { co_return; } // The dispatcher shut down.
        if (exiting_) co_return;
        profileBusy_ = false;
        profileFailed_ = !success;
        profile_ = std::move(profile);
        peers_ = std::move(snapshot);
        if (success && profile_->ready() && !preferenceFailed_)
            host_->apply(Command::profile_ready);
        refreshPeers(change == Change::edit ? selected : (!simulation_ && !peers_.empty() ? 1 : 0));
        render();
        if (change == Change::open) profileLoaded();
    }

    void MainWindow::checkIdentity()
    {
        if (exiting_ || profileBusy_ || !profile_) return;
        if (host_->snapshot().profile_ready && !profile_->ready()) {
            host_->apply(Command::profile_blocked);
            peers_.clear();
            refreshPeers(0);
            render();
        }
    }

    void MainWindow::refreshPeers(int selected)
    {
        rendering_ = true;
        auto items = PeerChoice().Items();
        items.Clear();
        items.Append(box_value(simulation_ ? L"Pixel 9 Pro  \u00b7  Simulation" : L"Select a paired phone"));
        for (auto const& [pin, record] : peers_)
            items.Append(box_value(to_hstring(record.label) + L"  \u00b7  " + fingerprint(pin, 8)));
        PeerChoice().SelectedIndex(selected > 0 && static_cast<size_t>(selected) <= peers_.size() ? selected : 0);
        rendering_ = false;
    }

    void MainWindow::changeGrants(unsigned bit)
    {
        if (profileBusy_ || !host_->snapshot().profile_ready) return;
        int index = PeerChoice().SelectedIndex();
        if (index > 0 && static_cast<size_t>(index) <= peers_.size()) {
            auto it = std::next(peers_.begin(), index - 1);
            updateProfile(Change::edit, it->second.grants ^ (1u << bit));
        } else if (simulation_) {
            host_->grants(host_->snapshot().grants ^ (1u << bit));
            rememberSample();
            render();
        }
    }

    void MainWindow::renderProfile(Snapshot const& state)
    {
        auto index = PeerChoice().SelectedIndex();
        bool real = index > 0 && static_cast<size_t>(index) <= peers_.size();
        auto selected = real ? std::next(peers_.begin(), index - 1) : peers_.end();
        const bool editable = state.profile_ready && (real || (simulation_ && state.paired));
        unsigned grants = real ? selected->second.grants : simulation_ ? state.grants : 0;
        for (unsigned i = 0; i < grants_.size(); ++i) {
            grants_[i].IsEnabled(editable);
            grants_[i].IsChecked((grants & (1u << i)) != 0);
        }
        PhoneName().Text(real ? to_hstring(selected->second.label) : hstring(simulation_ ? L"Pixel 9 Pro" : L"No phone selected"));
        if (real)
            PhoneDetail().Text(L"Offline  \u00b7  " + fingerprint(selected->first));
        else
            PhoneDetail().Text(!simulation_ ? L"Pairing requires local approval." : !state.paired ? L"Sample forgotten" :
                state.controller == Controller::unresponsive ? L"Unresponsive" :
                state.controller == Controller::connected ? L"Connected sample" : L"Offline sample");
        PeerChoice().IsEnabled(!profileBusy_ && !peers_.empty());
        Forget().IsEnabled(editable);
        RestoreSample().Visibility(!simulation_ || state.paired ? Visibility::Collapsed : Visibility::Visible);
        RestoreSample().IsEnabled(state.profile_ready);
        Renew().IsEnabled(!profileBusy_ && profile_ && !profileFailed_);
        Fingerprint().Text(profileBusy_ ? hstring(L"Checking local identity") :
            profile_ ? fingerprint(profile_->device_id()) : hstring(L"Unavailable"));
        ProfileNotice().IsOpen(!profileBusy_ && !state.profile_ready);
        ProfileNotice().Message(preferenceFailed_ ? L"Could not access local settings. Check your Windows profile and restart." :
            profileFailed_ ? L"The identity or paired devices could not be loaded or saved. Check the Windows profile before restarting. No identity was replaced." :
            L"Certificate outside its validity period. Check the clock or renew the certificate in Settings.");
    }

    void MainWindow::rememberSample()
    {
        // The sample is a UI preference only. It must never become a trusted pin.
        try {
            auto state = host_->snapshot();
            Windows::Storage::ApplicationData::Current().LocalSettings().Values().Insert(
                L"PreviewMask", box_value(state.paired ? static_cast<int>(state.grants) : -1));
        } catch (hresult_error const&) {
            preferenceFailed_ = true;
            host_->apply(Command::profile_blocked);
        }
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
