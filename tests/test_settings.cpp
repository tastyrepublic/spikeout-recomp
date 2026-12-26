// settings.ini: a new version's hotkey never takes a key the player gave another (tools/settings.hpp).
#include "../tools/settings.hpp"
#include "test.hpp"

#include <filesystem>
#include <fstream>
#include <string>

namespace {

using tools::Hotkey;

tools::Settings read(const std::string& ini) {
    const auto file = std::filesystem::temp_directory_path() / "spikeout-test-settings.ini";
    std::ofstream(file) << ini;
    const tools::Settings s = tools::load_settings(file.string());
    std::filesystem::remove(file);
    return s;
}
int key(const tools::Settings& s, Hotkey h) { return s.hotkey_keys[static_cast<std::size_t>(h)]; }

} // namespace

TEST_CASE("settings: a hotkey a new version adds never takes the player's key") {
    CHECK_EQ(key(read(""), Hotkey::Friends), static_cast<int>(SDL_SCANCODE_F3));
    for (const std::size_t h : {std::size_t{0}, std::size_t{1}, std::size_t{2}, std::size_t{3}}) { // (a file from before the friends list)
        const auto s = read("hotkey_" + std::string(tools::kHotkeyKeys[h]) + " = " + std::to_string(SDL_SCANCODE_F3) + "\n");
        CHECK_EQ(s.hotkey_keys[h], static_cast<int>(SDL_SCANCODE_F3));
        CHECK_EQ(key(s, Hotkey::Friends), 0);
    }
    // (the other way round, and one key given to two: the first keeps it)
    const auto other = read("hotkey_friends = " + std::to_string(tools::kDefaultHotkeys[0]) + "\n");
    CHECK_EQ(key(other, Hotkey::Friends), tools::kDefaultHotkeys[0]);
    CHECK_EQ(other.hotkey_keys[0], 0);
    const std::string f3 = std::to_string(SDL_SCANCODE_F3);
    const auto two = read("hotkey_" + std::string(tools::kHotkeyKeys[0]) + " = " + f3 + "\nhotkey_" + tools::kHotkeyKeys[1] + " = " + f3 + "\n");
    CHECK(two.hotkey_keys[0] == SDL_SCANCODE_F3 && two.hotkey_keys[1] == 0);
}
