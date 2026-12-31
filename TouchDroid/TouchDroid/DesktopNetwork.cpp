#include "pch.h"
#include "MainWindow.xaml.h"
#include <touchdroid/windows_input.hpp>
#include <touchdroid/windows_clipboard.hpp>
#include <robuffer.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Windows.Networking.Connectivity.h>
#include <winrt/Windows.Storage.Streams.h>

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace touchdroid::windows;
using winrt::Windows::Networking::Connectivity::NetworkInformation;

namespace {
    hstring pairFingerprint(touchdroid::protocol::DeviceId const& id)
    {
        constexpr wchar_t hex[] = L"0123456789ABCDEF";
        std::wstring text;
        for (size_t i = 0; i < id.size(); ++i) {
            if (i && i % 2 == 0) text += L' ';
            text += hex[id[i] >> 4];
            text += hex[id[i] & 15];
        }
        return hstring(text);
    }

    Media::Imaging::WriteableBitmap qrBitmap(QrMatrix const& matrix)
    {
        constexpr int scale = 4;
        const int side = matrix.size * scale;
        Media::Imaging::WriteableBitmap bitmap(side, side);
        auto buffer = bitmap.PixelBuffer();
        auto access = buffer.as<::Windows::Storage::Streams::IBufferByteAccess>();
        BYTE* bytes{};
        if (FAILED(access->Buffer(&bytes)) || !bytes) return bitmap;
        auto pixels = reinterpret_cast<std::uint32_t*>(bytes);
        for (int y = 0; y < side; ++y) {
            int my = y / scale;
            for (int x = 0; x < side; ++x) {
                int mx = x / scale;
                bool dark = matrix.dark[static_cast<size_t>(my) * matrix.size + mx] != 0;
                pixels[static_cast<size_t>(y) * side + x] = dark ? 0xFF000000u : 0xFFFFFFFFu;
            }
        }
        bitmap.Invalidate();
        return bitmap;
    }

    hstring formatPin(std::string const& pin)
    {
        if (pin.size() != 6) return {};
        std::wstring out;
        out.reserve(7);
        for (size_t i = 0; i < 6; ++i) {
            if (i == 3) out += L' ';
            out += static_cast<wchar_t>(pin[i]);
        }
        return hstring(out);
    }
}

namespace winrt::TouchDroid::implementation
{
    void MainWindow::bindNetwork()
    {
        auto weak = get_weak();
        auto queue = DispatcherQueue();
        try {
            networkChanged_ = NetworkInformation::NetworkStatusChanged([weak, queue](auto&&) {
                queue.TryEnqueue([weak] {
                    if (auto self = weak.get(); self && !self->exiting_) self->refreshNetwork();
                });
            });
        } catch (hresult_error const&) {
            // The network worker also checks profiles and addresses every two seconds.
        }
        SwitchIP().Click([weak](auto&&, auto&&) {
            if (auto self = weak.get(); self && !self->exiting_) {
                self->prefer6_ = !self->prefer6_;
                self->render();
            }
        });
        RetryNetwork().Click([weak](auto&&, auto&&) {
            if (auto self = weak.get(); self && !self->exiting_) self->refreshNetwork();
        });
        constexpr wchar_t const* labels[] = { L"Pointer and scrolling", L"Mouse buttons",
            L"Keyboard and text", L"Named shortcuts", L"Media", L"Read desktop clipboard",
            L"Write desktop clipboard" };
        for (unsigned i = 0; i < approvalGrants_.size(); ++i) {
            approvalGrants_[i].Content(box_value(labels[i]));
            ApprovalGrants().Children().Append(approvalGrants_[i]);
        }
    }

    void MainWindow::rememberInputHealth(InputHealth const& health)
    {
        if (!health.has_failure) return;
        inputHealth_.has_failure = true;
        inputHealth_.unresolved_release |= health.unresolved_release;
        inputHealth_.close_code = health.close_code;
    }

    fire_and_forget MainWindow::retireListener(bool paused)
    {
        if (!listener_) co_return;
        auto lifetime = get_strong();
        auto retiring = std::move(listener_);
        generation_.advance();
        retiring_ = true;
        disconnecting_ = 0;
        namespace sess = touchdroid::receiver::session;
        auto reason = paused ? sess::close_paused : sess::close_normal;
        retiring->request_stop(reason);
        apartment_context ui;
        co_await resume_background();
        auto health = retiring->stop_and_collect(reason);
        retiring.reset();
        try { co_await ui; } catch (hresult_error const&) { co_return; }
        retiring_ = false;
        rememberInputHealth(health);
        if (exiting_) completeExit();
        else render();
    }

