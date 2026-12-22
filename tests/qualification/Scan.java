import com.google.zxing.BinaryBitmap;
import com.google.zxing.PlanarYUVLuminanceSource;
import com.google.zxing.common.HybridBinarizer;
import com.google.zxing.qrcode.QRCodeReader;
import java.awt.image.BufferedImage;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;
import java.util.Base64;
import javax.imageio.ImageIO;

class Scan {
    private static String fixture(int count, int value) {
        byte[] bytes = new byte[count];
        Arrays.fill(bytes, (byte) value);
        return Base64.getUrlEncoder().withoutPadding().encodeToString(bytes);
    }

    private static void check(boolean ok, String stage) {
        if (!ok) throw new AssertionError(stage);
    }

    public static void main(String[] args) throws Exception {
        String address = args[1], theme = args[2];
        String expectedHost = switch (address) {
            case "ipv4" -> "192.168.100.200";
            case "ipv6" -> "2001%3A0db8%3A1234%3A5678%3A9abc%3Adef0%3A1234%3A5678";
            case "mixed" -> "2001%3A0db8%3A1234%3A5678%3A9abc%3Adef0%3A192.168.100.200";
            case "link" -> "fe80%3A%3A1";
            default -> throw new IllegalArgumentException();
        };
        String expected = "touchdroid://pair/v1?host=" + expectedHost +
            "&port=65535&id=" + fixture(32, 250) + "&window=" + fixture(16, 255) +
            "&secret=" + fixture(32, 251) + "&expires=2000000000";

        Process renderer = new ProcessBuilder(args[0], address, theme).start();
        byte[] gray;
        try (var stream = renderer.getInputStream()) {
            gray = stream.readAllBytes();
        }
        int side = (int) Math.sqrt(gray.length);
        check(renderer.waitFor() == 0 && side > 56 && side * side == gray.length, "render");
        check((gray[0] & 255) == (theme.equals("dark") ? 28 : 243), "surround");
        for (int y = 12; y < side - 12; ++y) {
            for (int x = 12; x < side - 12; ++x) {
                if (x < 28 || y < 28 || x >= side - 28 || y >= side - 28)
                    check((gray[y * side + x] & 255) == 255, "quiet zone");
            }
        }

        var source = new PlanarYUVLuminanceSource(gray, side, side, 0, 0, side, side, false);
        var decoded = new QRCodeReader().decode(new BinaryBitmap(new HybridBinarizer(source)));
        check(expected.equals(decoded.getText()), "URI mismatch");

        // Optional lossless test cards for a later physical offline scan.
        if (args.length == 4) {
            Path folder = Files.createDirectories(Path.of(args[3]));
            var image = new BufferedImage(side, side, BufferedImage.TYPE_BYTE_GRAY);
            image.getRaster().setDataElements(0, 0, side, side, gray);
            check(ImageIO.write(image, "png", folder.resolve(address + "-" + theme + ".png").toFile()),
                  "save test card");
        }
        System.out.printf("%s %s: %d ASCII bytes, %d px%n", address, theme, expected.length(), side);
    }
}
