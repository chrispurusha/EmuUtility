/*
 * SynthLib - common library for synthesizer editor applications.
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

// Notes: Docs/code-notes/synthlibMidiAlsa.c.md - "// notes §k" refers there.

// Linux version of SynthLib/src/synthlibMidi.c, on the ALSA sequencer: the send primitive, and the inputs
// that CoreMIDI's input port stands for on the Mac.

#include <alsa/asoundlib.h>

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>

#include "synthlibMidi.h"
#include "synthlibDefs.h"
#include "coreMidiLinux.h"

#define ALSA_PORT_SLOTS    64

// ── Output ───────────────────────────────────────────────────────────────────────────────────────

// notes §1
static pthread_mutex_t gSendMutex = PTHREAD_MUTEX_INITIALIZER;
static snd_seq_t *     gSeqOut;
static int             gOutPort   = -1;

// notes §2
#define WIRE_BYTES_PER_SECOND    3125.0   // 31,250 baud, ten bits a byte
#define WIRE_AHEAD               2048.0   // bytes let run ahead of the wire, well inside rawmidi's 4096
#define SYSEX_CHUNK              256

static double          gAhead[ALSA_PORT_SLOTS];   // bytes sent to each paced destination and not yet on the wire, as of
static double          gAheadAt[ALSA_PORT_SLOTS]; // this time

static double now_seconds(void) {
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + ((double)t.tv_nsec * 1e-9);
}

// Waits until `bytes` more can go to destination `slot` without overrunning its interface, and counts them
static void pace(uint32_t slot, uint32_t bytes) {
    double now   = now_seconds();
    double ahead = gAhead[slot] - ((now - gAheadAt[slot]) * WIRE_BYTES_PER_SECOND);

    if (ahead < 0.0) {
        ahead = 0.0;
    }

    if (ahead + bytes > WIRE_AHEAD) {
        double          wait = (ahead + bytes - WIRE_AHEAD) / WIRE_BYTES_PER_SECOND;
        struct timespec nap  = {(time_t)wait, (long)((wait - (double)(time_t)wait) * 1e9)};

        nanosleep(&nap, NULL);
        now   = now_seconds();
        ahead = gAhead[slot] - ((now - gAheadAt[slot]) * WIRE_BYTES_PER_SECOND);   // from the clock: a sleep overruns

        if (ahead < 0.0) {
            ahead = 0.0;
        }
    }
    gAhead[slot]   = ahead + bytes;
    gAheadAt[slot] = now;
}

static bool open_output_locked(void) {
    if (gSeqOut != NULL) {
        return true;
    }

    if (snd_seq_open(&gSeqOut, "default", SND_SEQ_OPEN_OUTPUT, 0) < 0) {
        LOG_ERROR("ALSA sequencer: cannot open for output\n");
        gSeqOut = NULL;
        return false;
    }
    snd_seq_set_client_name(gSeqOut, program_invocation_short_name);
    // notes §3
    gOutPort = snd_seq_create_simple_port(gSeqOut, "Out", SND_SEQ_PORT_CAP_READ,
                                          SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);

    if (gOutPort < 0) {
        LOG_ERROR("ALSA sequencer: cannot create the output port\n");
        snd_seq_close(gSeqOut);
        gSeqOut = NULL;
        return false;
    }
    return true;
}

void synthlib_midi_set_out_port(MIDIPortRef port) {
    (void)port;    // the sequencer client and its port are made on the first send
}

static bool output_event(snd_seq_event_t * ev, int client, int port) {
    snd_seq_ev_set_source(ev, gOutPort);
    snd_seq_ev_set_dest(ev, client, port);
    snd_seq_ev_set_direct(ev);

    int r = snd_seq_event_output_direct(gSeqOut, ev);

    // notes §9
    for (int ms = 0; (r == -EAGAIN) && (ms < 2000); ms++) {
        const struct timespec nap = {0, 1000000};

        nanosleep(&nap, NULL);
        r = snd_seq_event_output_direct(gSeqOut, ev);
    }

    if (r < 0) {
        LOG_ERROR("ALSA sequencer: send to %d:%d failed: %s\n", client, port, snd_strerror(r));
        return false;
    }
    return true;
}

// The data bytes a channel or system common status takes
static uint32_t data_bytes(uint8_t status) {
    switch (status & 0xF0) {
        case 0xC0: case 0xD0: return 1;

        case 0xF0:
            return (status == 0xF1 || status == 0xF3) ? 1 : (status == 0xF2) ? 2 : 0;

        default: return 2;
    }
}

bool synthlib_midi_send_to(const uint8_t * data, uint32_t length, MIDIEndpointRef dest) {
    static snd_midi_event_t * encoder = NULL;
    bool                      input   = false;
    bool                      paced   = false;
    int                       client  = 0;
    int                       port    = 0;
    uint32_t                  slot    = (dest & 0xFFFFu) - 1u;

    if ((dest == 0) || (data == NULL) || (length == 0)) {
        return false;
    }

    if (length > SYNTHLIB_MIDI_MAX_MESSAGE) {
        LOG_ERROR("MIDI message of %u bytes exceeds the %u byte maximum, not sent\n",
                  (unsigned)length, (unsigned)SYNTHLIB_MIDI_MAX_MESSAGE);
        return false;
    }

    if (!synthlib_midi_alsa_address(dest, &input, &client, &port, &paced) || input || (slot >= ALSA_PORT_SLOTS)) {
        return false;    // unplugged
    }
    pthread_mutex_lock(&gSendMutex);

    bool                      ok      = open_output_locked() && ((encoder != NULL) || (snd_midi_event_new(16, &encoder) == 0));

    // notes §4
    for (uint32_t i = 0; ok && (i < length);) {
        snd_seq_event_t ev;

        snd_seq_ev_clear(&ev);

        if (data[i] == 0xF0) {
            uint32_t end = i;

            while ((end < length) && (data[end] != 0xF7)) {
                end++;
            }
            end = (end < length) ? end + 1 : length;

            for (uint32_t at = i; ok && (at < end); at += SYSEX_CHUNK) {
                uint32_t n = ((end - at) < SYSEX_CHUNK) ? (end - at) : SYSEX_CHUNK;

                if (paced) {
                    pace(slot, n);
                }
                snd_seq_ev_clear(&ev);
                snd_seq_ev_set_sysex(&ev, n, (void *)(data + at));
                ok = output_event(&ev, client, port);
            }

            i   = end;
        } else if (data[i] >= 0x80) {
            uint32_t n = (data[i] >= 0xF8) ? 0 : data_bytes(data[i]);

            if ((i + 1 + n) > length) {
                break;    // a message cut short: nothing whole left to send
            }
            snd_midi_event_reset_encode(encoder);

            if (  snd_midi_event_encode(encoder, data + i, (long)(1 + n), &ev) == (long)(1 + n)
               && (ev.type != SND_SEQ_EVENT_NONE)) {
                if (paced) {
                    pace(slot, 1 + n);
                }
                ok = output_event(&ev, client, port);
            }
            i += 1 + n;
        } else {
            i++;    // a stray data byte: no running status is sent from here
        }
    }

    pthread_mutex_unlock(&gSendMutex);
    return ok;
}

// ── Input ────────────────────────────────────────────────────────────────────────────────────────

// notes §5
static pthread_mutex_t          gInMutex = PTHREAD_MUTEX_INITIALIZER;
static snd_seq_t *              gSeqIn;
static int                      gInPort  = -1;
static snd_seq_addr_t           gInAddr[ALSA_PORT_SLOTS];      // where each connected source is
static bool                     gInConnected[ALSA_PORT_SLOTS];
static MIDIEndpointRef          gInEndpoint[ALSA_PORT_SLOTS];  // each source asked for: kept while unplugged
static tSynthLibMidiAlsaReceive gReceive;
static atomic_bool              gAnnounced;

bool synthlib_midi_alsa_announced(void) {
    return atomic_exchange(&gAnnounced, false);
}

// Connects source `slot` wherever its endpoint is now, if it is not connected already. Called with gInMutex held.
static void connect_slot_locked(uint32_t slot) {
    bool input  = false;
    bool paced  = false;
    int  client = 0;
    int  port   = 0;

    if (  (gSeqIn == NULL) || (gInEndpoint[slot] == 0)
       || !synthlib_midi_alsa_address(gInEndpoint[slot], &input, &client, &port, &paced)) {
        return;
    }

    // notes §6
    if (gInConnected[slot] && ((gInAddr[slot].client != client) || (gInAddr[slot].port != port))) {
        snd_seq_disconnect_from(gSeqIn, gInPort, gInAddr[slot].client, gInAddr[slot].port);
        gInConnected[slot] = false;
    }

    if (!gInConnected[slot]) {
        int r = snd_seq_connect_from(gSeqIn, gInPort, client, port);

        if (r < 0) {
            LOG_ERROR("ALSA sequencer: cannot connect from %d:%d: %s\n", client, port, snd_strerror(r));
            return;
        }
        gInAddr[slot].client = (unsigned char)client;
        gInAddr[slot].port   = (unsigned char)port;
        gInConnected[slot]   = true;
    }
}

// Whether a port that has just come or changed is one the lists show (another program's, open to
// subscription): only those are a change the editor cares about. notes §8
static bool listable(const snd_seq_addr_t * addr) {
    snd_seq_port_info_t *   port   = NULL;
    snd_seq_client_info_t * client = NULL;
    unsigned int            caps   = 0;

    snd_seq_port_info_alloca(&port);
    snd_seq_client_info_alloca(&client);

    if (  (snd_seq_get_any_port_info(gSeqIn, addr->client, addr->port, port) < 0)
       || (snd_seq_get_any_client_info(gSeqIn, addr->client, client) < 0)
       || (snd_seq_client_info_get_pid(client) == getpid())) {
        return false;
    }
    caps = snd_seq_port_info_get_capability(port);
    return (caps & (SND_SEQ_PORT_CAP_SUBS_READ | SND_SEQ_PORT_CAP_SUBS_WRITE)) != 0;
}

// notes §8
static void announcement(const snd_seq_event_t * ev) {
    switch (ev->type) {
        case SND_SEQ_EVENT_PORT_EXIT:
        case SND_SEQ_EVENT_CLIENT_EXIT:
            pthread_mutex_lock(&gInMutex);

            for (uint32_t slot = 0; slot < ALSA_PORT_SLOTS; slot++) {
                if (  gInConnected[slot] && (gInAddr[slot].client == ev->data.addr.client)
                   && ((ev->type == SND_SEQ_EVENT_CLIENT_EXIT) || (gInAddr[slot].port == ev->data.addr.port))) {
                    gInConnected[slot] = false; // its subscription went with it
                }
            }

            pthread_mutex_unlock(&gInMutex);

            if (ev->type == SND_SEQ_EVENT_PORT_EXIT) {   // its client's ports have each gone first
                atomic_store(&gAnnounced, true);
            }
            break;

        case SND_SEQ_EVENT_PORT_START:
        case SND_SEQ_EVENT_PORT_CHANGE:
            pthread_mutex_lock(&gInMutex); // a source asked for, back: heard again, as CoreMIDI's connection lasts

            for (uint32_t slot = 0; slot < ALSA_PORT_SLOTS; slot++) {
                connect_slot_locked(slot);
            }

            pthread_mutex_unlock(&gInMutex);

            if (listable(&ev->data.addr)) {
                atomic_store(&gAnnounced, true);
            }
            break;

        default:
            break;
    }
}

// The endpoint an event came from: a source this file connected, by its address
static MIDIEndpointRef source_of(const snd_seq_addr_t * addr) {
    MIDIEndpointRef src = 0;

    pthread_mutex_lock(&gInMutex);

    for (uint32_t slot = 0; slot < ALSA_PORT_SLOTS; slot++) {
        if (gInConnected[slot] && (gInAddr[slot].client == addr->client) && (gInAddr[slot].port == addr->port)) {
            src = gInEndpoint[slot];
            break;
        }
    }

    pthread_mutex_unlock(&gInMutex);
    return src;
}

static void * reader(void * unused) {
    snd_midi_event_t * decoder = NULL;
    uint8_t *          bytes   = malloc(SYNTHLIB_MIDI_MAX_MESSAGE);

    (void)unused;

    if ((bytes == NULL) || (snd_midi_event_new(SYNTHLIB_MIDI_MAX_MESSAGE, &decoder) < 0)) {
        LOG_ERROR("ALSA sequencer: no memory for the reader\n");
        free(bytes);
        return NULL;
    }
    snd_midi_event_no_status(decoder, 1);   // every message whole, as CoreMIDI gives them

    for ( ; ;) {
        snd_seq_event_t * ev     = NULL;
        int               error  = snd_seq_event_input(gSeqIn, &ev);

        if ((error < 0) || (ev == NULL)) {
            if ((error != -EAGAIN) && (error != -ENOSPC)) {   // the sequencer gone, say: not a busy loop
                const struct timespec nap = {0, 10000000};

                nanosleep(&nap, NULL);
            }
            continue;
        }

        if (ev->source.client == SND_SEQ_CLIENT_SYSTEM) {
            announcement(ev);
            continue;
        }
        MIDIEndpointRef   src    = source_of(&ev->source);

        if (src == 0) {
            continue;
        }
        snd_midi_event_reset_decode(decoder);
        long              length = snd_midi_event_decode(decoder, bytes, SYNTHLIB_MIDI_MAX_MESSAGE, ev);

        if (length > 0) {
            tSynthLibMidiAlsaReceive receive = NULL;

            pthread_mutex_lock(&gInMutex);
            receive = gReceive;
            pthread_mutex_unlock(&gInMutex);

            if (receive != NULL) {
                receive(src, bytes, (uint32_t)length);
            }
        }
    }

    return NULL;
}

static bool open_input_locked(void) {
    pthread_t thread;

    if (gSeqIn != NULL) {
        return true;
    }

    if (snd_seq_open(&gSeqIn, "default", SND_SEQ_OPEN_INPUT, 0) < 0) {
        LOG_ERROR("ALSA sequencer: cannot open for input\n");
        gSeqIn = NULL;
        return false;
    }
    snd_seq_set_client_name(gSeqIn, program_invocation_short_name);
    (void)snd_seq_set_client_pool_input(gSeqIn, 2000);   // notes §9
    gInPort = snd_seq_create_simple_port(gSeqIn, "In", SND_SEQ_PORT_CAP_WRITE,
                                         SND_SEQ_PORT_TYPE_MIDI_GENERIC | SND_SEQ_PORT_TYPE_APPLICATION);

    if ((gInPort < 0) || (pthread_create(&thread, NULL, reader, NULL) != 0)) {
        LOG_ERROR("ALSA sequencer: cannot create the input port or its reader\n");
        snd_seq_close(gSeqIn);
        gSeqIn = NULL;
        return false;
    }
    pthread_detach(thread);

    if (snd_seq_connect_from(gSeqIn, gInPort, SND_SEQ_CLIENT_SYSTEM, SND_SEQ_PORT_SYSTEM_ANNOUNCE) < 0) {
        LOG_ERROR("ALSA sequencer: cannot hear its announcements; port changes are found by polling alone\n");
    }
    return true;
}

void synthlib_midi_alsa_open_inputs(tSynthLibMidiAlsaReceive receive) {
    uint32_t count                    = synthlib_midi_alsa_count(true);
    bool     present[ALSA_PORT_SLOTS] = {0};

    pthread_mutex_lock(&gInMutex);
    gReceive = receive;

    if (!open_input_locked()) {
        pthread_mutex_unlock(&gInMutex);
        return;
    }

    for (uint32_t i = 0; i < count; i++) {
        MIDIEndpointRef endpoint = synthlib_midi_alsa_endpoint(true, i);
        uint32_t        slot     = (endpoint & 0xFFFFu);

        if ((slot == 0) || (slot > ALSA_PORT_SLOTS)) {
            continue;
        }
        slot--;
        present[slot]     = true;
        gInEndpoint[slot] = endpoint;
        connect_slot_locked(slot);
    }

    // notes §7
    for (uint32_t slot = 0; slot < ALSA_PORT_SLOTS; slot++) {
        if (!present[slot] && gInConnected[slot]) {
            snd_seq_disconnect_from(gSeqIn, gInPort, gInAddr[slot].client, gInAddr[slot].port);
            gInConnected[slot] = false;
        }

        if (!present[slot]) {
            gInEndpoint[slot] = 0;
        }
    }

    pthread_mutex_unlock(&gInMutex);
}
