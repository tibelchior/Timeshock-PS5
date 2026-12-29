// Windows path <-> host path mapping.
//
//   C:\Dirt3\...   -> the game folder (also the initial current directory)
//   C:\...         -> <data dir>/C/...  (saves, settings, user profile)
//
// Lookups are case-insensitive so the game works on case-sensitive file
// systems (iOS). Paths the game sees use backslashes and a drive letter.
#pragma once

#include <string>
#include <vector>

namespace vfs {

constexpr const char* kInstallDir = "C:\\TS";

void set_data_dir(const std::string& d);
std::string data_dir();
// Redirect only the game's savegame tree; settings remain in data_dir().
void set_save_dir(const std::string& d);
std::string save_dir();
bool is_data_path(const std::string& host);

// Absolute, normalised Windows path ("C:\a\b") from an absolute or relative one.
std::string full_path(const std::string& win);
// Host path for a Windows path; existing components resolved case-insensitively.
std::string host_path(const std::string& win);
// Serves host_file in place of a game-folder file ("system/states.bin"), so
// patched copies never touch the game folder.
void set_override(const std::string& install_relative, const std::string& host_file);
// Write overlay for the install folder (read only on the console): a file the game writes under C:\I76 (options
// I76PLYR.DEF, savegame.dir, bookmarks) goes to <data dir>/install/<lower-case path>, and host_path() serves that copy
// from then on. writable_path() returns the overlay path for a write, copying the original first when there is one.
std::string writable_path(const std::string& win);
// Directory listing of a host directory, plus its overlay entries when it is inside the game folder.
std::vector<std::string> list_dir(const std::string& host_dir);
// Host path of an entry of list_dir(host_dir): the overlay copy when there is one.
std::string entry_path(const std::string& host_dir, const std::string& name);
// Notifies the case cache that a directory's contents changed.
void invalidate(const std::string& host_dir);

std::string cwd();
bool set_cwd(const std::string& win);

}  // namespace vfs
