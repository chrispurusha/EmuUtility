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

// Notes: Docs/code-notes/synthlibMidiPortsAlsa.c.md - "// notes §k" refers there.

// Linux version of SynthLib/src/synthlibMidiPorts.c, on the ALSA sequencer. The port CHOICE is the Mac's
// code unchanged (prefs only), as on Windows; the ports PRESENT come from the sequencer's client list.

#include <alsa/asoundlib.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>

#include "synthlibMidiPorts.h"
#include "coreMidiLinux.h"
#include "prefs.h"

static pthread_mutex_t gChoiceMutex   = PTHREAD_MUTEX_INITIALIZER;
static char            gChoiceScope[SYNTHLIB_MIDI_PORT_NAME_MAX];
static char            gChoiceInput[SYNTHLIB_MIDI_PORT_NAME_MAX];
static char            gChoiceOutput[SYNTHLIB_MIDI_PORT_NAME_MAX];
static uint32_t        gChoiceChannel = SYNTHLIB_MIDI_CHANNEL_AUTOMATIC;

static uint32_t valid_channel(long channel) {
    return ((channel >= 1) && (channel <= 16)) ? (uint32_t)channel : SYNTHLIB_MIDI_CHANNEL_AUTOMATIC;
}

static void choice_key(char * out, size_t size, const char * base, const char * scope) {
    if (scope[0] == '\0') {
        snprintf(out, size, "%s", base);
    } else {
        snprintf(out, size, "%s.%s", base, scope);
    }
}

void synthlib_midi_ports_set_scope(const char * scope) {
    char         scopeCopy[SYNTHLIB_MIDI_PORT_NAME_MAX]       = {0};
    char         keyIn[SYNTHLIB_MIDI_PORT_NAME_MAX + 16]      = {0};
    char         keyOut[SYNTHLIB_MIDI_PORT_NAME_MAX + 16]     = {0};
    const char * input                                        = NULL;
    const char * output                                       = NULL;
    char         keyChannel[SYNTHLIB_MIDI_PORT_NAME_MAX + 16] = {0};
    uint32_t     channel                                      = SYNTHLIB_MIDI_CHANNEL_AUTOMATIC;

    snprintf(scopeCopy, sizeof(scopeCopy), "%s", (scope != NULL) ? scope : "");
    choice_key(keyIn, sizeof(keyIn), "midiInput", scopeCopy);
    choice_key(keyOut, sizeof(keyOut), "midiOutput", scopeCopy);
    choice_key(keyChannel, sizeof(keyChannel), "midiChannel", scopeCopy);
    channel        = valid_channel(prefs_get_int(keyChannel, SYNTHLIB_MIDI_CHANNEL_AUTOMATIC));
    input          = prefs_get_string(keyIn, "");
    output         = prefs_get_string(keyOut, "");

    pthread_mutex_lock(&gChoiceMutex);
    snprintf(gChoiceScope, sizeof(gChoiceScope), "%s", scopeCopy);
    snprintf(gChoiceInput, sizeof(gChoiceInput), "%s", (input != NULL) ? input : "");
    snprintf(gChoiceOutput, sizeof(gChoiceOutput), "%s", (output != NULL) ? output : "");
    gChoiceChannel = channel;
    pthread_mutex_unlock(&gChoiceMutex);
}

void synthlib_midi_ports_choose(const char * input, const char * output) {
    char scope[SYNTHLIB_MIDI_PORT_NAME_MAX]       = {0};
    char keyIn[SYNTHLIB_MIDI_PORT_NAME_MAX + 16]  = {0};
    char keyOut[SYNTHLIB_MIDI_PORT_NAME_MAX + 16] = {0};

    pthread_mutex_lock(&gChoiceMutex);
    snprintf(gChoiceInput, sizeof(gChoiceInput), "%s", (input != NULL) ? input : "");
    snprintf(gChoiceOutput, sizeof(gChoiceOutput), "%s", (output != NULL) ? output : "");
    snprintf(scope, sizeof(scope), "%s", gChoiceScope);
    pthread_mutex_unlock(&gChoiceMutex);

    choice_key(keyIn, sizeof(keyIn), "midiInput", scope);
    choice_key(keyOut, sizeof(keyOut), "midiOutput", scope);
    prefs_set_string(keyIn, (input != NULL) ? input : "");
    prefs_set_string(keyOut, (output != NULL) ? output : "");
}

