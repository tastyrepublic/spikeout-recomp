// iOS / iPadOS: the Files app's picker for the ROM set (SDL has no file dialog there). The zip chosen is copied into
// the app's Documents folder (shown in the Files app as On My iPad > ReSpike, where it can also be put by hand) and
// that copy's path given, as SDL_ShowOpenFileDialog gives one elsewhere. tools/ios_files.mm.
#pragma once

#include <SDL3/SDL.h>

#include <string>

namespace tools::ios {

// The picker over the window; `answer` is called once on the main thread, as SDL's dialogs call theirs: with the
// copy's path, or with no file (cancelled, or the copy failed: SDL_GetError says why).
void pick_zip(SDL_DialogFileCallback answer, void* user, SDL_Window* window);

// The app's Documents folder, ending in a separator.
std::string documents_folder();

// A monitor is connected and the system has given the app its screen to draw on (a scene of its own, in the
// foreground): tools/external_screen.hpp makes the game's window there.
bool monitor_ready();
// The keyboard's and text input's window is this one (a window made on a monitor takes them as it's shown).
void keep_keys(SDL_Window* window);

} // namespace tools::ios
