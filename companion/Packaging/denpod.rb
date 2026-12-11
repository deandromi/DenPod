cask "denpod" do
  version "0.1.0"
  sha256 "c78d79171a3b5a42e7ff0845bc197979e5bf405d88af587309bced9b86a23a24"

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
