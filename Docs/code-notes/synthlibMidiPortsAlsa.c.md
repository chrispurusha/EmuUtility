# synthlibMidiPortsAlsa.c notes

`platform/linux/synthlibMidiPortsAlsa.c`, the Linux version of SynthLib's `synthlibMidiPorts.c`, on the
ALSA sequencer. The port choice is the Mac's code unchanged, as in `synthlibMidiPortsWin.c`. The code points
at each as `// notes §k`.

## 1. The registry

As Windows' (`synthlibMidiPortsWin.c` §1): an endpoint is a slot in a per-direction table of the ports seen,
each by name and occurrence, with the direction in a high bit. A port's name is the sequencer's
"Client:Port", or the port's name alone when it already begins with the client's ("UM-ONE MIDI 1", not
"UM-ONE:UM-ONE MIDI 1"), which is what the MIDI Ports dialogue lists and what the choice saves.

## 2. The query client

The ports present are read from a sequencer client of their own, opened on first use and used only under the
registry's mutex: the sending and reading clients are each used by one thread at a time, as alsa-lib wants.
It has no ports, so no other program lists it. Without the sequencer (the `snd-seq` module not loaded) the
lists are empty, as on a Mac with no interface.

## 3. Which ports are listed

A source is a port another program may subscribe to for reading, a destination one it may subscribe to for
writing. This application's own ports allow neither (`synthlibMidiAlsa.c` §3), so they are never listed,
as a CoreMIDI client's own ports are not endpoints. The System client is left out: its Announce port is
readable but carries no MIDI.

## 4. `paced`

Set for the ports of a sound card's MIDI interface (a kernel client with a card number). The sequencer hands
their bytes to the card's rawmidi buffer, 4096 bytes by default, and drops what does not fit rather than
waiting: see `synthlibMidiAlsa.c` §2. Midi Through and other programs' ports take any amount.

## 5. `synthlib_midi_alsa_dest_for_source()`

See `coreMidiLinux.h` §2. The order: the same client and port number, then the same client's first
destination, then one of the same name.

## 6. `synthlib_midi_alsa_ports_changed()`

See `coreMidiLinux.h` §4. The list compared includes each port's address, so a device back under a new client
number counts as a change even though its name is the same.
