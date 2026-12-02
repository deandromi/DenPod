cask "denpod" do
  version "0.1.0"
  sha256 :no_check

  url "https://denpod.org/downloads/DenPod-#{version}.dmg"
  name "DenPod"
  desc "Companion app for DenPod custom iPod Classic firmware"
  homepage "https://denpod.org"

  depends_on macos: ">= :tahoe"

  app "DenPod.app"
end
