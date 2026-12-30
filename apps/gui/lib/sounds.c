#include "gui.h"

/* System sounds (README: Dźwięki systemowe): /GUI/SOUNDS.CFG says whether they play (ON=YES),
   how loud (VOLUME=0..100) and which WAV file goes with each event, EVENT=FILE, a name in
   /GUI/Sounds or a whole path, none for silence. The compositor reads it and starts
   /GUI/Core/Chime.bin with the event; a missing or broken file stays silent and goes to the
   system log. */

const char *const gui_sound_events[GUI_SOUND_EVENTS] = {"start", "lock", "unlock", "notification", "error",
                                                        "screenshot"};
const char *const gui_sound_event_names[GUI_SOUND_EVENTS] = {
    "The desktop starts", "The screen locks", "The screen unlocks", "A notification",
    "A program stops with an error", "A screenshot is saved"};
static const char *const usual_files[GUI_SOUND_EVENTS] = {"Start.wav", "Lock.wav", "Unlock.wav", "Notify.wav",
                                                          "Error.wav", "Shutter.wav"};

gui_sounds_t gui_sounds;

void sounds_defaults(void)
{
    gui_sounds.on = false;
    gui_sounds.volume = 70;
    for (unsigned i = 0; i < GUI_SOUND_EVENTS; ++i)
        text_copy(gui_sounds.file[i], usual_files[i], sizeof(gui_sounds.file[i]));
}

static void sounds_line(char *line)
{
    while (*line == ' ' || *line == '\t')
        ++line;
    if (!line[0] || line[0] == '#')
        return;
    char *value = line;
    while (*value && *value != '=')
        ++value;
    if (!*value)
    {
        gui_data_problem(GUI_SOUNDS_FILE, "not NAME=VALUE; skipped");
        return;
    }
    *value++ = '\0';
    while (*value == ' ')
        ++value;
    if (text_same_nocase(line, "ON"))
    {
        bool yes = text_same_nocase(value, "YES") || text_same(value, "1");
        if (!yes && !text_same_nocase(value, "NO") && !text_same(value, "0"))
            gui_data_problem(GUI_SOUNDS_FILE, "ON= takes YES or NO; the sounds stay off");
        gui_sounds.on = yes;
        return;
    }
    if (text_same_nocase(line, "VOLUME"))
    {
        uint32_t volume;
        if (text_parse_number(value, &volume) && volume <= 100)
            gui_sounds.volume = (uint8_t)volume;
        else
            gui_data_problem(GUI_SOUNDS_FILE, "VOLUME= takes 0 to 100; skipped");
        return;
    }
    for (unsigned i = 0; i < GUI_SOUND_EVENTS; ++i)
        if (text_same_nocase(line, gui_sound_events[i]))
        {
            if (text_length(value) >= sizeof(gui_sounds.file[i]))
                gui_data_problem(GUI_SOUNDS_FILE, "the file's name is too long; the usual sound stays");
            else
                text_copy(gui_sounds.file[i], text_same_nocase(value, "none") ? "" : value,
                          sizeof(gui_sounds.file[i]));
            return;
        }
    gui_data_problem(GUI_SOUNDS_FILE, "an unknown event; skipped");
}

void sounds_load(void)
{
    sounds_defaults();
    /* no file is the usual state: the sounds are off then and nothing is logged */
    fat32_entry_t entry;
    if (app_api->stat(GUI_SOUNDS_FILE, &entry) == FAT32_OK)
        (void)gui_data_lines(GUI_SOUNDS_FILE, sounds_line);
}

bool sounds_save(void)
{
    static char data[GUI_SOUND_EVENTS * 128 + 512];
    char *out = text_append(data, "# System sounds (Setup > Sound writes this file). ON=YES plays them; EVENT=FILE,\n"
                                  "# a WAV file in /GUI/Sounds or a whole path, none for silence.\n");
    out = text_append(text_append(text_append(out, "ON="), gui_sounds.on ? "YES" : "NO"), "\nVOLUME=");
    out = text_append(text_append_number(out, gui_sounds.volume), "\n");
    for (unsigned i = 0; i < GUI_SOUND_EVENTS; ++i)
    {
        out = text_append(text_append(out, gui_sound_events[i]), "=");
        out = text_append(text_append(out, gui_sounds.file[i][0] ? gui_sounds.file[i] : "none"), "\n");
    }
    (void)app_api->create_file(GUI_SOUNDS_FILE);
    return app_api->write_file(GUI_SOUNDS_FILE, (const uint8_t *)data, text_length(data)) == FAT32_OK;
}

int sound_event_index(const char *name)
{
    for (unsigned i = 0; i < GUI_SOUND_EVENTS; ++i)
        if (text_same_nocase(name, gui_sound_events[i]))
            return (int)i;
    return -1;
}

bool sound_event_path(unsigned event, char *path)
{
    if (event >= GUI_SOUND_EVENTS || !gui_sounds.file[event][0])
        return false;
    if (gui_sounds.file[event][0] == '/')
    {
        text_copy(path, gui_sounds.file[event], PATH_CAPACITY);
        return true;
    }
    return path_child(path, GUI_SOUNDS_FOLDER, gui_sounds.file[event]);
}
