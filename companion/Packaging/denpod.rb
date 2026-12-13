cask "denpod" do
  version "0.1.0"
  sha256 "fa7bc8902fea7ea46d7b22965d16a7faf3d9cc57f385427881754bd2fc94cb12"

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
