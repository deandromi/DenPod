cask "denpod" do
  version "0.1.1"
  sha256 "a4e7117778e24210d18d67acbc453715fd279494f3878106960b0997d81e35b5"

  url "https://github.com/deandromi/DenPod/releases/download/v0.1.1/DenPod-macOS.dmg"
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
