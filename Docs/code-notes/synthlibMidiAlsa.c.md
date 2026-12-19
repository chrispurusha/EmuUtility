# synthlibMidiAlsa.c notes

`platform/linux/synthlibMidiAlsa.c`, the Linux version of SynthLib's `synthlibMidi.c`, plus the MIDI inputs,
on the ALSA sequencer. The code points at each as `// notes §k`.

## 1. Output

One sequencer client with one port, made on the first send, through which every message goes straight to
its destination's address (`snd_seq_event_output_direct`, no queue, no subscription), as CoreMIDI's
`MIDISend` through the output port. The address is looked up at each send, so a device unplugged and plugged
back in is found wherever it now is. The send mutex keeps messages in order, as winmm's does.

## 2. Pacing

A card's MIDI port takes bytes at the wire's speed, 3125 a second, behind a 4096-byte rawmidi buffer, and the
sequencer drops whatever does not fit ("seq_midi: MIDI output buffer overrun" in the kernel log) instead of
waiting. CoreMIDI and winmm both wait. So for such a port (`synthlibMidiPortsAlsa.c` §4) each send first waits
until the bytes it has sent and the wire has not yet taken, as reckoned from the clock, leave room for the
new ones within 2048: half the buffer, for an interface slower than its USB side says. Short messages go at
once; a 64 KB bank dump takes about 20 seconds, as on the wire and as `send_long()` waits on Windows.

Every card's port is paced, a USB instrument's own port too, which could take its bytes faster: the wire's
speed is the one known to be safe, and it is Windows' pace as well. The wait is made holding the send mutex,
so while a bank dump goes, a send to any other port waits behind it; `send_long()` on Windows holds its mutex
in the same way, so the two behave alike.

## 3. The ports' capabilities

The output port is readable, and the input port writable, by this client only: neither allows subscription,
so no other program lists them or connects to them, and the lists in `synthlibMidiPortsAlsa.c` §3 leave them
out. The client sending a direct event, and the client subscribing its own port to a source, need nothing
more.

## 4. Splitting

A SysEx goes as SysEx events of at most 256 bytes, the size the kernel's own MIDI ports deliver in, so pacing
works in steps and no event outgrows the sequencer's pool; the receiver's byte stream is the same. Other
messages are encoded one by one with alsa-lib's MIDI event encoder. Running status is not expanded: the
editor never sends it.

## 5. Inputs

One sequencer client with one port, subscribed to from each source, and a thread blocked reading it that
decodes each event back to bytes and hands them on with the source's endpoint. SysEx arrives in pieces (the
kernel's ports deliver 256 bytes at a time); the parser is a byte stream, so they need no reassembly here, as
on Windows.

## 6. A source moved

A source's endpoint can now be at another address than the one subscribed to: the device was unplugged and
plugged in again under another client number. The old subscription goes and a new one is made.

## 7. Sources gone

A source no longer present at a scan is unsubscribed (if its client still exists) and forgotten, as Windows
closes its inputs.

## 8. Announcements

The input client also subscribes to the System client's Announce port, whose events say when a port or client
comes or goes: CoreMIDI's notification, asked for by `midi_wait()` (`coreMidiLinux.h` §4). They also stand in
for what CoreMIDI does by itself. On the Mac a connected source stays connected through an unplugging, so
the device is heard again when it is back, and the editor, once connected, does not rescan. Here a
subscription dies with its port, so when a port goes its subscription is marked gone, and when a port comes,
every source asked for and not connected is subscribed to again wherever it now is.

Not every announcement is a change to report. A port coming, or changing, counts only when another program's
and open to subscription, which is what the lists show: not this application's own clients as they are made,
nor any program's private ports. A port going always counts, as it cannot be asked about once gone; a client
going is announced after each of its ports, so it adds nothing.

## 9. A destination full

A direct event is copied into the receiving client's pool, and when that is full the send fails with EAGAIN
and nothing of the event is delivered: the sequencer does not wait for a reader, even for a sender opened to
block. A program reading slower than a large SysEx arrives can fill it (a 64 KB message is some 2500 of its
cells). The send is tried again each millisecond for up to two seconds, so it goes when the reader catches up,
in order and whole. The input client asks for the sequencer's largest pool, 2000 cells, so that others sending
to this application are refused less often in the same way.

The retry covers a program's own port only. Midi Through, and any port that passes events on, takes the event
into its own pool and then delivers it onward itself: if the final reader's pool is full there, the event is
dropped with no error reaching the sender. A whole 64 KB message sent at once through Midi Through to a reader
that falls behind can lose pieces (seen once in six round trips on a busy VM). A card's port is paced (§2) far
below this, so the editor talking to an instrument is not affected.
