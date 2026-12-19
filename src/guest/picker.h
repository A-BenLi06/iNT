// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// UIKit presentation is owned by the main run loop, even when a gallery
// picker is embedded in another presented controller.
_Bool iuwp_update_picker(void *keyWindow);
_Bool iuwp_open_dropped_documents(void *keyWindow);
void iuwp_install_photos(_Bool tracing);
id iuwp_find_photo_picker(id presented);
void iuwp_deliver_photo(id picker, id presented);
id iuwp_pick_photo_url(void);
