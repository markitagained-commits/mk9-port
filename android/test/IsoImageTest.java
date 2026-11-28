// android-port (2026-11-28): CI test of the setup screen's extractor (IsoImage, XexInfo) on the synthetic image of
// tools/make_test_iso.py, on the host JVM. java IsoImageTest out/test.iso
import com.markita.mk9.*;

public class IsoImageTest {
    public static void main(String[] args) throws Exception {
        TestAccess.run(args[0]);
        System.out.println("IsoImageTest: OK");
    }
}
