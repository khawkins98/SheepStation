# Homebrew Cask template for SheepStation (macOS Apple Silicon).
#
# Design inspiration: Homebrew/homebrew-cask, VirtualBuddy (BSD-2-Clause),
# OpenEmu (BSD-3-Clause). Original recipe for SheepStation (GPL-2.0-or-later).
#
# NOTE (M3-4 release gate): `version`, `sha256`, and the release tag URL below
# use placeholders until M3-4 publishes Developer ID signed and notarized
# arm64 DMG releases on GitHub.

cask "sheepstation" do
  arch arm: "arm64"

  version "1.0.0"
  # Placeholder pending M3-4 Developer ID notarised DMG release checksum.
  sha256 "0000000000000000000000000000000000000000000000000000000000000000"

  url "https://github.com/khawkins98/sheepstation/releases/download/v#{version}/SheepStation_#{version}_aarch64.dmg"
  name "SheepStation"
  desc "Classic Mac OS 9.2.2 emulator and virtual machine manager for Apple Silicon"
  homepage "https://github.com/khawkins98/sheepstation"

  depends_on macos: ">= :sonoma"

  app "SheepStation.app"

  zap trash: [
    "~/Library/Application Support/SheepStation",
    "~/Library/Caches/SheepStation",
    "~/Library/Caches/com.allaboutken.sheepstation",
    "~/Library/Preferences/com.allaboutken.sheepstation.plist",
    "~/Library/Saved Application State/com.allaboutken.sheepstation.savedState",
    "~/Library/WebKit/com.allaboutken.sheepstation",
    "~/Documents/SheepStation Prints",
  ]
end
