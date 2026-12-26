cask "denpod" do
  version "0.2.0"
  sha256 "3d701ed9f680d922e681de6583ee2f797b8ee366addce9b09000b957a33b95db"

  url "https://github.com/deandromi/DenPod/releases/download/v0.2.0/DenPod-macOS.dmg"
  name "DenPod"
  desc "Companion app for DenPod custom iPod Classic firmware"
  homepage "https://github.com/deandromi/DenPod"

  depends_on macos: ">= :tahoe"

  app "DenPod.app"

  caveats <<~EOS
    DenPod is ad-hoc signed: there is no Apple Developer ID certificate yet.
    macOS quarantines it after download, so clear the attribute once before
    the first launch:

      xattr -dr com.apple.quarantine /Applications/DenPod.app
  EOS
end
