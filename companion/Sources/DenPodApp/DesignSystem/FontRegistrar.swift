// DenPod companion — §5.2's two families, registered from the bundle.
//
// Playfair Display and IBM Plex Sans are not system fonts. `DenPodTheme` asks
// `NSFont` whether a face exists and falls back to the system's serif or sans
// when it does not — which is the right behaviour for a missing licence, but a
// silent one when the files are present in the bundle and CoreText has not been
// told about them. This is the one place that tells CoreText where they are.
//
// The fonts ship in `Contents/Resources/Fonts`, the directory `Info.plist`
// names with `ATSApplicationFontsPath`. That directory does not exist under
// `swift test`, where `Bundle.main` is the test runner rather than an app; a
// missing directory is the normal case there, not a failure, so the function
// returns quietly and the theme's fallback takes over.

import CoreText
import Foundation

public enum FontRegistrar {
    /// Registration is process-wide and `CTFontManagerRegisterFontsForURL`
    /// refuses a file that is already registered, so the second call must not
    /// walk the directory at all. `DenPodApp.init()` is the only caller today;
    /// the guard is here because a second `App` in a test process is not.
    @MainActor private static var didRegister = false

    /// Registers every `.ttf` and `.otf` the bundle carries in `Fonts`.
    ///
    /// Failures are deliberately not surfaced: a font that cannot be registered
    /// leaves the theme on its documented fallback, and an app that will not
    /// launch because an optional face was rejected is worse than one that
    /// launches in the system's own type.
    @MainActor
    public static func registerBundledFonts() {
        guard !didRegister else { return }
        didRegister = true

        guard let fontsURL = Bundle.main.resourceURL?
            .appendingPathComponent("Fonts", isDirectory: true),
            FileManager.default.fileExists(atPath: fontsURL.path)
        else {
            return
        }

        let files = (try? FileManager.default.contentsOfDirectory(
            at: fontsURL,
            includingPropertiesForKeys: nil,
            options: [.skipsHiddenFiles]
        )) ?? []

        // A stable order keeps the registration log reproducible when two
        // machines are compared; CoreText itself does not care about order.
        for url in files.sorted(by: { $0.lastPathComponent < $1.lastPathComponent }) {
            let ext = url.pathExtension.lowercased()
            guard ext == "ttf" || ext == "otf" else { continue }
            _ = CTFontManagerRegisterFontsForURL(url as CFURL, .process, nil)
        }
    }
}
