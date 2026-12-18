cask "denpod" do
  version "0.1.2"
  sha256 "feb0dfb51d6e86691f2c0dab2d5ca6aaf4acd4235c4ffe5d2cc72012159e8296"

  url "https://github.com/deandromi/DenPod/releases/download/v0.1.2/DenPod-macOS.dmg"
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
