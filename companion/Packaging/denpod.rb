cask "denpod" do
  version "0.1.0"
  sha256 "1e5d337d757c1b8fbb5c2cddb8d50a7761a0dc96e947876fceb4224bfca75b09"

  url "https://github.com/deandromi/DenPod/releases/download/v0.1.0/DenPod-macOS.dmg"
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