    void MainWindow::stopNetwork()
    {
        if (networkChanged_.value) NetworkInformation::NetworkStatusChanged(networkChanged_);
        networkChanged_ = {};
        retireListener(false);
        pairing_ = {};
        session_ = {};
        if (!lastQrUri_.empty()) pairing::secure_clear(lastQrUri_.data(), lastQrUri_.size());
        lastQrUri_.clear();
    }

    void MainWindow::refreshNetwork()
    {
        if (exiting_) return;
#ifdef TD_HOST_SMOKE
        if (smoke_) { render(); return; }
#endif
        host_->apply(Command::offline);
        if (link_.state == LinkState::failed) retireListener(true);
        else if (listener_) listener_->refresh();
        link_ = {};
        pairing_ = {};
        session_ = {};
        render();
    }

    fire_and_forget MainWindow::toggleLivePairing()
    {
        if (exiting_ || !listener_ || pairingBusy_ || profileBusy_) co_return;
        if (pairing_.phase != PairingPhase::closed) {
            listener_->close_pairing();
            co_return;
        }
        auto lifetime = get_strong();
        auto listener = listener_;
        auto generation = generation_.value;
        pairingBusy_ = true;
        render();
        apartment_context ui;
        co_await resume_background();
        bool opened = listener->open_pairing();
        try { co_await ui; } catch (hresult_error const&) { co_return; }
        pairingBusy_ = false;
        if (exiting_) { completeExit(); co_return; }
        if (generation_.current(generation) && !opened)
            announce(L"Pairing could not start. Check the network and try again.");
        render();
    }

    fire_and_forget MainWindow::decidePairing(bool approve, std::uint64_t attempt)
    {
        if (exiting_ || !listener_ || pairingBusy_ || profileBusy_ ||
            !pairing_.pending || pairing_.pending->attempt_id != attempt) co_return;
        if (!approve) {
            listener_->deny_pairing(attempt);
            DenyPairing().IsEnabled(false);
            ApprovePairing().IsEnabled(false);
            co_return;
        }
        unsigned mask = 0;
        for (unsigned i = 0; i < approvalGrants_.size(); ++i) {
            auto checked = approvalGrants_[i].IsChecked();
            if (checked && checked.Value()) mask |= 1u << i;
        }
        auto lifetime = get_strong();
        auto listener = listener_;
        auto profile = profile_;
        auto generation = generation_.value;
        auto pin = pairing_.pending->id;
        pairingBusy_ = true;
        render();
        apartment_context ui;
        co_await resume_background();
        bool accepted = listener->approve_pairing(attempt, mask);
        auto records = profile->peers_snapshot();
        auto blocked = profile->is_pin_blocked(pin);
        try { co_await ui; } catch (hresult_error const&) { co_return; }
        pairingBusy_ = false;
        if (exiting_) { completeExit(); co_return; }
        // Persistence may have completed during a pause. Restore selection by
        // pin, but never apply an obsolete attempt to a replacement listener.
        auto selected = selectedPeer();
        peers_ = std::move(records);
        refreshPeers(selected);
        if (blocked) failedPeers_.insert(pin);
        else if (accepted) failedPeers_.erase(pin);
        if (generation_.current(generation) && !accepted && !blocked && lastApprovalAttempt_ == attempt) {
            announce(L"Pairing did not complete. Open a new pairing window to retry.");
        }
        render();
    }

    void MainWindow::syncNetwork()
    {
        auto s = host_->snapshot();
#ifdef TD_HOST_SMOKE
        if (smoke_) {
            link_ = {};
            if (suspended_) host_->apply(Command::offline);
            else {
                host_->apply(Command::online);
                link_.state = LinkState::listening;
                link_.name = L"Fixture";
                link_.ipv4 = L"192.0.2.24";
                link_.ipv6 = L"2001:db8::24";
                link_.port = 5480;
            }
            return;
        }
#endif
        if (!s.profile_ready || s.paused || s.locked || s.stopped || suspended_) {
            retireListener(s.paused || s.locked || suspended_);
            link_ = {};
            pairing_ = {};
            session_ = {};
            if (s.network != touchdroid::receiver::Network::unavailable) host_->apply(Command::offline);
            return;
        }
        if (!listener_) {
            if (retiring_ || profileBusy_ || pairingBusy_) return;
            auto generation = generation_.advance();
            auto queue = DispatcherQueue();
            SessionConfig cfg;
            cfg.implemented_features = touchdroid::receiver::session::feature_all; // Grants still default to 31.
            cfg.initial_smoothing = smoothing_;
            if (!clipboardWorker_) clipboardWorker_ = std::make_shared<touchdroid::receiver::ClipboardWorker>();
            cfg.clipboard_worker = clipboardWorker_;
            cfg.clipboard_backend_factory = [] {
                return std::make_unique<WindowsClipboardBackend>(real_clipboard_os());
            };
            cfg.input_sink_factory = [](std::uint64_t) {
                return std::make_unique<WindowsInputSink>(real_windows_backend());
            };
            listener_ = std::make_shared<Listener>(profile_, [weak = get_weak(), queue, generation] {
                queue.TryEnqueue([weak, generation] {
                    if (auto self = weak.get(); self && !self->exiting_ &&
                        self->generation_.current(generation)) self->render();
                });
            }, std::move(cfg));
        }
        auto previous = link_.generation;
        InputHealth health;
        listener_->snapshot_into(link_, pairing_, session_, health);
        rememberInputHealth(health);
        if (previous != link_.generation) host_->apply(Command::offline);
        if (disconnecting_ && session_.generation != disconnecting_) disconnecting_ = 0;
        if (link_.state == LinkState::listening) {
            host_->apply(Command::online);
            // Worker drives DNS-SD busy autonomously from slot ownership.
            listener_->advertise(link_.generation, 0, false);
        } else {
            host_->apply(link_.state == LinkState::port_in_use || link_.state == LinkState::failed ?
                Command::bind_error : Command::offline);
        }
    }

