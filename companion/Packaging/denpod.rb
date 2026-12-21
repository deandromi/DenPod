cask "denpod" do
  version "0.1.2.1"
  sha256 "02205230c9f4a7fe4631057c0b15cb8495d9effe3d1e9dafcca4455914929322"

  url "https://github.com/deandromi/DenPod/releases/download/v0.1.2-fix.1/DenPod-macOS.dmg"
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
