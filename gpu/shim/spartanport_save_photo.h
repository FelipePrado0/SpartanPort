// SPDX-License-Identifier: GPL-2.0-or-later
// spartanport: the picture of the place kept beside a save (<save>.sce_sys/photo.jpg). The presenter
// copies one game frame, without the overlay, when a save asks for it; nothing runs otherwise.

#pragma once

#include <string>
#include <vector>

namespace SpartanSavePhoto {

/// The save list opened to save: photographs the next game frame, for the save made from it.
void Take();
/// A save is being written: puts the photo at `path`, replacing the old one. `fresh` (the autosave,
/// which opens no list) photographs the next game frame instead of using the list's.
void Store(const std::string& path, bool fresh);
/// Presenter, once per game frame: true when this frame is to be handed to Captured.
bool ConsumeRequest();
/// Presenter's readback thread: the frame as RGBA8.
void Captured(const unsigned char* rgba, int width, int height);
/// The list's photo as a JPEG, waiting for it up to half a second; empty when there is none.
std::vector<unsigned char> Current();

} // namespace SpartanSavePhoto