void synthlib_midi_ports_chosen(char * input, size_t inputSize, char * output, size_t outputSize) {
    pthread_mutex_lock(&gChoiceMutex);

    if ((input != NULL) && (inputSize > 0)) {
        snprintf(input, inputSize, "%s", gChoiceInput);
    }

    if ((output != NULL) && (outputSize > 0)) {
        snprintf(output, outputSize, "%s", gChoiceOutput);
    }
    pthread_mutex_unlock(&gChoiceMutex);
}

void synthlib_midi_channel_choose(uint32_t channel) {
    char     scope[SYNTHLIB_MIDI_PORT_NAME_MAX]           = {0};
    char     keyChannel[SYNTHLIB_MIDI_PORT_NAME_MAX + 16] = {0};
    uint32_t valid                                        = valid_channel((long)channel);

    pthread_mutex_lock(&gChoiceMutex);
    gChoiceChannel = valid;
    snprintf(scope, sizeof(scope), "%s", gChoiceScope);
    pthread_mutex_unlock(&gChoiceMutex);

    choice_key(keyChannel, sizeof(keyChannel), "midiChannel", scope);
    prefs_set_int(keyChannel, (long)valid);
}

uint32_t synthlib_midi_channel_chosen(void) {
    uint32_t channel = SYNTHLIB_MIDI_CHANNEL_AUTOMATIC;

    pthread_mutex_lock(&gChoiceMutex);
    channel = gChoiceChannel;
    pthread_mutex_unlock(&gChoiceMutex);
    return channel;
}

// ── The ports present: a registry of every port seen, so a handle outlives the sequencer's renumbering ─

// notes §1
#define ALSA_PORT_MAX      64
#define ALSA_INPUT_BIT     0x40000000u
#define ALSA_OUTPUT_BIT    0x80000000u

typedef struct {
    char     name[SYNTHLIB_MIDI_PORT_NAME_MAX];
    uint32_t occurrence;   // 0 for the first port of this name, 1 for the second...
} tAlsaPort;

// A port present now
typedef struct {
    tAlsaPort id;
    int       client;
    int       port;
    bool      paced;
} tAlsaPresent;

static pthread_mutex_t gPortMutex = PTHREAD_MUTEX_INITIALIZER;
static tAlsaPort       gPorts[2][ALSA_PORT_MAX];
static uint32_t        gPortCount[2];
static snd_seq_t *     gQuery;   // notes §2: only under gPortMutex

// "Client:Port", or the port's name alone when it already begins with the client's
static void port_name(const char * clientName, const char * portName, char * out, size_t size) {
    if (strncmp(portName, clientName, strlen(clientName)) == 0) {
        snprintf(out, size, "%s", portName);
    } else {
        snprintf(out, size, "%s:%s", clientName, portName);
    }
}

// The ports present now, one way, in the sequencer's order. Called with gPortMutex held.
static uint32_t present_locked(bool input, tAlsaPresent * out, uint32_t max) {
    snd_seq_client_info_t * client = NULL;
    snd_seq_port_info_t *   port   = NULL;
    unsigned int            wanted = input ? (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ) :
                                     (SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE);
    uint32_t                count  = 0;

    if ((gQuery == NULL) && (snd_seq_open(&gQuery, "default", SND_SEQ_OPEN_OUTPUT, 0) == 0)) {
        snd_seq_set_client_name(gQuery, program_invocation_short_name);
    }

    if (gQuery == NULL) {
        return 0;   // no sequencer (the snd-seq module not loaded): no ports, as with no interface
    }
    snd_seq_client_info_alloca(&client);
    snd_seq_port_info_alloca(&port);
    snd_seq_client_info_set_client(client, -1);

    while ((count < max) && (snd_seq_query_next_client(gQuery, client) >= 0)) {
        int id = snd_seq_client_info_get_client(client);

        if (id == SND_SEQ_CLIENT_SYSTEM) {   // its Announce port is readable, but carries no MIDI
            continue;
        }
        snd_seq_port_info_set_client(port, id);
        snd_seq_port_info_set_port(port, -1);

        while ((count < max) && (snd_seq_query_next_port(gQuery, port) >= 0)) {
            // notes §3
            if ((snd_seq_port_info_get_capability(port) & wanted) != wanted) {
                continue;
            }
            tAlsaPresent * p = &out[count];

            port_name(snd_seq_client_info_get_name(client), snd_seq_port_info_get_name(port), p->id.name,
                      sizeof(p->id.name));
            p->id.occurrence = 0;

            for (uint32_t i = 0; i < count; i++) {
                if (strcmp(out[i].id.name, p->id.name) == 0) {
                    p->id.occurrence++;
                }
            }

            p->client        = id;
            p->port          = snd_seq_port_info_get_port(port);
            p->paced         = (snd_seq_client_info_get_type(client) == SND_SEQ_KERNEL_CLIENT)
                               && (snd_seq_client_info_get_card(client) >= 0); // notes §4
            count++;
        }
    }
    return count;
}

