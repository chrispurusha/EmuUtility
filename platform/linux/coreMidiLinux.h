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

// Notes: Docs/code-notes/coreMidiLinux.h.md - "// notes §k" refers there.

#ifndef __CORE_MIDI_LINUX_H__
#define __CORE_MIDI_LINUX_H__

#include <stdbool.h>
#include <stdint.h>

#include "synthlibMidiPorts.h"   // MIDIEndpointRef, MIDIPortRef off Apple

#ifdef __cplusplus
extern "C" {
#endif

// The handful of CoreMIDI's names midiComms.c uses
typedef uint32_t   MIDIClientRef;
typedef uint32_t   ItemCount;
typedef int32_t    OSStatus;
#define noErr    0

// notes §5
typedef struct {
    uint64_t timeStamp;
    uint16_t length;
    uint8_t  data[65535];
} MIDIPacket;

typedef struct {
    uint32_t   numPackets;
    MIDIPacket packet[1];
} MIDIPacketList;

static inline const MIDIPacket * MIDIPacketNext(const MIDIPacket * pkt) {
    return pkt + 1;   // only ever one packet in a list here
}

// ── The ALSA sequencer, behind SynthLib's port names (platform/linux/synthlibMidi*Alsa.c) ─────────

// notes §1
uint32_t synthlib_midi_alsa_count(bool inputs);
MIDIEndpointRef synthlib_midi_alsa_endpoint(bool inputs, uint32_t index);

// Resolves an endpoint to the sequencer address carrying it now; false if it is not plugged in. `paced`
// is set for a port of a sound card's MIDI interface, which takes bytes no faster than the wire.
bool synthlib_midi_alsa_address(MIDIEndpointRef endpoint, bool * input, int * client, int * port, bool * paced);

// notes §2
MIDIEndpointRef synthlib_midi_alsa_dest_for_source(MIDIEndpointRef src);

// notes §3
typedef void (*tSynthLibMidiAlsaReceive)(MIDIEndpointRef src, const uint8_t * data, uint32_t length);
void synthlib_midi_alsa_open_inputs(tSynthLibMidiAlsaReceive receive);

// notes §4
bool synthlib_midi_alsa_ports_changed(void);

// Between the two files: whether the sequencer has announced a port or client coming or going since the
// last call. synthlibMidiAlsa.c hears the announcements; synthlib_midi_alsa_ports_changed() asks.
bool synthlib_midi_alsa_announced(void);

// The four CoreMIDI calls midiComms.c makes that need nothing Linux-specific around them
static inline ItemCount MIDIGetNumberOfSources(void) {
    return synthlib_midi_alsa_count(true);
}

static inline ItemCount MIDIGetNumberOfDestinations(void) {
    return synthlib_midi_alsa_count(false);
}

static inline MIDIEndpointRef MIDIGetSource(ItemCount i) {
    return synthlib_midi_alsa_endpoint(true, i);
}

static inline MIDIEndpointRef MIDIGetDestination(ItemCount i) {
    return synthlib_midi_alsa_endpoint(false, i);
}

#ifdef __cplusplus
}
#endif

#endif // __CORE_MIDI_LINUX_H__
