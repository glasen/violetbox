// SPDX-License-Identifier: GPL-2.0-or-later
// The file a machine's NVRAM is kept in: key=value lines like the settings',
// with the machine that wrote it, a checksum, and the contents
// (Machine::nvram_image()) in base64, none in a new one. Older files are the contents alone; they are read too,
// and get the new form when they are next saved.
#pragma once

#include <string>
#include <vector>

#include "app/settings.h"

namespace vb::app {

// The contents for this machine; none if the file is new. The Indy and the
// Indigo2 have the same settings in different places, so each takes the
// other's. Fails if the file is damaged, or from a machine too different.
bool read_nvram(const std::string& path, const Platform& machine, std::vector<u8>& image, std::string& error);
// Replaces what is there.
bool write_nvram(const std::string& path, const Platform& machine, const std::vector<u8>& image);
// A new one. Refuses to replace an existing file.
bool create_nvram(const std::string& path, const Platform& machine, std::string& error);

}  // namespace vb::app