uint32_t synthlib_midi_alsa_count(bool inputs) {
    tAlsaPresent present[ALSA_PORT_MAX];
    uint32_t     count = 0;

    pthread_mutex_lock(&gPortMutex);
    count = present_locked(inputs, present, ALSA_PORT_MAX);
    pthread_mutex_unlock(&gPortMutex);
    return count;
}

// The registry's handle for a port, registering it if it is new. Called with gPortMutex held.
static MIDIEndpointRef register_locked(bool inputs, const tAlsaPort * id) {
    uint32_t        dir      = inputs ? 0u : 1u;
    MIDIEndpointRef endpoint = 0;

    for (uint32_t slot = 0; slot < gPortCount[dir]; slot++) {
        if ((gPorts[dir][slot].occurrence == id->occurrence) && (strcmp(gPorts[dir][slot].name, id->name) == 0)) {
            endpoint = slot + 1u;
            break;
        }
    }

    if ((endpoint == 0) && (gPortCount[dir] < ALSA_PORT_MAX)) {
        gPorts[dir][gPortCount[dir]] = *id;
        endpoint                     = ++gPortCount[dir];
    }
    return (endpoint == 0) ? 0 : (endpoint | (inputs ? ALSA_INPUT_BIT : ALSA_OUTPUT_BIT));
}

MIDIEndpointRef synthlib_midi_alsa_endpoint(bool inputs, uint32_t index) {
    tAlsaPresent    present[ALSA_PORT_MAX];
    MIDIEndpointRef endpoint = 0;

    pthread_mutex_lock(&gPortMutex);

    if (index < present_locked(inputs, present, ALSA_PORT_MAX)) {
        endpoint = register_locked(inputs, &present[index].id);
    }
    pthread_mutex_unlock(&gPortMutex);
    return endpoint;
}

static bool registered(MIDIEndpointRef endpoint, bool * input, tAlsaPort * port) {
    uint32_t slot = (endpoint & 0xFFFFu);
    bool     ok   = false;

    *input = (endpoint & ALSA_INPUT_BIT) != 0;

    if ((slot == 0) || ((endpoint & (ALSA_INPUT_BIT | ALSA_OUTPUT_BIT)) == 0)) {
        return false;
    }
    pthread_mutex_lock(&gPortMutex);

    if (slot <= gPortCount[*input ? 0 : 1]) {
        *port = gPorts[*input ? 0 : 1][slot - 1u];
        ok    = true;
    }
    pthread_mutex_unlock(&gPortMutex);
    return ok;
}

// Where `id` is now, if present
static bool find_present(bool input, const tAlsaPort * id, tAlsaPresent * found) {
    tAlsaPresent present[ALSA_PORT_MAX];
    uint32_t     count = 0;
    bool         ok    = false;

    pthread_mutex_lock(&gPortMutex);
    count = present_locked(input, present, ALSA_PORT_MAX);

    for (uint32_t i = 0; (i < count) && !ok; i++) {
        if ((present[i].id.occurrence == id->occurrence) && (strcmp(present[i].id.name, id->name) == 0)) {
            *found = present[i];
            ok     = true;
        }
    }

    pthread_mutex_unlock(&gPortMutex);
    return ok;
}

bool synthlib_midi_alsa_address(MIDIEndpointRef endpoint, bool * input, int * client, int * port, bool * paced) {
    tAlsaPort    id    = {0};
    tAlsaPresent found = {0};

    if (!registered(endpoint, input, &id) || !find_present(*input, &id, &found)) {
        return false;
    }
    *client = found.client;
    *port   = found.port;
    *paced  = found.paced;
    return true;
}

