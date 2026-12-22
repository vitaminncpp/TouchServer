#include "qrcodegen.hpp"

#include <fcntl.h>
#include <io.h>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

// Synthetic scanner fixtures only. No address or pairing material from the host.
int main(int argc, char** argv) {
    if (argc != 3) return 2;
    const std::string_view address = argv[1], theme = argv[2];
    std::string host;
    if (address == "ipv4") host = "192.168.100.200";
    else if (address == "ipv6") host = "2001:0db8:1234:5678:9abc:def0:1234:5678";
    else if (address == "mixed") host = "2001:0db8:1234:5678:9abc:def0:192.168.100.200";
    else if (address == "link") host = "fe80::1";
    else return 2;
    if (theme != "light" && theme != "dark") return 2;

    std::string uri = "touchdroid://pair/v1?host=";
    for (char ch : host) {
        if (ch == ':') uri += "%3A";
        else uri += ch;
    }
    uri += "&port=65535&id=-vr6-vr6-vr6-vr6-vr6-vr6-vr6-vr6-vr6-vr6-vo"
           "&window=_____________________w&secret=-_v7-_v7-_v7-_v7-_v7-_v7-_v7-_v7-_v7-_v7-_s"
           "&expires=2000000000";

    using qrcodegen::QrCode;
    const auto code = QrCode::encodeText(uri.c_str(), QrCode::Ecc::MEDIUM);
    constexpr int scale = 4, quiet = 4, margin = 3;
    const int side = (code.getSize() + 2 * (quiet + margin)) * scale;
    // Keep the symbol and its quiet zone on white in both themes.
    std::vector<unsigned char> pixels(side * side, theme == "dark" ? 28 : 243);
    for (int y = margin * scale; y < side - margin * scale; ++y) {
        for (int x = margin * scale; x < side - margin * scale; ++x) {
            pixels[y * side + x] = code.getModule(x / scale - margin - quiet,
                                                 y / scale - margin - quiet) ? 0 : 255;
        }
    }
    if (_setmode(_fileno(stdout), _O_BINARY) == -1) return 1;
    return std::fwrite(pixels.data(), 1, pixels.size(), stdout) == pixels.size() ? 0 : 1;
}