    void MainWindow::showApproval(bool visible)
    {
        bool wasVisible = ApprovalPanel().Visibility() == Visibility::Visible;
        ApprovalPanel().Visibility(visible ? Visibility::Visible : Visibility::Collapsed);
        ReviewRequest().Visibility(visible && page_ != Page::home ? Visibility::Visible : Visibility::Collapsed);
        if (!visible) {
            ApprovalName().Text(L"");
            ApprovalFingerprint().Text(L"");
        }
        if (visible) {
            bool enabled = !profileBusy_ && !pairingBusy_;
            ApprovePairing().IsEnabled(enabled);
            DenyPairing().IsEnabled(enabled);
            for (auto& box : approvalGrants_) box.IsEnabled(enabled);
        } else if (wasVisible && !exiting_ && page_ == Page::home) {
            if (Pair().IsEnabled()) Pair().Focus(FocusState::Programmatic);
            else Pause().Focus(FocusState::Programmatic);
        }
    }

    void MainWindow::renderPairing()
    {
        auto s = host_->snapshot();
        if (!s.listening() || (!listener_ && !smoke_)) {
            Pair().Content(box_value(L"Open"));
            Pair().IsEnabled(false);
            PairDetail().Text(L"Unavailable");
            PairingPanel().Visibility(Visibility::Collapsed);
            showApproval(false);
            if (!lastQrUri_.empty()) pairing::secure_clear(lastQrUri_.data(), lastQrUri_.size());
            lastQrUri_.clear();
            QrImage().Source(nullptr);
            PinCode().Text(L"");
            lastApprovalAttempt_ = 0;
            return;
        }

        if (pairing_.phase == PairingPhase::open) {
            Pair().IsEnabled(true);
            Pair().Content(box_value(L"Close"));
            wchar_t text[64]{};
            if (pairing_.failures > 0)
                swprintf_s(text, L"%u of %u failed  \u00b7  %d:%02d left",
                           pairing_.failures, pairing::max_failures,
                           pairing_.remaining_seconds / 60, pairing_.remaining_seconds % 60);
            else
                swprintf_s(text, L"%d:%02d left",
                           pairing_.remaining_seconds / 60, pairing_.remaining_seconds % 60);
            PairDetail().Text(text);
            PinCode().Text(formatPin(pairing_.pin));
            if (pairing_.qr_uri != lastQrUri_) {
                if (!lastQrUri_.empty()) pairing::secure_clear(lastQrUri_.data(), lastQrUri_.size());
                lastQrUri_ = pairing_.qr_uri;
                if (pairing_.qr.size > 0) QrImage().Source(qrBitmap(pairing_.qr));
                else QrImage().Source(nullptr);
            }
            PairingPanel().Visibility(Visibility::Visible);
            showApproval(false);
            lastApprovalAttempt_ = 0;
            return;
        }

        if (!lastQrUri_.empty()) pairing::secure_clear(lastQrUri_.data(), lastQrUri_.size());
        lastQrUri_.clear();
        QrImage().Source(nullptr);
        PinCode().Text(L"");
        PairingPanel().Visibility(Visibility::Collapsed);

        if (pairing_.phase == PairingPhase::pending_approval && pairing_.pending) {
            auto const& p = *pairing_.pending;
            Pair().IsEnabled(true);
            Pair().Content(box_value(L"Close"));
            wchar_t timer[48]{};
            swprintf_s(timer, L"Approve within %d s", p.remaining_seconds);
            PairDetail().Text(L"Pending approval");
            ApprovalName().Text(to_hstring(p.label));
            ApprovalFingerprint().Text(pairFingerprint(p.id));
            ApprovalNote().Text(p.existing_grants.has_value()
                ? L"Already paired. Existing permissions are kept unless you change them below."
                : L"Verify this fingerprint matches your phone before approving.");
            ApprovalTimer().Text(timer);
            if (lastApprovalAttempt_ != p.attempt_id) {
                if (allowClick_.value) ApprovePairing().Click(allowClick_);
                if (rejectClick_.value) DenyPairing().Click(rejectClick_);
                auto attempt = p.attempt_id;
                auto generation = generation_.value;
                auto weak = get_weak();
                allowClick_ = ApprovePairing().Click([weak, attempt, generation](auto&&, auto&&) {
                    if (auto self = weak.get(); self && self->generation_.current(generation))
                        self->decidePairing(true, attempt);
                });
                rejectClick_ = DenyPairing().Click([weak, attempt, generation](auto&&, auto&&) {
                    if (auto self = weak.get(); self && self->generation_.current(generation))
                        self->decidePairing(false, attempt);
                });
                lastApprovalAttempt_ = attempt;
                announce(L"Pairing request from " + to_hstring(p.label) + L". Review permissions on Overview.");
                unsigned initial = p.existing_grants.value_or(31u);
                for (unsigned i = 0; i < approvalGrants_.size(); ++i) {
                    approvalGrants_[i].IsChecked((initial & (1u << i)) != 0);
                }
            }
            showApproval(true);
            return;
        }

        lastApprovalAttempt_ = 0;
        Pair().IsEnabled(pairing_.phase != PairingPhase::cooldown);
        showApproval(false);

        if (pairing_.phase == PairingPhase::cooldown) {
            Pair().IsEnabled(false);
            Pair().Content(box_value(L"Open"));
            wchar_t text[48]{};
            swprintf_s(text, L"Cooldown  \u00b7  %d s left", pairing_.cooldown_seconds);
            PairDetail().Text(text);
            return;
        }

        Pair().IsEnabled(true);
        Pair().Content(box_value(L"Open"));
        PairDetail().Text(L"Closed");
    }