// notes §5
MIDIEndpointRef synthlib_midi_alsa_dest_for_source(MIDIEndpointRef src) {
    tAlsaPresent    dests[ALSA_PORT_MAX];
    tAlsaPort       id     = {0};
    tAlsaPresent    source = {0};
    bool            input  = false;
    uint32_t        count  = 0;
    int             chosen = -1;
    MIDIEndpointRef dest   = 0;

    if (!registered(src, &input, &id) || !input || !find_present(true, &id, &source)) {
        return 0;
    }
    pthread_mutex_lock(&gPortMutex);
    count = present_locked(false, dests, ALSA_PORT_MAX);

    for (uint32_t i = 0; i < count; i++) {   // the same port both ways, then the same client's first
        if ((dests[i].client == source.client) && (dests[i].port == source.port)) {
            chosen = (int)i;
            break;
        }

        if ((dests[i].client == source.client) && (chosen < 0)) {
            chosen = (int)i;
        }
    }

    for (uint32_t i = 0; (i < count) && (chosen < 0); i++) {   // else one of the same name
        if (strcmp(dests[i].id.name, source.id.name) == 0) {
            chosen = (int)i;
        }
    }

    if (chosen >= 0) {
        dest = register_locked(false, &dests[chosen].id);
    }
    pthread_mutex_unlock(&gPortMutex);
    return dest;
}

// notes §6
bool synthlib_midi_alsa_ports_changed(void) {
    static char  seen[2 * ALSA_PORT_MAX * (SYNTHLIB_MIDI_PORT_NAME_MAX + 16)];
    static bool  first   = true;
    static char  now[sizeof(seen)];
    tAlsaPresent present[ALSA_PORT_MAX];
    size_t       used    = 0;

    memset(now, 0, sizeof(now));
    pthread_mutex_lock(&gPortMutex);

    for (uint32_t dir = 0; dir < 2; dir++) {
        uint32_t count = present_locked(dir == 0, present, ALSA_PORT_MAX);

        for (uint32_t i = 0; i < count; i++) {
            used += (size_t)snprintf(now + used, sizeof(now) - used, "%s@%d:%d\n", present[i].id.name,
                                     present[i].client, present[i].port);
        }

        used += (size_t)snprintf(now + used, sizeof(now) - used, "|");
    }

    pthread_mutex_unlock(&gPortMutex);

    bool         changed = synthlib_midi_alsa_announced() || (!first && (memcmp(now, seen, sizeof(seen)) != 0));

    memcpy(seen, now, sizeof(seen));
    first = false;
    return changed;
}

void synthlib_midi_port_name(MIDIEndpointRef endpoint, char * out, size_t size) {
    tAlsaPort port  = {0};
    bool      input = false;

    if ((out == NULL) || (size == 0)) {
        return;
    }
    out[0] = '\0';

    if (registered(endpoint, &input, &port)) {
        snprintf(out, size, "%s", port.name);
    }
}

uint32_t synthlib_midi_port_names(bool inputs, char names[][SYNTHLIB_MIDI_PORT_NAME_MAX], uint32_t max) {
    uint32_t count   = synthlib_midi_alsa_count(inputs);
    uint32_t written = 0;

    for (uint32_t i = 0; (i < count) && (written < max); i++) {
        synthlib_midi_port_name(synthlib_midi_alsa_endpoint(inputs, i), names[written], SYNTHLIB_MIDI_PORT_NAME_MAX);

        if (names[written][0] != '\0') {
            written++;
        }
    }

    return written;
}

MIDIEndpointRef synthlib_midi_find_port(bool input, const char * name) {
    uint32_t count = synthlib_midi_alsa_count(input);

    if ((name == NULL) || (name[0] == '\0')) {
        return 0;
    }

    for (uint32_t i = 0; i < count; i++) {
        MIDIEndpointRef endpoint                          = synthlib_midi_alsa_endpoint(input, i);
        char            here[SYNTHLIB_MIDI_PORT_NAME_MAX] = {0};

        synthlib_midi_port_name(endpoint, here, sizeof(here));

        if (strcmp(here, name) == 0) {
            return endpoint;
        }
    }

    return 0;
}
