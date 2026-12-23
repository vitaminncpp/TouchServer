#include "pch.h"
#include "MainWindow.xaml.h"
#include <winrt/Windows.Networking.Connectivity.h>

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace touchdroid::windows;
using Windows::Networking::Connectivity::NetworkInformation;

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
                self->listener_.reset();
                self->link_ = {};
                self->host_->apply(Command::offline);
                self->simulation_ = index != 0;
                if (index == 1) self->host_->apply(Command::online);
                if (index == 3) self->host_->apply(Command::bind_error);
                self->refreshPeers(!index && !self->peers_.empty() ? 1 : 0);
                self->render();
            }
        });
    }

    void MainWindow::stopNetwork()
    {
        if (networkChanged_.value) NetworkInformation::NetworkStatusChanged(networkChanged_);
        networkChanged_ = {};
        listener_.reset();
    }

    void MainWindow::refreshNetwork()
    {
        if (simulation_ || exiting_) return;
        host_->apply(Command::offline);
        if (listener_) listener_->refresh();
        link_ = {};
        render();
    }

    void MainWindow::syncNetwork()
    {
        auto s = host_->snapshot();
        if (simulation_) return;
        if (!s.profile_ready || s.paused || s.locked || s.stopped || suspended_) {
            listener_.reset();
            link_ = {};
            if (s.network != touchdroid::receiver::Network::unavailable) host_->apply(Command::offline);
            return;
        }
        if (!listener_) {
            auto queue = DispatcherQueue();
            listener_ = std::make_unique<Listener>(profile_, [weak = get_weak(), queue] {
                queue.TryEnqueue([weak] {
                    if (auto self = weak.get(); self && !self->exiting_) self->render();
                });
            });
        }
        auto latest = listener_->snapshot();
        if (latest.generation != link_.generation) host_->apply(Command::offline);
        link_ = std::move(latest);
        if (link_.state == LinkState::listening) {
            host_->apply(Command::online);
            auto current = host_->snapshot();
            listener_->advertise(link_.generation, current.pairing_seconds,
                current.controller != touchdroid::receiver::Controller::none);
        } else {
            host_->apply(link_.state == LinkState::port_in_use || link_.state == LinkState::failed ?
                Command::bind_error : Command::offline);
        }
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
    }
}
