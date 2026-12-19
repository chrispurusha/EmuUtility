/*
 * The EmuUtility application.
 *
 * Copyright (C) 2026 Chris Turner <chris_purusha@icloud.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

// Linux version of src/misc.mm.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "misc.h"
#include "midiComms.h"
#include "prefs.h"

// No native menu bar to make (the application draws its own)
void setup_main_menu(void) {
    prefs_init("EmuUtility");
    load_saved_settings();
}

// With its trailing separator, as NSTemporaryDirectory() has one on the Mac
const char * emu_temp_dir(void) {
    static char  buf[1024];
    const char * dir = getenv("TMPDIR");

    if ((dir == NULL) || (dir[0] == '\0')) {
        dir = "/tmp";
    }
    snprintf(buf, sizeof(buf), "%s%s", dir, (dir[strlen(dir) - 1] == '/') ? "" : "/");
    return buf;
}

// TODO: logind's PrepareForSleep signal (D-Bus) -> midi_request_reconnect()
void register_sleep_wake_notifications(void) {
}
