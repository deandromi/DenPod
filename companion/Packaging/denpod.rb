cask "denpod" do
  version "0.1.0"
  sha256 "811d02ee5bb82d3e87f82b192e4a807a5892a180a8a39f191162accfde06d6cc"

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
