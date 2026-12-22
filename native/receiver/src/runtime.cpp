#include <touchdroid/runtime.hpp>
#include <stdexcept>
#include <utility>

namespace touchdroid::receiver {
Runtime::Runtime(Services services, std::unique_ptr<transport::Peer> peer,
                 std::unique_ptr<Input> input, std::unique_ptr<Clipboard> clipboard)
    : services_(services), peer_(std::move(peer)), input_(std::move(input)),
      clipboard_(std::move(clipboard)) {
    if (!peer_ || !input_ || !clipboard_) {
        throw std::invalid_argument("Missing receiver adapter");
    }
}

Runtime::~Runtime() {
    stop();
}

void Runtime::stop() noexcept {
    if (!peer_) {
        return;
    }
    // Mark stopped before any adapter callback can re-enter stop().
    auto peer = std::move(peer_);
    clipboard_->cancel();
    input_->release_owned();
    peer->close();
    clipboard_.reset();
    input_.reset();
}
} // namespace touchdroid::receiver
