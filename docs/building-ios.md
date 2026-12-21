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
  on iOS). The zip is copied into the app's Documents folder, which the Files app shows as On My iPad > ReSpike.
  The usual CRC check follows.
- **Touch controls** (`tools/touch_controls.hpp`, drawn by `ui::Menu::set_touch`):
  - a floating stick, wherever the left thumb goes down on the left half;
  - Shift, Beat, Charge and Jump (left to right) in one gently curved row on the right;
  - Coin and Start small between the thumbs;
  - the menu's button at the top right: the owner's choice "B", an orange ring with two bars.

  All of them sit in the screen's safe area and are see-through. Controls > Touch controls offers Auto (the
  default on iOS: hidden while a controller is connected), Always and Hidden. The menu's button stays on an iPad
  whatever the setting. A computer's default is Hidden. With the menu open, touches are the menu's (as clicks).
- **The window:** full screen, landscape only, the home bar hidden until swiped (`SDL_HINT_IOS_HIDE_HOME_INDICATOR`).
- **An external monitor or TV** (`tools/external_screen.hpp`; the owner's choices, 2026-12-13): the game moves to it by
  itself, full screen in the monitor's own shape and size, and back as it's unplugged; the game goes on meanwhile.
  - The iPad then shows its own page (`ui::Menu::set_pad`): the touch controls as metal buttons on the owner's
    "B, fire glow" plate (`assets/ui/pad-*.png`, made by `assets/ui/pad-art.html`), where the player arranged them.
    With a controller the plate is nearly black and only the menu's button is left.
  - The menu is on both, tapped on the iPad. The rest (frame rate, seats, notices) is on the monitor.
  - Menu > Display > Monitor: Game, or Mirror (the system's own mirroring of the iPad's screen, as before). The
    picture shape on the monitor is kept apart from the iPad's (`external_shape`, the monitor's shape at first).
  - The start's screens (the ROM set's, loading) stay on the iPad, mirrored, until the game runs.
  - Two windows, one GPU device: `gpu::Device::show_on` moves the game's drawing, `gpu::Presenter::draw_own` draws the
    iPad's page after a picture of the game's, only when it changed, never waiting for the iPad's display.
  - On a computer: `SPIKEOUT_TEST_MONITOR=FRAME[,FRAME...]` opens a second window as the monitor at the first frame,
    closes it at the next, and so on.
  - Not known yet: whether iPadOS gives the app the monitor with Stage Manager's extended desktop on. Without it the
    app stays on the iPad.
  - SDL 3.4.20 or newer is needed: older ones took the monitor for a new launch, ran the app a second time inside
    itself and crashed (found on build 18, 2026-12-13).
- **The internet lobby:** curl built on mbedTLS 3.6 (CMake `SPIKEOUT_CURL_MBEDTLS`, on for iOS: curl 8.15 has no
  Apple TLS left), trusting the app's own list of authorities (`assets/certs/cacert.pem`, Mozilla's as curl
  publishes it at https://curl.se/ca/cacert.pem; iOS gives apps no file of them). Refresh it now and then. Tried on
  Windows with the same option (2026-12-08): GitHub and the lobby reached, a connection without the list refused.
  The update check is off on iOS.
- **Linked games are by Arcade link only for now** (the owner, 2026-12-21; `arcade_link_only()` in tools/spikeout.cpp):
  players reported that online play, every cabinet run on each device, can't hold full speed even on an M4. Join a game,
  Host a game and so watching are not in the menu. Rooms are on the internet (listed) unless changed: an iPad's rooms
  on its own network are heard by others (measured 2026-12-13), but an iPad hearing them is untested. On a computer: `SPIKEOUT_TEST_ARCADE_ONLY=1` shows the menu this way.
