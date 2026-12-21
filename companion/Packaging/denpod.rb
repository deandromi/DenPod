cask "denpod" do
  version "0.1.2.2"
  sha256 "be35cb290d418af62736699c45fe77e9f6ef7ed5c3bcdc65346c6da1162beec8"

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
