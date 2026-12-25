// SPDX-License-Identifier: GPL-3.0-or-later
// Log lines about save files that are not there. When the file of an area is missing the game sends the player back after some seconds and
// says nothing. A program that syncs or copies the save folder can be the cause: it keeps a file as a numbered copy ("NAME 2.BIN",
// "NAME (1).BIN") and the real name is gone. These functions only look and log; the save is never changed.
#pragma once
#include <string>

#include "fs_volume.h"

namespace nxrt::services::fs {

// A save was opened: names the files that exist only as a numbered copy, one line per folder and run. Any thread.
void note_copied_save_files(Volume& save, const std::string& label);
// Opening `path` of a save failed because it is not there: logged the first time for each file, with its numbered copy when there is one.
void note_missing_save_file(Volume& save, const std::string& label, const std::string& path);

}  // namespace nxrt::services::fs
