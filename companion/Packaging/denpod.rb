cask "denpod" do
  version "0.1.0"
  sha256 "e74fd58cc970d28cd5878b4acd04484fa3ce18f67cf4c484bd1909c2072cba84"

  url "https://github.com/deandromi/DenPod/releases/download/preview/ShedPod-macOS.dmg"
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
