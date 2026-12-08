// iOS / iPadOS: the Files app's picker for the ROM set (SDL has no file dialog there). The zip chosen is copied into
// the app's Documents folder (shown in the Files app as On My iPad > Spikeout, where it can also be put by hand) and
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

} // namespace tools::ios