    hstring MainWindow::displayedAddress() const
    {
        if (!host_->snapshot().listening()) return {};
        return hstring(link_.address(prefer6_));
    }

    hstring MainWindow::networkReason() const
    {
        using namespace touchdroid::receiver;
        auto s = host_->snapshot();
        if (!s.profile_ready) return profileBusy_ ? L"Checking desktop identity" : L"Local profile unavailable";
        if (s.locked) return L"Windows session locked or unavailable";
        if (s.paused) return L"Resume to allow new connections";
        if (link_.state == LinkState::searching) return L"Checking private networks";
        if (link_.state == LinkState::failed) return L"Network or QUIC setup failed";
        if (s.network == Network::unavailable) return L"No private network available. Connect to a trusted private network.";
        if (s.network == Network::failed) return L"UDP port 5480 is already in use";
        auto network = hstring(link_.name);
        return network + L"  \u00b7  " + displayedAddress() + L"  \u00b7  UDP " +
            to_hstring(link_.port);
    }

    void MainWindow::renderNetwork()
    {
        auto s = host_->snapshot();
        ModeLabel().Text(s.listening() ? L"Private LAN" : L"Offline");
        RetryNetwork().IsEnabled(listener_ && !pairingBusy_);
        RetryNetwork().Visibility(!s.listening() || link_.discovery == Publication::failed
            ? Visibility::Visible : Visibility::Collapsed);
        SwitchIP().Visibility(!link_.ipv4.empty() && !link_.ipv6.empty() ?
                              Visibility::Visible : Visibility::Collapsed);
        SwitchIP().Content(box_value(prefer6_ ? L"Show IPv4" : L"Show IPv6"));
        ListenerDetail().Text(networkReason());
        DiscoveryDetail().Text(
            link_.discovery == Publication::published ? L"Published on this interface" :
            link_.discovery == Publication::pending ? L"Registering local discovery" :
            link_.discovery == Publication::failed ? L"Discovery unavailable. Use the address above." :
            L"Discovery off");
        auto firewall = link_.firewall;
        FirewallStatus().Text(firewall == Firewall::verified ? L"Verified" :
                              firewall == Firewall::blocked ? L"Blocked" : L"Unknown");
        FirewallDetail().Text(!s.listening() ? L"No live listener" :
            firewall == Firewall::verified ? L"Private UDP rule for this app and local subnet" :
            firewall == Firewall::blocked ? L"Windows blocks inbound traffic. Review the private UDP rule." :
            L"Check the private UDP rule in Windows Firewall.");
        OverviewNetwork().Text(MachineName().Text() + L"  \u00b7  " + DiscoveryDetail().Text());
        renderPairing();
        Automation::AutomationProperties::SetName(Pair(), pairing_.phase == PairingPhase::open ||
            pairing_.pending ? L"Close pairing" : L"Open pairing");
        if (pairingBusy_ || profileBusy_) Pair().IsEnabled(false);
    }
}
