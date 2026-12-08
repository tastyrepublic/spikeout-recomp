# The iPad version

The owner's plan (2026-11-30, 2026-12-08): iPad first, built and signed by GitHub Actions, tested through
TestFlight.

## What it is

- **The app:** `spikeout-interp` (CMake), which is the window (`tools/spikeout.cpp`) with the interpreter
  (`src/interp`). iOS allows no JIT, and the download must carry no code made from the ROM. The game is read from
  the player's own ROM set at each start, which takes a second or two; nothing is kept. On a desktop the same target
  builds a normal window, so the interpreter and the touch controls can be tried there.
- **Drawing:** SDL's GPU API on Metal. The shaders come from SPIR-V through SPIRV-Cross with `--msl-ios`. The shader
  compilers run on the Mac at build time (Homebrew's `glslang` and `spirv-cross`), since the iOS build is a
  cross-build.
- **The ROM set:** "Choose the zip file" opens the Files app's picker (`tools/ios_files.mm`; SDL has no file dialog
  on iOS). The zip is copied into the app's Documents folder, which the Files app shows as On My iPad > Spikeout.
  The usual CRC check follows.
- **Touch controls** (`tools/touch_controls.hpp`, drawn by `ui::Menu::set_touch`):
  - a floating stick, wherever the left thumb goes down on the left half;
  - Beat, Charge, Shift and Jump in one gently curved row on the right;
  - Coin and Start small between the thumbs;
  - the menu's button at the top right: the owner's choice "B", an orange ring with two bars.

  All of them sit in the screen's safe area and are see-through. Controls > Touch controls offers Auto (the
  default on iOS: hidden while a controller is connected), Always and Hidden. The menu's button stays on an iPad
  whatever the setting. A computer's default is Hidden. With the menu open, touches are the menu's (as clicks).
- **The window:** full screen, landscape only, the home bar hidden until swiped (`SDL_HINT_IOS_HIDE_HOME_INDICATOR`).
- **Not yet:**
  - the internet lobby, which needs libcurl and a TLS library built for iOS. LAN play is built in, but finding LAN
    games needs Apple's multicast entitlement, which has to be requested;
  - the in-game update (TestFlight and the App Store update the app);
  - signing and TestFlight;
  - an iPhone layout.

## Building it

GitHub Actions, `.github/workflows/ios.yml`, on a macOS runner: an unsigned `Spikeout-unsigned.ipa` kept as the run's
artifact. By hand, on a Mac with Xcode:

```
brew install glslang spirv-cross
cmake -S . -B build-ios -G Xcode -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_DEPLOYMENT_TARGET=16.4 \
      -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_DISABLE_FIND_PACKAGE_SDL3=ON
cmake --build build-ios --config Release --target spikeout-interp -- CODE_SIGNING_ALLOWED=NO
```

Or open `build-ios/spikeout-recomp.xcodeproj` in Xcode, pick your team (or set `-DSPIKEOUT_TEAM_ID=...`) and run it
on an iPad. CMake options: `SPIKEOUT_BUNDLE_ID` (default `io.github.tastyrepublic.spikeout`), `SPIKEOUT_TEAM_ID`, and
`SPIKEOUT_IOS_BUILD` (the build number; each TestFlight upload needs a higher one, and CI uses its run number).

## Signing and TestFlight (next)

The owner adds these as GitHub secrets:
- the distribution certificate (.p12, base64) and its password;
- an App Store Connect API key (key ID, issuer ID, the .p8);
- the app's record in App Store Connect with its bundle ID.

The workflow then imports the certificate into a temporary keychain, builds with the team's profile, makes the .ipa
with `xcodebuild -exportArchive`, and uploads it to TestFlight. The App Store's icon may have no transparency: the
1024 icon may need a flattened copy.