- **Not yet:**
  - finding LAN games for sure (untested; Apple refused the entitlement, 2026-12-12): it needs Apple's multicast entitlement (`com.apple.developer.networking.multicast`), asked
    for on Apple's site (https://developer.apple.com/contact/request/networking-multicast) and, once granted, added
    to the app's identifier, its profile and an entitlements file;
  - the in-game update (TestFlight and the App Store update the app);
  - a first run on a real iPad (with the signing secrets, or Xcode with the owner's team);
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

## Signing and TestFlight

The owner's choice (2026-12-08): TestFlight with internal testers only (the team's own people, up to 100), so no
Beta App Review. Since 2026-12-11 the builds can go to outside testers too (the group "Open Test"), each version first sent by
the owner to Beta App Review in App Store Connect; a build reaches nobody outside by itself. With the six secrets below, every push to `main` or an `ios-*` branch, and every run started by
hand, is archived, signed and uploaded to TestFlight. Its build number is the run's number. Pull requests (and runs
without the secrets) still make the unsigned .ipa.

How it signs: the app target alone is signed by hand (CMake `SPIKEOUT_IOS_PROFILE`: Manual, "Apple Distribution",
the profile's name), and the static libraries aren't signed. `xcodebuild -exportArchive` then uploads with the API
key (`destination upload`). The team and the bundle ID are read from the profile. `ITSAppUsesNonExemptEncryption`
false in Info.plist answers the export-compliance question. The icon is `assets/icon/icon-ios.png`, `icon.png` on
the plate's grey with no alpha channel, since the App Store refuses transparency.

### What the owner does once (a Mac makes the certificate easiest)

1. **The App ID.** developer.apple.com > Certificates, IDs & Profiles > Identifiers > +: App IDs, App. Use an
   explicit bundle ID, `io.github.tastyrepublic.spikeout`, with no capabilities needed.
2. **The distribution certificate.** On the Mac, Keychain Access > Certificate Assistant > Request a Certificate
   From a Certificate Authority: your email, "Saved to disk". Then Certificates > +: **Apple Distribution**, upload
   that request, and download the .cer. Double-click it to add it to Keychain. In Keychain Access > My Certificates,
   right-click "Apple Distribution: ..." > Export, as a .p12 with a password.
3. **The profile.** Profiles > +: Distribution, **App Store Connect**. Pick the App ID, then the certificate, and
   give it a name (for example "Spikeout App Store"). Download the .mobileprovision.
4. **The app's record.** appstoreconnect.apple.com > Apps > + New App: iOS, a name (the store's; it must be free on
   the App Store, the owner's: ReSpike, as on the home screen, Info.plist.in), English, the bundle ID from step 1, any SKU (for example
   `spikeout-recomp`).
5. **The API key.** App Store Connect > Users and Access > Integrations > App Store Connect API > Team Keys > +, role
   **App Manager**. Note its Key ID and the Issuer ID above the list, and download the .p8. It can be downloaded
   only once.
6. **The testers.** The app > TestFlight > Internal Testing > +: a group, with yourself in it (and anyone of the
   team).
7. **The secrets.** github.com/tastyrepublic/spikeout-recomp > Settings > Secrets and variables > Actions > New
   repository secret, six of them. On a Mac, `base64 -i FILE | pbcopy` copies a file as base64.
   - `IOS_DIST_CERT_P12`: the .p12 as base64
   - `IOS_DIST_CERT_PASSWORD`: its password
   - `IOS_PROFILE`: the .mobileprovision as base64
   - `ASC_KEY_ID`: the key's ID
   - `ASC_ISSUER_ID`: the issuer ID
   - `ASC_KEY_P8`: the .p8 file's text, as it is (`-----BEGIN PRIVATE KEY-----` and all)
8. **Run it.** Actions > iOS > Run workflow (or push). After Apple's processing (minutes to half an hour), the
   build shows in the TestFlight app on the iPad, signed in with the same Apple ID.

The certificate and the profile last a year. When they run out, make new ones (steps 2-3) and replace those
secrets.
