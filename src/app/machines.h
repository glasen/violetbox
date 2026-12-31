// SPDX-License-Identifier: GPL-2.0-or-later
// The machines of the window's list. Each is a settings file, NAME.ini, in the
// user's machines folder; its disk and NVRAM lie where the settings say.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "app/settings.h"

namespace vb::app {

std::string machine_file(const std::string& name);  // its settings file, whether there is one or not
bool machine_exists(const std::string& name);
std::vector<std::string> machine_names();  // sorted
bool check_machine_name(const std::string& name, std::string& error);  // it can be a file's name
std::string free_machine_name(const std::string& wanted);              // with a number added if it is taken

// Adds a machine with these settings; false (with `error`) if there is one of
// that name. create_machine also makes its files: a blank disk, unless
// `disk_bytes` is 0, and a blank NVRAM if the settings name none.
bool add_machine(const std::string& name, const Settings& s, std::string& error);
bool create_machine(const std::string& name, Settings s, u64 disk_bytes, std::string& error);
// False, with a message, if it runs, in this Violetbox or another.
bool check_not_in_use(const std::string& name, std::string& error);
bool rename_machine(const std::string& from, const std::string& to, std::string& error);

// Told how much is done (0 to 1); false stops the copy.
using CopyProgress = std::function<bool(double)>;
// A new machine with the settings of `from`, and copies of its NVRAM and, if
// `with_disk`, its hard disk. When it fails or is stopped (`error` is then
// empty) nothing is left behind. It cannot be started meanwhile, or copied while it runs.
bool copy_machine(const std::string& from, const std::string& to, bool with_disk, const CopyProgress& progress, std::string& error);

// Two machines must not write to the same disk or NVRAM. False, with a
// message, if one of the list other than the settings file `own` has one of
// these settings' files.
bool check_files_unshared(const Settings& s, const std::string& own, std::string& error);
// The disk and NVRAM of a machine that exist and that no other machine has.
std::vector<std::string> own_files(const std::string& name);
u64 space_used(const std::string& path);  // on this computer's disk, without the holes

}  // namespace vb::app
