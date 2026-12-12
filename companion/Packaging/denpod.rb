cask "denpod" do
  version "0.1.0"
  sha256 "1efb647b04c6ad14d2b3cb54d19eb6139b9a54e5de2a5aa1301b072da546c91c"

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
