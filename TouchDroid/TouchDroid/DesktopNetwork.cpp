#include "pch.h"
#include "MainWindow.xaml.h"
#include <touchdroid/windows_input.hpp>
#include <touchdroid/windows_clipboard.hpp>
#include <robuffer.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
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
        NetworkChoice().SelectionChanged([weak](auto&&, auto&&) {
            if (auto self = weak.get(); self && !self->exiting_ && !self->rendering_) {
                int index = self->NetworkChoice().SelectedIndex();
                if (index < 0 || index > 3) return;
                self->retireListener(false);
                self->link_ = {};
                self->pairing_ = {};
                self->session_ = {};
                self->lastApprovalAttempt_ = 0;
                if (!self->lastQrUri_.empty()) pairing::secure_clear(self->lastQrUri_.data(), self->lastQrUri_.size());
                self->lastQrUri_.clear();
                self->host_->apply(Command::offline);
                self->simulation_ = index != 0;
                if (index == 1) self->host_->apply(Command::online);
                if (index == 3) self->host_->apply(Command::bind_error);
                self->refreshPeers(!index && !self->peers_.empty() ? 1 : 0);
                self->render();
            }
        });
        ApprovePairing().Click([weak](auto&&, auto&&) {
            if (auto self = weak.get(); self && !self->exiting_) self->decidePairing(true);
        });
        DenyPairing().Click([weak](auto&&, auto&&) {
            if (auto self = weak.get(); self && !self->exiting_) self->decidePairing(false);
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

    void MainWindow::retireListener(bool paused)
    {
        if (!listener_) return;
        namespace sess = touchdroid::receiver::session;
        rememberInputHealth(listener_->stop_and_collect(paused ? sess::close_paused : sess::close_normal));
        listener_.reset();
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
        if (simulation_ || exiting_) return;
        host_->apply(Command::offline);
        if (listener_) listener_->refresh();
        link_ = {};
        pairing_ = {};
        session_ = {};
        render();
    }

    void MainWindow::toggleLivePairing()
    {
        if (simulation_ || exiting_ || !listener_) return;
        if (pairing_.phase == PairingPhase::open || pairing_.phase == PairingPhase::pending_approval)
            listener_->close_pairing();
        else if (pairing_.phase == PairingPhase::closed)
            listener_->open_pairing();
        pairing_ = listener_->pairing_snapshot();
        render();
    }

    void MainWindow::decidePairing(bool approve)
    {
        if (simulation_ || exiting_ || !listener_ || !pairing_.pending) return;
        auto attempt_id = pairing_.pending->attempt_id;
        if (!approve) {
            listener_->deny_pairing(attempt_id);
        } else {
            unsigned mask = 0;
            for (unsigned i = 0; i < approvalGrants_.size(); ++i) {
                if (approvalGrants_[i].IsChecked() && approvalGrants_[i].IsChecked().Value())
                    mask |= (1u << i);
            }
            if (listener_->approve_pairing(attempt_id, mask) && profile_ && profile_->ready()) {
                peers_ = profile_->peers_snapshot();
                refreshPeers(peers_.empty() ? 0 : 1);
            }
        }
        pairing_ = listener_->pairing_snapshot();
        session_ = listener_->session_snapshot();
        render();
    }

    void MainWindow::syncNetwork()
    {
        auto s = host_->snapshot();
        if (simulation_) {
            session_ = {};
            return;
        }
        if (!s.profile_ready || s.paused || s.locked || s.stopped || suspended_) {
            retireListener(s.paused || s.locked || suspended_);
            link_ = {};
            pairing_ = {};
            session_ = {};
            if (s.network != touchdroid::receiver::Network::unavailable) host_->apply(Command::offline);
            return;
        }
        if (!listener_) {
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
            listener_ = std::make_unique<Listener>(profile_, [weak = get_weak(), queue] {
                queue.TryEnqueue([weak] {
                    if (auto self = weak.get(); self && !self->exiting_) self->render();
                });
            }, std::move(cfg));
        }
        auto latest = listener_->snapshot();
        rememberInputHealth(listener_->input_health());
        if (latest.generation != link_.generation) host_->apply(Command::offline);
        link_ = std::move(latest);
        pairing_ = listener_->pairing_snapshot();
        session_ = listener_->session_snapshot();
        if (link_.state == LinkState::listening) {
            host_->apply(Command::online);
            // Worker drives DNS-SD busy autonomously from slot ownership.
            listener_->advertise(link_.generation, 0, false);
        } else {
            host_->apply(link_.state == LinkState::port_in_use || link_.state == LinkState::failed ?
                Command::bind_error : Command::offline);
        }
    }

    void MainWindow::renderPairing()
    {
        auto s = host_->snapshot();
        if (simulation_ || !s.listening()) {
            PairingPanel().Visibility(Visibility::Collapsed);
            ApprovalPanel().Visibility(Visibility::Collapsed);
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
            ApprovalPanel().Visibility(Visibility::Collapsed);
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
                lastApprovalAttempt_ = p.attempt_id;
                unsigned initial = p.existing_grants.value_or(31u);
                for (unsigned i = 0; i < approvalGrants_.size(); ++i) {
                    approvalGrants_[i].IsChecked((initial & (1u << i)) != 0);
                }
            }
            ApprovalPanel().Visibility(Visibility::Visible);
            return;
        }

        lastApprovalAttempt_ = 0;
        ApprovalPanel().Visibility(Visibility::Collapsed);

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
        return simulation_ ? hstring(L"192.0.2.24") : hstring(link_.address(prefer6_));
    }

    hstring MainWindow::networkReason() const
    {
        using namespace touchdroid::receiver;
        auto s = host_->snapshot();
        if (!s.profile_ready) return profileBusy_ ? L"Checking desktop identity" : L"Local profile unavailable";
        if (s.locked) return L"Windows session locked or unavailable";
        if (s.paused) return L"Resume to allow new connections";
        if (!simulation_ && link_.state == LinkState::searching) return L"Checking private networks";
        if (!simulation_ && link_.state == LinkState::failed) return L"Network or QUIC setup failed";
        if (s.network == Network::unavailable) return L"No private network available";
        if (s.network == Network::failed) return L"UDP port 5480 is already in use";
        auto network = simulation_ ? hstring(L"Sample Wi-Fi") : hstring(link_.name);
        return network + L"  \u00b7  " + displayedAddress() + L"  \u00b7  UDP " +
            to_hstring(simulation_ ? 5480u : link_.port);
    }

    void MainWindow::renderNetwork()
    {
        auto s = host_->snapshot();
        ModeLabel().Text(simulation_ ? L"Simulation" : L"Private LAN");
        NetworkChoice().SelectedIndex(simulation_ ? 1 + static_cast<int>(s.network) : 0);
        NetworkDetail().Text(simulation_ ? L"Simulation closes all live listeners." : L"Private Ethernet and Wi-Fi only");
        SimulatedResponse().Visibility(simulation_ ? Visibility::Visible : Visibility::Collapsed);
        SwitchIP().Visibility(!link_.ipv4.empty() && !link_.ipv6.empty() ?
                              Visibility::Visible : Visibility::Collapsed);
        SwitchIP().Content(box_value(prefer6_ ? L"Show IPv4" : L"Show IPv6"));
        ListenerDetail().Text(networkReason());
        DiscoveryDetail().Text(simulation_ ? L"Discovery off in simulation" :
            link_.discovery == Publication::published ? L"Published on this interface" :
            link_.discovery == Publication::pending ? L"Registering local discovery" :
            link_.discovery == Publication::failed ? L"Discovery unavailable. Use the address above." :
            L"Discovery off");
        auto firewall = link_.firewall;
        FirewallStatus().Text(firewall == Firewall::verified ? L"Verified" :
                              firewall == Firewall::blocked ? L"Blocked" : L"Unknown");
        FirewallDetail().Text(simulation_ || !s.listening() ? L"No live listener" :
            firewall == Firewall::verified ? L"Private UDP rule for this app and local subnet" :
            firewall == Firewall::blocked ? L"Windows blocks inbound traffic" :
            L"Could not verify a matching private UDP rule");
        renderPairing();
    }
}
