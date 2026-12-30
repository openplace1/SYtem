#include "store_repo.h"
#include "lib/region.h"
#include "lib/heap.h"
#include "net/http.h"
#include "crypto.h"
#include "accounts.h"
#include "ui.h"

/* /GUI/Apps/Store.bin: SYStore, the app store of SYtem. SYtem's apps are in the signed
   repository on GitHub that /Store/REPOS.CFG names (README: SYStore, "Repozytorium na
   GitHubie"); the folder /Store may hold apps of its own too (the smoke disk's): each app has
   a folder ID with APP.CFG (name, developer, category, date, description...), LOGO.BMP,
   screenshots SHOT1.BMP to SHOT4.BMP and the program itself. Install copies the program to
   /GUI/Apps, where the desktop and the Start menu find it; Open starts it and Remove deletes it.
   The kernel gives this program, at this path only, the store ticket: every user may install
   with it, but only programs of /Store, which only administrators change.

   Tabs: Discover (search as you type, the featured app on a banner in the colors of its
   logo, important apps, the newest, categories, all apps), Categories,
   Updates (installed apps and drivers whose repository version is newer: Update, Update all)
   and Installed (Open, Remove).

   Drivers are apps of the category Drivers: found by the search, listed in Categories, with
   a page of their own. They come from /Store/Drivers/ID (DRIVER.CFG with Name, Developer,
   Version, File, Description and Line= of DRIVERS.CFG). Install, Update and Remove ask the
   kernel (driver_control DRIVER_INSTALL, DRIVER_REMOVE), which copies the file, changes
   DRIVERS.CFG, starts or stops the drivers and keeps /Drivers/STORE.CFG; it lets only an
   administrator's SYStore do it. The system's own drivers (PS2, RTC, CD, USB) are listed in
   the category too and are never removed. Store.bin drivers opens the category.

   An app's page: the logo with the name, the developer and the buttons, the screenshots,
   the description, the comments and at the bottom similar apps.
   Comments are kept on this computer only, in SYSTORE/ID.TXT of the user's home folder.

   /GUI/Apps/STORE.CFG records what the store installed, one line ID=PROGRAM.BIN VERSION;
   the kernel lets the store ticket write it and overwrite (update) the programs it names.

   Repositories (docs/STORE.TXT, store_repo.c): /Store/REPOS.CFG (administrators write it) has
   lines NAME=https://... [key=04...]. Each repository has INDEX.TXT with lines
   ID PROGRAM.BIN SHA256 [FILE[:SHA256]...], signed in INDEX.SIG when REPOS.CFG gives a key,
   and the folder ID with APP.CFG, the program and the files. The store downloads them into /Store/Net/ID (only its
   ticket may change that folder) and adds Sha256= and Repository= to APP.CFG; the kernel
   copies a program from there only when its SHA-256 is that one. Apps of /Store keep their
   ID: a repository cannot replace them. */

#define STORE_FOLDER "/Store"
#define NET_FOLDER STORE_FOLDER "/Net"
#define REPOS_FILE STORE_FOLDER "/REPOS.CFG"
#define REPO_LIMIT 8
#define INDEX_LIMIT (64u * 1024u)
#define CONFIG_LIMIT (32u * 1024u)
#define PROGRAM_LIMIT (2u * 1024u * 1024u) /* the kernel's limit of a program */
#define PICTURE_LIMIT (1024u * 1024u)
#define FILE_LIMIT 6 /* LOGO.BMP and screenshots of one app */
#define APPS_FOLDER "/GUI/Apps"
#define RECORD_FILE APPS_FOLDER "/STORE.CFG"
#define RECORD_LIMIT 48
#define APP_LIMIT 48 /* apps, the store's drivers and the system's */
#define SHOT_LIMIT 4
#define TEXT_CAPACITY 1600
#define COMMENT_LIMIT 40
#define COMMENT_CAPACITY 200
#define LOGO 128
#define CARD_LOGO 56
#define SHOT_W 336
#define SHOT_H 252
#define MARGIN 24
#define CARD_W 264  /* the narrowest card; on lists they share the row's width */
#define CARD_H 92
#define CARD_GAP 16
#define PILL_W 76   /* Get, Open, Update on a card */
#define PILL_H 28
#define QUERY_CAPACITY 40
#define STEP 8 /* pixels of one scroll step */
#define CONTENT_TOP 38

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW,
    .name = "SYStore",
    .keys = "bdlwyk",
    .colors = {0x1F6FEBu, 0x0B3D91u, 0x58A6FFu, 0xFFFFFFu, 0xF2CC60u, 0x0D1117u},
    .pixels = {
        "                                ",
        "                                ",
        "           wwwwwwwwww           ",
        "          ww        ww          ",
        "         ww          ww         ",
        "         w            w         ",
        "         w            w         ",
        "         w            w         ",
        "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "  bbllllllllllllllllllllllllbb  ",
        "  bbllllllllllllllllllllllllbb  ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbbbbb  ",
        "  bbbbbbbbbbwwwwwwwbbbbbbbbbbb  ",
        "  bbbbbbbbbwwwwwwwwwbbbbbbbbbb  ",
        "  bbbbbbbbwwwbbbbbbbbbbbbbbbbb  ",
        "  bbbbbbbbwwwbbbbbbbbbbbbbbbbb  ",
        "  bbbbbbbbbwwwwwwwwbbbbbbbbbbb  ",
        "  bbbbbbbbbbwwwwwwwwbbbbbbbbbb  ",
        "  bbbbbbbbbbbbbbbbwwwbbbbbbbbb  ",
        "  bbbbbbbbbbbbbbbbwwwbbbbbbbbb  ",
        "  bbbbbbbbwwwwwwwwwwbbbbbbbbbb  ",
        "  bbbbbbbbbwwwwwwwwbbbbbbbbbbb  ",
        "  bbbbbbbbbbbbbbbbbbbbbbbbyybb  ",
        "  bbbbbbbbbbbbbbbbbbbbbbbyyyyb  ",
        "  dbbbbbbbbbbbbbbbbbbbbbbyyyyd  ",
        "   dddddddddddddddddddddddyydd  ",
        "                                ",
        "                                ",
        "                                ",
        "                                ",
    },
};

typedef struct
{
    char id[9];
    char name[32];
    char developer[40];
    char category[20];
    char version[12];
    char added[20]; /* YYYY-MM-DD HH:MM, so text order is time order */
    char tagline[64];
    char program[13];
    char similar[64];
    char permissions[64]; /* Permissions=: network, files, sound, clipboard */
    char folder[24];      /* /Store/ID or /Store/Net/ID */
    char repo[32];        /* Repository=: the repository it came from, for downloaded apps */
    bool signed_repo;     /* Signed=yes: that repository signs its index (docs/STORE.TXT) */
    bool important;
    uint32_t size;
    char text[TEXT_CAPACITY];
    char changes[480]; /* Changes=: what the version brings, one line each */
    uint32_t *logo; /* LOGO x LOGO and CARD_LOGO x CARD_LOGO pixels in the picture memory */
    uint32_t *small;
    bool has_logo;
    uint32_t tint; /* the logo's main color (or one of the name's): banners and chips */
    int driver;    /* 1 + the index in store_drivers, DRIVER_SYSTEM, or 0 for an app */
} store_app_t;

#define DRIVER_SYSTEM (-1) /* a driver SYtem needs: listed, never removed */
#define DRIVER_TINT 0x0E7D90u /* of icons/Drivers.svg */

typedef struct
{
    char date[20];
    char author[32];
    char text[COMMENT_CAPACITY];
} comment_t;

enum
{
    VIEW_LIST,
    VIEW_APP,
    VIEW_CATEGORY
};

enum
{
    TAB_DISCOVER,
    TAB_CATEGORIES,
    TAB_UPDATES,
    TAB_INSTALLED
};

enum
{
    HIT_APP = 1,  /* value: app */
    HIT_CATEGORY, /* value: index in categories */
    HIT_BACK,
    HIT_INSTALL,
    HIT_OPEN,
    HIT_REMOVE,
    HIT_SHOT,     /* value: screenshot */
    HIT_COMMENT,
    HIT_DELETE,   /* value: comment */
    HIT_UPDATE,   /* value: app */
    HIT_UPDATE_ALL,
    HIT_OPEN_APP, /* value: app (a row of Installed) */
    HIT_REMOVE_APP,
    HIT_GET,      /* value: app: Get (install), Update or Open of a card */
    HIT_SEARCH,
    HIT_SORT,     /* value: SORT_* */
    HIT_NOTIFY,   /* the switch of notices about updates at sign-in */
    HIT_AUTO,     /* the switch of updates installed at sign-in */
    HIT_FILTER    /* value: index in categories, -1 all: the results of a search */
};

/* How lists of apps are ordered (README: SYStore): the repository's order, by name, the newest
   first, the smallest first; the choice stays in SYSTORE/STORE.CFG of the home folder */
enum
{
    SORT_STORE,
    SORT_NAME,
    SORT_NEWEST,
    SORT_SIZE,
    SORT_COUNT
};
static const char *const sort_names[SORT_COUNT] = {"Featured", "Name", "Newest", "Size"};
static int sort_order;
static int result_filter = -1;
static bool checking; /* Store.bin check: only counts the updates, without a window */
#define CHECK_DELAY_MS 5000u /* how long Store.bin check waits after the sign-in */

typedef struct
{
    rect_t area; /* in the content, before scrolling */
    uint8_t kind;
    int value;
} hit_t;

#define HIT_LIMIT 256 /* every card has two: the card and its pill */

static store_app_t apps[APP_LIMIT];
static int app_count;
static char categories[10][20];
static int category_count;
static ui_widget_t widgets[8];
static ui_widget_t *tabs, *content, *bar, *status;
static scroll_t scroll;
static int view = VIEW_LIST;
static int current = -1;      /* the app of VIEW_APP */
static int category = -1;     /* the category of VIEW_CATEGORY */
static int previous_view = VIEW_LIST;
static int content_height;
static hit_t hits[HIT_LIMIT];
static int hit_count;
static int hover_kind = 0, hover_value = -1;
static int zoomed = -1;       /* a screenshot shown large */
static gui_image_t shots[SHOT_LIMIT];
static uint32_t *shot_pixels[SHOT_LIMIT];
static uint32_t *big; /* the zoomed screenshot */

/* Pictures do not fit the program's own memory: they live in one block of shared memory,
   made when the program starts. Logos take a part for each app, the screenshots and the
   zoomed screenshot the rest. */
#define ZOOM_W 760
#define ZOOM_H 560
#define LOGO_WORDS (LOGO * LOGO + CARD_LOGO * CARD_LOGO)
#define PICTURE_BYTES ((APP_LIMIT * LOGO_WORDS + SHOT_LIMIT * SHOT_W * SHOT_H + ZOOM_W * ZOOM_H) * 4u)
static uint32_t *pictures;

static bool make_picture_memory(void)
{
    uintptr_t address = 0;
    if (app_api->shm_create(PICTURE_BYTES, 0, &address) < 0)
        return false;
    pictures = (uint32_t *)address;
    uint32_t *next = pictures + APP_LIMIT * LOGO_WORDS;
    for (int i = 0; i < SHOT_LIMIT; ++i, next += SHOT_W * SHOT_H)
        shot_pixels[i] = next;
    big = next;
    return true;
}
static int shot_w[SHOT_LIMIT], shot_h[SHOT_LIMIT];
static int shot_count;
static comment_t comments[COMMENT_LIMIT];
static int comment_count;
static char status_text[160];
static char home[PATH_CAPACITY];
static char user_name[32];

static const char *const tab_names[] = {"Discover", "Categories", "Updates", "Installed"};
#define TAB_COUNT 4

/* What the store installed: /GUI/Apps/STORE.CFG */
typedef struct
{
    char id[9];
    char program[13];
    char version[12];
} record_t;

static record_t records[RECORD_LIMIT];
static int record_count;

/* Reading the repository */

static store_app_t *reading;
static bool paragraph; /* an empty Text= line came */

static void app_line(char *line)
{
    if (line[0] == '#')
        return;
    char *value = line;
    while (*value && *value != '=')
        ++value;
    if (!*value)
        return;
    *value++ = '\0';
    store_app_t *a = reading;
    if (text_same_nocase(line, "Name"))
        text_copy(a->name, value, sizeof(a->name));
    else if (text_same_nocase(line, "Developer"))
        text_copy(a->developer, value, sizeof(a->developer));
    else if (text_same_nocase(line, "Category"))
        text_copy(a->category, value, sizeof(a->category));
    else if (text_same_nocase(line, "Version"))
        text_copy(a->version, value, sizeof(a->version));
    else if (text_same_nocase(line, "Added"))
        text_copy(a->added, value, sizeof(a->added));
    else if (text_same_nocase(line, "Tagline"))
        text_copy(a->tagline, value, sizeof(a->tagline));
    else if (text_same_nocase(line, "Program"))
        text_copy(a->program, value, sizeof(a->program));
    else if (text_same_nocase(line, "Similar"))
        text_copy(a->similar, value, sizeof(a->similar));
    else if (text_same_nocase(line, "Permissions"))
        text_copy(a->permissions, value, sizeof(a->permissions));
    else if (text_same_nocase(line, "Repository"))
        text_copy(a->repo, value, sizeof(a->repo));
    else if (text_same_nocase(line, "Signed"))
        a->signed_repo = text_same_nocase(value, "yes");
    else if (text_same_nocase(line, "Important"))
        a->important = text_same_nocase(value, "yes");
    else if (text_same_nocase(line, "Changes") && value[0])
    {
        unsigned used = text_length(a->changes);
        if (used + text_length(value) + 2 < sizeof(a->changes))
            text_append(text_append(a->changes + used, used ? "\n" : ""), value);
    }
    else if (text_same_nocase(line, "Text"))
    {
        /* Text= lines make the description: each goes on with the paragraph, an empty one
           starts the next paragraph (lines of a file are read up to 255 characters) */
        unsigned used = text_length(a->text);
        if (!value[0])
            paragraph = used > 0;
        else
        {
            const char *join = !used ? "" : (paragraph ? "\n\n" : " ");
            paragraph = false;
            if (used + text_length(join) < sizeof(a->text))
                text_append(a->text + used, join);
            used = text_length(a->text);
            text_copy(a->text + used, value, sizeof(a->text) - used);
        }
    }
}

static void make_path(char *path, const store_app_t *a, const char *file)
{
    text_append(text_append(text_append(path, a->folder), "/"), file);
}

static void read_logo(store_app_t *a)
{
    char path[PATH_CAPACITY];
    make_path(path, a, "LOGO.BMP");
    gui_image_t image;
    if (checking || !pictures || image_load(path, &image))
        return;
    uint32_t *place = pictures + (a - apps) * LOGO_WORDS;
    a->logo = place;
    a->small = place + LOGO * LOGO;
    image_scale(&image, a->logo, LOGO, LOGO, LOGO);
    image_scale(&image, a->small, CARD_LOGO, CARD_LOGO, CARD_LOGO);
    image_free(&image);
    a->has_logo = true;
}

static uint32_t mix(uint32_t a, uint32_t b, unsigned t);
static unsigned lightness(uint32_t color);

/* Apps without a logo get a color of the name; logos give theirs, colorful pixels counting most */
static uint32_t name_tint(const char *name)
{
    static const uint32_t palette[] = {0x2F6FEBu, 0x8B5CF6u, 0xE5484Du, 0x12A594u,
                                       0xE0870Bu, 0x0EA5E9u, 0xD6409Fu, 0x46A758u};
    uint32_t hash = 2166136261u;
    for (; *name; ++name)
        hash = (hash ^ (uint8_t)*name) * 16777619u;
    return palette[hash % 8u];
}

static void pick_tint(store_app_t *a)
{
    a->tint = name_tint(a->name);
    if (!a->has_logo)
        return;
    uint64_t r = 0, g = 0, b = 0, weight = 0;
    for (int i = 0; i < CARD_LOGO * CARD_LOGO; i += 3)
    {
        uint32_t p = a->small[i];
        int pr = (int)(p >> 16 & 255u), pg = (int)(p >> 8 & 255u), pb = (int)(p & 255u);
        int high = pr > pg ? (pr > pb ? pr : pb) : (pg > pb ? pg : pb);
        int low = pr < pg ? (pr < pb ? pr : pb) : (pg < pb ? pg : pb);
        uint32_t w = (uint32_t)(high - low) * (uint32_t)(high - low) / 16u + 1u;
        r += (uint64_t)pr * w;
        g += (uint64_t)pg * w;
        b += (uint64_t)pb * w;
        weight += w;
    }
    int cr = (int)(r / weight), cg = (int)(g / weight), cb = (int)(b / weight);
    int gray = (cr * 3 + cg * 6 + cb) / 10;
    cr = gray + (cr - gray) * 8 / 5;
    cg = gray + (cg - gray) * 8 / 5;
    cb = gray + (cb - gray) * 8 / 5;
    cr = cr < 0 ? 0 : cr > 255 ? 255 : cr;
    cg = cg < 0 ? 0 : cg > 255 ? 255 : cg;
    cb = cb < 0 ? 0 : cb > 255 ? 255 : cb;
    uint32_t color = (uint32_t)cr << 16 | (uint32_t)cg << 8 | (uint32_t)cb;
    /* white text must stay readable on it, and it must not be gray mud */
    unsigned light = lightness(color);
    if (light > 140)
        color = mix(color, 0x000000u, light - 140u > 120u ? 120u : light - 140u);
    else if (light < 40)
        color = mix(color, a->tint, 140);
    a->tint = color;
}

static void add_category(const char *name)
{
    for (int i = 0; i < category_count; ++i)
        if (text_same_nocase(categories[i], name))
            return;
    if (category_count < 10 && name[0])
        text_copy(categories[category_count++], name, sizeof(categories[0]));
}

/* list() visits entries one by one; each folder becomes an app when its APP.CFG reads. The
   folders of /Store come first, so a downloaded app never takes the ID of one of them. */
static const char *listing = STORE_FOLDER;
static bool listing_net;

static void list_visit(const fat32_entry_t *entry)
{
    if (!entry->directory || entry->name[0] == '.' || app_count >= APP_LIMIT)
        return;
    if (!listing_net && (text_same_nocase(entry->name, "Net") || text_same_nocase(entry->name, "Drivers")))
        return;
    for (int i = 0; i < app_count; ++i)
        if (text_same_nocase(apps[i].id, entry->name))
            return;
    store_app_t *a = &apps[app_count];
    *a = (store_app_t){0};
    text_copy(a->id, entry->name, sizeof(a->id));
    text_append(text_append(text_append(a->folder, listing), "/"), a->id);
    ++app_count;
}

static void add_drivers(void);

static void load_store(void)
{
    app_count = 0;
    category_count = 0;
    listing = STORE_FOLDER;
    if (app_api->list(STORE_FOLDER, list_visit) != FAT32_OK)
        return;
    listing = NET_FOLDER;
    listing_net = true;
    (void)app_api->list(NET_FOLDER, list_visit);
    listing = STORE_FOLDER;
    listing_net = false;
    int kept = 0;
    for (int i = 0; i < app_count; ++i)
    {
        store_app_t *a = &apps[kept];
        if (kept != i)
            *a = apps[i];
        char path[PATH_CAPACITY];
        make_path(path, a, "APP.CFG");
        reading = a;
        paragraph = false;
        if (!text_file_lines(path, app_line) || !a->name[0] || !a->program[0])
            continue;
        if (!a->developer[0])
            text_copy(a->developer, "Unknown developer", sizeof(a->developer));
        if (!a->category[0])
            text_copy(a->category, "Other", sizeof(a->category));
        make_path(path, a, a->program);
        fat32_entry_t entry;
        if (app_api->stat(path, &entry) != FAT32_OK)
            continue;
        a->size = entry.size;
        read_logo(a);
        pick_tint(a);
        add_category(a->category);
        ++kept;
    }
    app_count = kept;
    add_drivers();
}

/* The record of installed versions */

static void record_line(char *line)
{
    if (line[0] == '#' || record_count >= RECORD_LIMIT)
        return;
    char *value = line;
    while (*value && *value != '=')
        ++value;
    if (!*value)
        return;
    *value++ = '\0';
    record_t *r = &records[record_count];
    *r = (record_t){0};
    text_copy(r->id, line, sizeof(r->id));
    char *cursor = value;
    text_copy(r->program, text_word(&cursor), sizeof(r->program));
    text_copy(r->version, text_word(&cursor), sizeof(r->version));
    if (r->id[0] && r->program[0])
        ++record_count;
}

static void load_records(void)
{
    record_count = 0;
    (void)text_file_lines(RECORD_FILE, record_line);
}

static bool save_records(void)
{
    static char text[RECORD_LIMIT * 40 + 96];
    char *end = text_append(text, "# SYStore: the programs it installed, ID=PROGRAM.BIN VERSION\n");
    for (int i = 0; i < record_count; ++i)
        end = text_append(text_append(text_append(text_append(text_append(text_append(end, records[i].id), "="),
                                                                records[i].program), " "), records[i].version), "\n");
    return app_api->write_file(RECORD_FILE, (const uint8_t *)text, (uint32_t)(end - text)) == FAT32_OK;
}

/* Drivers of the store */

#define DRIVER_FOLDER STORE_FOLDER "/Drivers"
#define DRIVER_RECORD "/Drivers/STORE.CFG"
#define STORE_DRIVER_LIMIT 16

typedef struct
{
    char id[9];
    char name[40];
    char developer[32];
    char version[12];
    char installed[12]; /* the version on this computer; empty when it is not installed */
    char names[48];     /* the drivers its lines add: NETA, NETB */
    char devices[64];   /* the PCI devices of its lines: 1969:2060, 1969:2062 */
    char description[200];
} store_driver_t;

static store_driver_t store_drivers[STORE_DRIVER_LIMIT];
static int store_driver_count;
static store_driver_t *reading_driver;

static void driver_folder_visit(const fat32_entry_t *entry)
{
    if (entry->directory && entry->name[0] != '.' && store_driver_count < STORE_DRIVER_LIMIT)
    {
        store_driver_t *d = &store_drivers[store_driver_count++];
        *d = (store_driver_t){0};
        text_copy(d->id, entry->name, sizeof(d->id));
    }
}

static bool starts_nocase(const char *text, const char *prefix);

static void driver_line(char *line)
{
    store_driver_t *d = reading_driver;
    char *value = line;
    while (*value && *value != '=')
        ++value;
    if (!*value)
        return;
    *value++ = '\0';
    if (text_same_nocase(line, "Name"))
        text_copy(d->name, value, sizeof(d->name));
    else if (text_same_nocase(line, "Developer"))
        text_copy(d->developer, value, sizeof(d->developer));
    else if (text_same_nocase(line, "Version"))
        text_copy(d->version, value, sizeof(d->version));
    else if (text_same_nocase(line, "Description"))
        text_copy(d->description, value, sizeof(d->description));
    else if (text_same_nocase(line, "Line"))
    {
        /* NAME=/Drivers/FILE ...: the name goes on the list */
        char name[16];
        unsigned n = 0;
        while (value[n] && value[n] != '=' && n + 1 < sizeof(name))
        {
            name[n] = value[n];
            ++n;
        }
        name[n] = '\0';
        unsigned used = text_length(d->names);
        if (used + n + 3 < sizeof(d->names))
            text_append(text_append(d->names + used, used ? ", " : ""), name);
        /* PCI=VVVV:DDDD of the line: the devices on its page */
        for (const char *at = value; *at; ++at)
            if (starts_nocase(at, " PCI="))
            {
                char device[16];
                unsigned k = 0;
                for (at += 5; *at && *at != ' ' && k + 1 < sizeof(device); ++at)
                    device[k++] = *at;
                device[k] = '\0';
                used = text_length(d->devices);
                if (k && used + k + 3 < sizeof(d->devices))
                    text_append(text_append(d->devices + used, used ? ", " : ""), device);
                break;
            }
    }
}

/* /Drivers/STORE.CFG: ID=VERSION FILE NAME,NAME */
static void driver_record_line(char *line)
{
    if (line[0] == '#')
        return;
    char *value = line;
    while (*value && *value != '=')
        ++value;
    if (!*value)
        return;
    *value++ = '\0';
    for (int i = 0; i < store_driver_count; ++i)
        if (text_same_nocase(store_drivers[i].id, line))
        {
            char *cursor = value;
            text_copy(store_drivers[i].installed, text_word(&cursor), sizeof(store_drivers[i].installed));
        }
}

static void load_drivers(void)
{
    store_driver_count = 0;
    if (app_api->list(DRIVER_FOLDER, driver_folder_visit) != FAT32_OK)
        return;
    int kept = 0;
    for (int i = 0; i < store_driver_count; ++i)
    {
        store_driver_t *d = &store_drivers[kept];
        if (kept != i)
            *d = store_drivers[i];
        char path[PATH_CAPACITY];
        text_append(text_append(text_append(path, DRIVER_FOLDER "/"), d->id), "/DRIVER.CFG");
        reading_driver = d;
        if (!text_file_lines(path, driver_line) || !d->name[0] || !d->names[0])
            continue;
        if (!d->version[0])
            text_copy(d->version, "1.0", sizeof(d->version));
        ++kept;
    }
    store_driver_count = kept;
    (void)text_file_lines(DRIVER_RECORD, driver_record_line);
}

/* The drivers as apps of the category Drivers, after the apps: those of /Store/Drivers, then
   the system's own (README: SYStore, Drivers) */
static void add_drivers(void)
{
    load_drivers();
    static const char *const system_drivers[][3] = {
        {"PS2", "Keyboard and mouse (PS/2)", "Reads the keyboard and the mouse of the PS/2 ports, also those of laptops."},
        {"RTC", "Clock", "Keeps the date and the time of the computer's clock."},
        {"CD", "CD and DVD drives", "Reads CDs and DVDs of ATAPI drives."},
        {"USB", "USB controllers and devices", "Drives USB controllers (UHCI, EHCI, xHCI) and keyboards, mice and disks on them."}};
    int total = store_driver_count + (int)(sizeof(system_drivers) / sizeof(system_drivers[0]));
    for (int i = 0; i < total && app_count < APP_LIMIT; ++i)
    {
        store_app_t *a = &apps[app_count];
        *a = (store_app_t){0};
        if (i < store_driver_count)
        {
            const store_driver_t *d = &store_drivers[i];
            text_copy(a->id, d->id, sizeof(a->id));
            text_copy(a->name, d->name, sizeof(a->name));
            text_copy(a->developer, d->developer[0] ? d->developer : "Unknown developer", sizeof(a->developer));
            text_copy(a->version, d->version, sizeof(a->version));
            text_copy(a->text, d->description, sizeof(a->text));
            text_append(text_append(a->folder, DRIVER_FOLDER "/"), d->id);
            a->driver = 1 + i;
        }
        else
        {
            const char *const *s = system_drivers[i - store_driver_count];
            text_copy(a->id, s[0], sizeof(a->id));
            text_copy(a->name, tr(s[1]), sizeof(a->name));
            text_copy(a->developer, "SYtem", sizeof(a->developer));
            text_copy(a->text, tr(s[2]), sizeof(a->text));
            a->driver = DRIVER_SYSTEM;
        }
        /* an ID of an app comes first */
        bool taken = false;
        for (int k = 0; k < app_count && !taken; ++k)
            taken = text_same_nocase(apps[k].id, a->id);
        if (taken)
            continue;
        text_copy(a->category, "Drivers", sizeof(a->category));
        a->tint = DRIVER_TINT;
        add_category(a->category);
        ++app_count;
    }
}

static const store_driver_t *driver_of(const store_app_t *a)
{
    return a->driver > 0 && a->driver <= store_driver_count ? &store_drivers[a->driver - 1] : 0;
}

static const char *version_of(const store_app_t *a)
{
    return a->version[0] ? a->version : "1.0";
}

static record_t *record_of(const store_app_t *a)
{
    if (a->driver)
        return 0;
    for (int i = 0; i < record_count; ++i)
        if (text_same_nocase(records[i].id, a->id))
            return &records[i];
    return 0;
}

/* The history of this user's installs, updates and removals: SYSTORE/HISTORY.TXT of the home
   folder, a line "YYYY-MM-DD HH:MM|WHAT|NAME|VERSION" each, the newest last, at most
   HISTORY_KEPT lines (the Updates tab shows the newest HISTORY_SHOWN) */
#define HISTORY_KEPT 40
#define HISTORY_SHOWN 6
enum
{
    DONE_INSTALL = 'I',
    DONE_UPDATE = 'U',
    DONE_REMOVE = 'R'
};
typedef struct
{
    char when[20];
    char what;
    char name[40];
    char version[16];
} history_t;
static history_t history[HISTORY_KEPT];
static int history_count;

static void history_path(char *path)
{
    text_append(text_append(path, home), "/SYSTORE/HISTORY.TXT");
}

static void history_line(char *line)
{
    char *parts[4] = {line, 0, 0, 0};
    for (int i = 1; i < 4; ++i)
    {
        char *bar = parts[i - 1];
        while (*bar && *bar != '|')
            ++bar;
        if (!*bar)
            return;
        *bar = '\0';
        parts[i] = bar + 1;
    }
    if (history_count == HISTORY_KEPT)
    {
        for (int i = 1; i < HISTORY_KEPT; ++i)
            history[i - 1] = history[i];
        --history_count;
    }
    history_t *h = &history[history_count++];
    text_copy(h->when, parts[0], sizeof(h->when));
    h->what = parts[1][0];
    text_copy(h->name, parts[2], sizeof(h->name));
    text_copy(h->version, parts[3], sizeof(h->version));
}

static void load_history(void)
{
    history_count = 0;
    char path[PATH_CAPACITY];
    history_path(path);
    (void)text_file_lines(path, history_line);
}

static char *two_digits(char *end, unsigned value)
{
    *end++ = (char)('0' + value / 10 % 10);
    *end++ = (char)('0' + value % 10);
    *end = '\0';
    return end;
}

static void note_history(char what, const char *name, const char *version)
{
    rtc_time_t now = {0};
    (void)app_api->rtc_read(&now);
    char line[100], *end = text_append_number(line, now.year);
    end = two_digits(text_append(two_digits(text_append(end, "-"), now.month), "-"), now.day);
    end = two_digits(text_append(two_digits(text_append(end, " "), now.hour), ":"), now.minute);
    char kind[2] = {what, '\0'};
    end = text_append(text_append(text_append(text_append(text_append(text_append(end, "|"), kind), "|"), name), "|"), version);
    history_line(line);
    /* the file again, from the list: an old line drops out at the top */
    static char data[HISTORY_KEPT * 90];
    char *out = data;
    for (int i = 0; i < history_count; ++i)
    {
        char k[2] = {history[i].what, '\0'};
        out = text_append(text_append(text_append(text_append(text_append(text_append(text_append(out, history[i].when), "|"), k), "|"),
                                                  history[i].name), "|"), history[i].version);
        out = text_append(out, "\n");
    }
    char path[PATH_CAPACITY];
    text_append(text_append(path, home), "/SYSTORE");
    (void)app_api->make_directory(path);
    history_path(path);
    (void)app_api->write_file(path, (const uint8_t *)data, (uint32_t)(out - data));
}

/* After an install or update: the record names the app with its version */
static void remember(const store_app_t *a)
{
    record_t *r = record_of(a);
    if (!r && record_count < RECORD_LIMIT)
        r = &records[record_count++];
    if (!r)
        return;
    text_copy(r->id, a->id, sizeof(r->id));
    text_copy(r->program, a->program, sizeof(r->program));
    text_copy(r->version, version_of(a), sizeof(r->version));
    (void)save_records();
}

static void forget(const store_app_t *a)
{
    record_t *r = record_of(a);
    if (!r)
        return;
    *r = records[--record_count];
    (void)save_records();
}

/* State of an app on this computer */

static void installed_path(char *path, const store_app_t *a)
{
    text_append(text_append(path, APPS_FOLDER "/"), a->program);
}

static bool installed(const store_app_t *a)
{
    if (a->driver)
        return a->driver == DRIVER_SYSTEM || (driver_of(a) && driver_of(a)->installed[0]);
    char path[PATH_CAPACITY];
    installed_path(path, a);
    return file_exists(path, 0);
}

/* An installed app whose repository version is another than the recorded one; without a
   record (installed before the record), one whose file is not as large as the repository's */
static bool has_update(const store_app_t *a)
{
    if (!installed(a))
        return false;
    if (a->driver)
        return driver_of(a) && !text_same(driver_of(a)->installed, driver_of(a)->version);
    const record_t *r = record_of(a);
    if (r)
        return !text_same(r->version, version_of(a));
    char path[PATH_CAPACITY];
    installed_path(path, a);
    fat32_entry_t entry;
    return app_api->stat(path, &entry) == FAT32_OK && entry.size != a->size;
}

static int update_count(void)
{
    int count = 0;
    for (int i = 0; i < app_count; ++i)
        count += has_update(&apps[i]);
    return count;
}

static int find_app(const char *id)
{
    for (int i = 0; i < app_count; ++i)
        if (text_same_nocase(apps[i].id, id))
            return i;
    return -1;
}

static int count_in(const char *name)
{
    int count = 0;
    for (int i = 0; i < app_count; ++i)
        count += text_same_nocase(apps[i].category, name);
    return count;
}

static void say(const char *text)
{
    text_copy(status_text, text, sizeof(status_text));
    ui_set_text(status, status_text);
}

static void say_default(void)
{
    char text[160];
    int local = 0, net = 0;
    const char *repo = "";
    for (int i = 0; i < app_count; ++i)
        if (!apps[i].driver && apps[i].repo[0])
        {
            ++net;
            repo = apps[i].repo;
        }
        else
            local += !apps[i].driver;
    /* SYtem's own apps come from its repository on GitHub; /Store may have apps of its own */
    char *end = text;
    *end = '\0';
    if (net)
        end = text_append(text_append(text_append_number(end, (uint32_t)net), tr(" app(s) from the repository ")), repo);
    if (local || !net)
        end = text_append(text_append_number(text_append(end, net ? ", " : ""), (uint32_t)local),
                          tr(" app(s) in /Store"));
    int updates = update_count();
    if (updates)
        text_append(text_append_number(text_append(end, ", "), (uint32_t)updates), updates == 1 ? " update" : " updates");
    say(text);
}

/* Comments */

static void comments_path(char *path, const store_app_t *a, bool folder)
{
    char *end = text_append(path, home);
    end = text_append(end, "/SYSTORE");
    if (!folder)
        text_append(text_append(text_append(end, "/"), a->id), ".TXT");
}

/* The user's choices: SYSTORE/STORE.CFG of the home folder, SORT= and NOTIFY= lines */
static bool notify_updates = true; /* Store.bin check at sign-in tells of updates */
static bool auto_updates;          /* AUTO=ON: Store.bin check installs the apps' updates itself */

static void preferences_path(char *path)
{
    text_append(text_append(path, home), "/SYSTORE/STORE.CFG");
}

static void preference_line(char *line)
{
    if (text_starts_with(line, "SORT="))
        for (int i = 0; i < SORT_COUNT; ++i)
            if (text_same_nocase(line + 5, sort_names[i]))
                sort_order = i;
    if (text_starts_with(line, "NOTIFY="))
        notify_updates = !text_same_nocase(line + 7, "OFF");
    if (text_starts_with(line, "AUTO="))
        auto_updates = text_same_nocase(line + 5, "ON");
}

static void load_preferences(void)
{
    char path[PATH_CAPACITY];
    preferences_path(path);
    (void)text_file_lines(path, preference_line);
}

static void save_preferences(void)
{
    char data[96], *end = text_append(text_append(data, "SORT="), sort_names[sort_order]);
    end = text_append(text_append(end, "\nNOTIFY="), notify_updates ? "ON\n" : "OFF\n");
    end = text_append(text_append(end, "AUTO="), auto_updates ? "ON\n" : "OFF\n");
    char path[PATH_CAPACITY];
    text_append(text_append(path, home), "/SYSTORE");
    (void)app_api->make_directory(path);
    preferences_path(path);
    (void)app_api->write_file(path, (const uint8_t *)data, (uint32_t)(end - data));
}

static void comment_line(char *line)
{
    if (comment_count >= COMMENT_LIMIT)
        return;
    char *parts[3] = {line, 0, 0};
    for (int p = 1; p < 3; ++p)
    {
        char *bar_at = parts[p - 1];
        while (*bar_at && *bar_at != '|')
            ++bar_at;
        if (!*bar_at)
            return;
        *bar_at = '\0';
        parts[p] = bar_at + 1;
    }
    comment_t *c = &comments[comment_count++];
    text_copy(c->date, parts[0], sizeof(c->date));
    text_copy(c->author, parts[1], sizeof(c->author));
    text_copy(c->text, parts[2], sizeof(c->text));
}

static void load_comments(const store_app_t *a)
{
    comment_count = 0;
    char path[PATH_CAPACITY];
    comments_path(path, a, false);
    (void)text_file_lines(path, comment_line);
}

static bool save_comments(const store_app_t *a)
{
    static char data[COMMENT_LIMIT * (COMMENT_CAPACITY + 60)];
    char *end = data;
    for (int i = 0; i < comment_count; ++i)
    {
        end = text_append(text_append(text_append(text_append(end, comments[i].date), "|"), comments[i].author), "|");
        end = text_append(text_append(end, comments[i].text), "\n");
    }
    char path[PATH_CAPACITY];
    comments_path(path, a, true);
    (void)app_api->make_directory(path);
    comments_path(path, a, false);
    if (!comment_count)
        return app_api->remove(path, false) == FAT32_OK || !file_exists(path, 0);
    return app_api->write_file(path, (const uint8_t *)data, (uint32_t)(end - data)) == FAT32_OK;
}

/* Screenshots of the open app */

static void free_shots(void)
{
    for (int i = 0; i < shot_count; ++i)
        image_free(&shots[i]);
    shot_count = 0;
}

static void load_shots(const store_app_t *a)
{
    free_shots();
    for (int i = 0; i < SHOT_LIMIT; ++i)
    {
        char name[16];
        text_append(text_append_number(text_append(name, "SHOT"), (uint32_t)i + 1), ".BMP");
        char path[PATH_CAPACITY];
        make_path(path, a, name);
        if (image_load(path, &shots[shot_count]))
            continue;
        gui_image_t *image = &shots[shot_count];
        /* fitted into SHOT_W x SHOT_H, keeping the shape */
        int w = SHOT_W, h = image->height * SHOT_W / (image->width ? image->width : 1);
        if (h > SHOT_H)
        {
            h = SHOT_H;
            w = image->width * SHOT_H / (image->height ? image->height : 1);
        }
        shot_w[shot_count] = w > 0 ? w : 1;
        shot_h[shot_count] = h > 0 ? h : 1;
        image_scale(image, shot_pixels[shot_count], shot_w[shot_count], shot_h[shot_count], shot_w[shot_count]);
        ++shot_count;
    }
}

/* Drawing: positions are computed while drawing, so the hits match what shows */

static int view_top;   /* content y of the window's first row */
static rect_t area;    /* the canvas in the window */

static void add_hit(int x, int y, int w, int h, uint8_t kind, int value)
{
    if (hit_count < HIT_LIMIT)
        hits[hit_count++] = (hit_t){.area = {x, y, w, h}, .kind = kind, .value = value};
}

static bool hovered(uint8_t kind, int value)
{
    return hover_kind == kind && hover_value == value;
}

/* Content coordinates to the window */
#define WX(v) (area.x + (v))
#define WY(v) (area.y + (v) - view_top)

/* Colors: t/255 of the way from a to b, and how light a color looks (0 to 255) */
static uint32_t mix(uint32_t a, uint32_t b, unsigned t)
{
    uint32_t r = ((a >> 16 & 255u) * (255u - t) + (b >> 16 & 255u) * t) / 255u;
    uint32_t g = ((a >> 8 & 255u) * (255u - t) + (b >> 8 & 255u) * t) / 255u;
    uint32_t bl = ((a & 255u) * (255u - t) + (b & 255u) * t) / 255u;
    return r << 16 | g << 8 | bl;
}

static unsigned lightness(uint32_t color)
{
    return ((color >> 16 & 255u) * 3u + (color >> 8 & 255u) * 6u + (color & 255u)) / 10u;
}

static bool dark_theme(void)
{
    return lightness(theme->window) < 110u;
}

/* Cards and fields stand out from the page: lighter in dark themes, white in light ones */
static uint32_t card_color(bool over)
{
    if (dark_theme())
        return mix(theme->window, 0xFFFFFFu, over ? 26 : 14);
    return over ? mix(theme->field, theme->accent, 12) : theme->field;
}

/* Text in a chip of a color: dark on light themes, light on dark ones */
static uint32_t chip_text(uint32_t tint)
{
    return dark_theme() ? mix(tint, 0xFFFFFFu, 170) : mix(tint, 0x000000u, 70);
}

/* Bold large text: the large sans glyphs drawn twice, a pixel apart */
static void big_text(int x, int y, const char *text, int scale, uint32_t color)
{
    gfx_text_scaled(x, y, text, scale, color);
    gfx_text_scaled(x + 1, y, text, scale, color);
}

static void bold_fit(int x, int y, const char *text, int width, uint32_t color)
{
    int font = gfx_font(GFX_FONT_BOLD);
    gfx_text_fit(x, y, text, width, color);
    (void)gfx_font(font);
}

/* A rounded box with a gradient from top to bottom and smooth corners (window coordinates) */
static void round_gradient(int x, int y, int w, int h, int radius, uint32_t top, uint32_t bottom)
{
    gfx_soft_round(x, y, w, h, radius, mix(top, bottom, 128), 255);
    for (int row = 0; row < h; ++row)
    {
        int edge = row < radius ? row : (h - 1 - row < radius ? h - 1 - row : radius);
        int inset = edge < radius ? gfx_round_inset(radius, edge) + 1 : 0;
        if (w - 2 * inset > 0)
            gfx_fill(x + inset, y + row, w - 2 * inset, 1, mix(top, bottom, (unsigned)(row * 255 / (h > 1 ? h - 1 : 1))));
    }
}

/* A card's surface: a soft shadow, the fill and a fine edge (content coordinates) */
static void surface(int x, int y, int w, int h, int radius, bool over)
{
    gfx_soft_shadow(WX(x), WY(y + 3), w, h, radius, over ? 16 : 10, over ? 64u : 34u);
    gfx_soft_round(WX(x), WY(y), w, h, radius, card_color(over), 255);
    gfx_soft_edge(WX(x), WY(y), w, h, radius, theme->line, over ? 230u : 140u);
}

static void button(int x, int y, int w, int h, const char *label, bool accent, uint8_t kind, int value)
{
    bool over = hovered(kind, value);
    uint32_t fill = accent ? (over ? theme->accent_hover : theme->accent) : (over ? theme->panel : theme->button);
    gfx_soft_round(WX(x), WY(y), w, h, h / 2, fill, 255);
    if (!accent)
        gfx_soft_edge(WX(x), WY(y), w, h, h / 2, theme->button_edge, 255);
    label = tr(label);
    int font = gfx_font(GFX_FONT_BOLD);
    gfx_text(WX(x) + (w - gfx_text_width(label)) / 2, WY(y) + (h - FONT_HEIGHT) / 2, label,
             accent ? theme->on_accent : theme->text);
    (void)gfx_font(font);
    add_hit(x, y, w, h, kind, value);
}

/* A rounded pill of a card: filled with the accent, or the accent's tint with accent text */
static void pill(int x, int y, int w, int h, const char *label, bool filled, uint8_t kind, int value)
{
    bool over = hovered(kind, value);
    uint32_t fill = filled ? (over ? theme->accent_hover : theme->accent)
                           : mix(card_color(false), theme->accent, over ? 70 : 34);
    gfx_soft_round(WX(x), WY(y), w, h, h / 2, fill, 255);
    label = tr(label);
    int font = gfx_font(GFX_FONT_BOLD);
    gfx_text(WX(x) + (w - gfx_text_width(label)) / 2, WY(y) + (h - FONT_HEIGHT) / 2, label,
             filled ? theme->on_accent : (dark_theme() ? mix(theme->accent, 0xFFFFFFu, 120) : theme->accent_hover));
    (void)gfx_font(font);
    add_hit(x, y, w, h, kind, value);
}

static void heading(int x, int y, const char *text)
{
    int font = gfx_font(GFX_FONT_BOLD);
    gfx_text(WX(x), WY(y), tr(text), theme->text);
    (void)gfx_font(font);
}

/* A section of a list: a large title; returns the y below it */
static int section(int y, const char *title)
{
    big_text(WX(MARGIN), WY(y), tr(title), 2, theme->text);
    return y + 2 * FONT_HEIGHT + 10;
}

/* A small rounded chip in a color with text in it; returns its width */
static int chip(int x, int y, const char *text, uint32_t tint, int room)
{
    int w = gfx_text_width(text) + 18;
    if (w > room)
        w = room;
    if (w < 24)
        return 0;
    gfx_soft_round(WX(x), WY(y), w, 22, 11, tint, dark_theme() ? 96u : 44u);
    gfx_text_fit(WX(x + 9), WY(y) + (22 - FONT_HEIGHT) / 2, text, w - 18, chip_text(tint));
    return w;
}

static bool installed(const store_app_t *a);
static bool has_update(const store_app_t *a);
static bool find_nocase(const char *text, const char *word);
static char query[QUERY_CAPACITY];
static bool searching; /* the search field was clicked: it shows its caret */

/* Logos are rounded squares: like the app stores of phones, the store rounds every LOGO.BMP
   (inset 1/32 of its side, corners of 1/5 of it), so the corners show what is behind them.
   The masks give each pixel's cover, 0 to 256, found with 4 x 4 samples. */
static uint16_t logo_mask[LOGO * LOGO];
static uint16_t card_mask[CARD_LOGO * CARD_LOGO];

static void make_mask(uint16_t *mask, int size)
{
    /* in 1/4096 of the side, so that the integer test is exact enough */
    int inset = 4096 / 32, radius = 4096 * 26 / 128;
    int low = inset + radius, high = 4096 - inset - radius;
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
        {
            int inside = 0;
            for (int sy = 0; sy < 4; ++sy)
                for (int sx = 0; sx < 4; ++sx)
                {
                    int px = ((x * 4 + sx) * 2 + 1) * 4096 / (size * 8);
                    int py = ((y * 4 + sy) * 2 + 1) * 4096 / (size * 8);
                    if (px < inset || py < inset || px > 4096 - inset || py > 4096 - inset)
                        continue;
                    int cx = px < low ? low : (px > high ? high : px);
                    int cy = py < low ? low : (py > high ? high : py);
                    inside += (px - cx) * (px - cx) + (py - cy) * (py - cy) <= radius * radius;
                }
            mask[y * size + x] = (uint16_t)(inside * 16);
        }
}

static void blit_masked(int x, int y, const uint32_t *pixels, const uint16_t *mask, int size)
{
    for (int row = 0; row < size; ++row)
        for (int column = 0; column < size;)
        {
            int at = row * size + column;
            if (mask[at] == 256)
            {
                int run = column;
                while (run < size && mask[row * size + run] == 256)
                    ++run;
                gfx_blit(x + column, y + row, pixels + at, run - column, 1, size);
                column = run;
                continue;
            }
            if (mask[at])
                gfx_blend(x + column, y + row, 1, 1, pixels[at], mask[at]);
            ++column;
        }
}

static void draw_chip(int x, int y, int size, uint32_t tint);

static void draw_logo(int x, int y, const store_app_t *a, int size)
{
    if (a->driver)
    {
        /* the Drivers icon of the icon set, else a chip. Its rounded square leaves 1/16 of
           the side free around it: drawn 8/7 as large, the square covers the logo's place. */
        int big = size * 8 / 7, inset = (big - size) / 2;
        if (!gui_color_icon_file(WX(x - inset), WY(y - inset), "DRIVERS", big, false))
            draw_chip(x, y, size, a->tint);
        return;
    }
    if (!a->has_logo)
    {
        gfx_round_box(WX(x), WY(y), size, size, size / 6, theme->accent, theme->accent);
        char letter[2] = {a->name[0], 0};
        int scale = size / 24 > 0 ? size / 24 : 1;
        gfx_text_scaled(WX(x) + (size - FONT_WIDTH * scale) / 2, WY(y) + (size - FONT_HEIGHT * scale) / 2, letter,
                        scale, theme->on_accent);
        return;
    }
    if (size == LOGO)
        blit_masked(WX(x), WY(y), a->logo, logo_mask, LOGO);
    else
        blit_masked(WX(x), WY(y), a->small, card_mask, CARD_LOGO);
}

/* Get, Update or Open for an app on a card or a banner */
static const char *action_of(const store_app_t *a)
{
    if (a->driver && installed(a) && !has_update(a))
        return a->driver == DRIVER_SYSTEM ? "System" : "Installed";
    return !installed(a) ? "Get" : has_update(a) ? "Update" : "Open";
}

static int draw_card(int x, int y, int w, int index, bool show_date)
{
    const store_app_t *a = &apps[index];
    bool over = hovered(HIT_APP, index) || hovered(HIT_GET, index);
    surface(x, y, w, CARD_H, 16, over);
    add_hit(x, y, w, CARD_H, HIT_APP, index);
    int logo_y = y + (CARD_H - CARD_LOGO) / 2;
    gfx_soft_shadow(WX(x + 16), WY(logo_y + 2), CARD_LOGO, CARD_LOGO, 12, 6, 50);
    draw_logo(x + 16, logo_y, a, CARD_LOGO);
    int tx = x + 16 + CARD_LOGO + 14, action_x = x + w - 16 - PILL_W;
    int room = action_x - tx - 10;
    bold_fit(WX(tx), WY(y + 14), a->name, room, theme->text);
    gfx_text_fit(WX(tx), WY(y + 34), a->developer, room, theme->muted);
    char day[12];
    text_copy(day, a->added, sizeof(day)); /* YYYY-MM-DD */
    (void)chip(tx, y + 58, show_date ? day : a->category, a->tint, room);
    const char *action = action_of(a);
    pill(action_x, y + (CARD_H - PILL_H) / 2, PILL_W, PILL_H, action, text_same(action, "Update"), HIT_GET, index);
    return y + CARD_H;
}

/* Cards of the chosen apps in rows; with stretch they share the view's width, otherwise
   they keep CARD_W (the similar apps on an app's page stay on its left). Returns the y below. */
static int draw_cards(int y, const int *chosen, int count, bool show_date, bool stretch)
{
    int width = area.w - 2 * MARGIN;
    int per_row = (width + CARD_GAP) / (CARD_W + CARD_GAP);
    if (per_row < 1)
        per_row = 1;
    int w = stretch ? (width - (per_row - 1) * CARD_GAP) / per_row : CARD_W;
    for (int i = 0; i < count; ++i)
        draw_card(MARGIN + i % per_row * (w + CARD_GAP), y + i / per_row * (CARD_H + CARD_GAP), w, chosen[i], show_date);
    return count ? y + (count + per_row - 1) / per_row * (CARD_H + CARD_GAP) : y;
}

static int none_text(int y, const char *text)
{
    gfx_text(WX(MARGIN), WY(y), tr(text), theme->muted);
    return y + 28;
}

/* A large empty state: a round sign and a line under it, in the middle of the view */
static int empty_state(int y, const char *text, bool good)
{
    int cx = area.w / 2;
    uint32_t color = good ? 0x30A46Cu : theme->muted;
    gfx_soft_round(WX(cx - 32), WY(y), 64, 64, 32, color, good ? 255u : 70u);
    if (good)
    {
        /* a tick */
        gfx_soft_line(WX(cx - 14) * 16, WY(y + 33) * 16, WX(cx - 4) * 16, WY(y + 43) * 16, 80, 0xFFFFFFu, 255);
        gfx_soft_line(WX(cx - 4) * 16, WY(y + 43) * 16, WX(cx + 15) * 16, WY(y + 22) * 16, 80, 0xFFFFFFu, 255);
    }
    else
    {
        /* a magnifier: nothing was found */
        uint32_t ink = mix(theme->window, theme->muted, 200);
        gfx_soft_round(WX(cx - 15), WY(y + 13), 26, 26, 13, ink, 255);
        gfx_soft_round(WX(cx - 11), WY(y + 17), 18, 18, 9, mix(theme->window, color, 70), 255);
        gfx_soft_line(WX(cx + 6) * 16, WY(y + 35) * 16, WX(cx + 15) * 16, WY(y + 44) * 16, 72, ink, 255);
    }
    text = tr(text);
    gfx_text(WX(cx - gfx_text_width(text) / 2), WY(y + 80), text, theme->muted);
    return y + 120;
}

static int newest_first(int *chosen)
{
    int count = 0;
    for (int i = 0; i < app_count; ++i)
    {
        if (apps[i].driver)
            continue;
        /* insertion by the Added text */
        int at = count++;
        while (at > 0 && text_compare(apps[chosen[at - 1]].added, apps[i].added) < 0)
        {
            chosen[at] = chosen[at - 1];
            --at;
        }
        chosen[at] = i;
    }
    return count;
}

/* The newest apps of the repository, with the day they came */
static int draw_newest(int y)
{
    int chosen[APP_LIMIT];
    int count = newest_first(chosen);
    if (!count)
        return y;
    y = section(y, "New in the store");
    return draw_cards(y, chosen, count < 4 ? count : 4, true, true) + 16;
}

/* Categories as large tiles with the number of their apps */
static uint32_t category_tint(int index)
{
    for (int i = 0; i < app_count; ++i)
        if (text_same_nocase(apps[i].category, categories[index]))
            return apps[i].tint;
    return name_tint(categories[index]);
}

static int draw_categories(int y)
{
    if (!category_count)
        return empty_state(y + 40, "No apps, so no categories yet.", false);
    int width = area.w - 2 * MARGIN, tile_h = 116;
    int per_row = (width + CARD_GAP) / (240 + CARD_GAP);
    per_row = per_row < 1 ? 1 : per_row;
    int tile_w = (width - (per_row - 1) * CARD_GAP) / per_row;
    for (int i = 0; i < category_count; ++i)
    {
        int x = MARGIN + i % per_row * (tile_w + CARD_GAP), top = y + i / per_row * (tile_h + CARD_GAP);
        bool over = hovered(HIT_CATEGORY, i);
        uint32_t tint = category_tint(i);
        gfx_soft_shadow(WX(x), WY(top + 4), tile_w, tile_h, 18, over ? 18 : 12, over ? 80u : 46u);
        round_gradient(WX(x), WY(top), tile_w, tile_h, 18, over ? mix(tint, 0xFFFFFFu, 30) : tint,
                       mix(tint, 0x120A2Eu, 120));
        big_text(WX(x + 20), WY(top + 18), tr(categories[i]), 2, 0xFFFFFFu);
        char line[32];
        int n = count_in(categories[i]);
        text_append(text_append_number(line, (uint32_t)n), tr(n == 1 ? " app" : " apps"));
        gfx_text(WX(x + 20), WY(top + 58), line, mix(tint, 0xFFFFFFu, 200));
        /* the logos of its first three apps, overlapping at the bottom right */
        int shown = 0;
        for (int k = app_count - 1; k >= 0 && shown < 3; --k)
            if (text_same_nocase(apps[k].category, categories[i]) && apps[k].has_logo)
            {
                int lx = x + tile_w - 20 - CARD_LOGO - shown * 34, ly = top + tile_h - CARD_LOGO - 14;
                if (lx < x + 20)
                    break;
                gfx_soft_round(WX(lx - 3), WY(ly - 3), CARD_LOGO + 6, CARD_LOGO + 6, 15, 0xFFFFFFu, 230);
                draw_logo(lx, ly, &apps[k], CARD_LOGO);
                ++shown;
            }
        add_hit(x, top, tile_w, tile_h, HIT_CATEGORY, i);
    }
    return y + (category_count + per_row - 1) / per_row * (tile_h + CARD_GAP);
}

/* Rows of apps with buttons at their right: Updates (Update) and Installed (Open, Remove) */
static int draw_rows(int y, bool updates)
{
    int shown = 0;
    for (int i = 0; i < app_count; ++i)
    {
        const store_app_t *a = &apps[i];
        if (updates ? !has_update(a) : !installed(a) || a->driver == DRIVER_SYSTEM)
            continue;
        const store_driver_t *d = driver_of(a);
        int w = area.w - 2 * MARGIN, h = CARD_H;
        bool over = hovered(HIT_APP, i);
        surface(MARGIN, y, w, h, 16, over);
        gfx_soft_shadow(WX(MARGIN + 16), WY(y + (h - CARD_LOGO) / 2 + 2), CARD_LOGO, CARD_LOGO, 12, 6, 50);
        draw_logo(MARGIN + 16, y + (h - CARD_LOGO) / 2, a, CARD_LOGO);
        int tx = MARGIN + 16 + CARD_LOGO + 14;
        int buttons = updates || d ? 110 : 2 * 100 + 10;
        int room = w - (tx - MARGIN) - buttons - 24;
        bold_fit(WX(tx), WY(y + 18), a->name, room, theme->text);
        char line[64];
        const record_t *r = record_of(a);
        const char *have = d ? d->installed : r ? r->version : 0;
        char *end = text_append(text_append(line, tr("version")), " ");
        char news[160];
        news[0] = 0;
        if (updates)
        {
            end = text_append(text_append(end, have ? have : "?"), " \xE2\x86\x92 "); /* → */
            end = text_append(end, version_of(a));
            /* the first of the version's changes */
            unsigned n = 0;
            while (a->changes[n] && a->changes[n] != '\n' && n + 1 < sizeof(news) - 4)
            {
                news[n] = a->changes[n];
                ++n;
            }
            news[n] = 0;
        }
        else
            end = text_append(end, have ? have : version_of(a));
        if (d)
            (void)text_append(text_append(end, "  \xC2\xB7  "), d->names); /* · */
        if (news[0])
        {
            int version_w = gfx_text_width(line) + 16;
            gfx_text_fit(WX(tx), WY(y + 40), line, room, theme->muted);
            if (version_w + 40 < room)
                gfx_text_fit(WX(tx + version_w), WY(y + 40), news, room - version_w, theme->text);
        }
        else
            gfx_text_fit(WX(tx), WY(y + 40), line, room, theme->muted);
        add_hit(MARGIN, y, w - buttons - 16, h, HIT_APP, i);
        int bx = MARGIN + w - buttons - 12, by = y + (h - 32) / 2;
        if (updates)
            button(bx, by, 110, 32, "Update", true, HIT_UPDATE, i);
        else if (d)
            button(bx, by, 110, 32, "Remove", false, HIT_REMOVE_APP, i);
        else
        {
            button(bx, by, 100, 32, "Remove", false, HIT_REMOVE_APP, i);
            button(bx + 110, by, 100, 32, "Open", true, HIT_OPEN_APP, i);
        }
        y += h + 14;
        ++shown;
    }
    if (!shown)
        y = empty_state(y + 24, updates ? "Everything is up to date." : "Nothing from the store is installed yet.", updates);
    return y;
}

/* A chip: the sign of a driver (content coordinates) */
static void draw_chip(int x, int y, int size, uint32_t tint)
{
    int body = size * 5 / 8, at = (size - body) / 2;
    for (int i = 0; i < 3; ++i)
    {
        int pin = at + body * (2 * i + 1) / 6 - 1;
        gfx_soft_round(WX(x + pin), WY(y + at - size / 8), 3, body + size / 4, 1, mix(tint, theme->text, 90), 255);
        gfx_soft_round(WX(x + at - size / 8), WY(y + pin), body + size / 4, 3, 1, mix(tint, theme->text, 90), 255);
    }
    gfx_soft_round(WX(x + at), WY(y + at), body, body, size / 10, tint, 255);
    gfx_soft_edge(WX(x + at + body / 4), WY(y + at + body / 4), body / 2, body / 2, size / 16, 0xFFFFFFu, 150);
}

static int draw_updates(int y)
{
    int count = update_count();
    char line[64];
    text_append(text_append_number(line, (uint32_t)count), tr(count == 1 ? " update is ready." : " updates are ready."));
    gfx_text(WX(MARGIN), WY(y + 8), count ? line : tr("The repository has no newer versions."), theme->muted);
    button(area.w - MARGIN - 130, y, 130, 32, "Check again", false, HIT_UPDATE_ALL, -1);
    if (count > 1)
        button(area.w - MARGIN - 270, y, 130, 32, "Update all", true, HIT_UPDATE_ALL, 1);
    y = draw_rows(y + 48, true) + 8;
    /* the notice at sign-in (Store.bin check, started by the desktop) */
    const char *ask = tr("Tell me about updates when I sign in");
    int text_w = gfx_text_width(ask);
    gfx_text_fit(WX(MARGIN), WY(y) + (28 - FONT_HEIGHT) / 2, ask, area.w - 2 * MARGIN - 90, theme->text);
    pill(MARGIN + text_w + 16, y, 64, 28, notify_updates ? "On" : "Off", notify_updates, HIT_NOTIFY, 0);
    y += 28 + 10;
    /* updates installed by Store.bin check at sign-in (apps only: drivers restart, so they wait) */
    const char *own = tr("Install updates by themselves when I sign in");
    text_w = gfx_text_width(own);
    gfx_text_fit(WX(MARGIN), WY(y) + (28 - FONT_HEIGHT) / 2, own, area.w - 2 * MARGIN - 90, theme->text);
    pill(MARGIN + text_w + 16, y, 64, 28, auto_updates ? "On" : "Off", auto_updates, HIT_AUTO, 0);
    y += 28 + 28;
    if (!history_count)
        return y;
    /* what was done lately, the newest first */
    gfx_text(WX(MARGIN), WY(y), tr("Recent activity"), theme->text);
    y += FONT_HEIGHT + 10;
    for (int i = history_count - 1; i >= 0 && i >= history_count - HISTORY_SHOWN; --i)
    {
        const history_t *h = &history[i];
        char line[120];
        const char *done = h->what == DONE_INSTALL  ? "installed version"
                           : h->what == DONE_UPDATE ? "updated to version"
                                                    : "removed from this computer";
        char *end = text_append(text_append(text_append(line, h->name), ": "), tr(done));
        if (h->what != DONE_REMOVE)
            text_append(text_append(end, " "), h->version);
        gfx_text_fit(WX(MARGIN), WY(y), line, area.w - 2 * MARGIN - 150, theme->text);
        int when_w = gfx_text_width(h->when);
        gfx_text(WX(area.w - MARGIN - when_w), WY(y), h->when, theme->muted);
        y += FONT_HEIGHT + 8;
    }
    return y + 20;
}

/* The search field: typing anywhere in the store searches (README: SYStore) */
static int draw_search(int y)
{
    int w = area.w - 2 * MARGIN, h = 40;
    bool over = hovered(HIT_SEARCH, 0), active = searching || query[0];
    uint32_t fill = card_color(false);
    gfx_soft_shadow(WX(MARGIN), WY(y + 2), w, h, h / 2, 8, 26);
    gfx_soft_round(WX(MARGIN), WY(y), w, h, h / 2, fill, 255);
    gfx_soft_edge(WX(MARGIN), WY(y), w, h, h / 2, active ? theme->accent : theme->line, active || over ? 255u : 150u);
    /* a magnifier */
    int cx = MARGIN + 24, cy = y + h / 2 - 2;
    gfx_soft_round(WX(cx - 7), WY(cy - 7), 14, 14, 7, theme->muted, 255);
    gfx_soft_round(WX(cx - 5), WY(cy - 5), 10, 10, 5, fill, 255);
    gfx_soft_line(WX(cx + 4) * 16, WY(cy + 4) * 16, WX(cx + 9) * 16, WY(cy + 9) * 16, 40, theme->muted, 255);
    int tx = MARGIN + 44, room = w - 60;
    if (query[0])
    {
        gfx_text_fit(WX(tx), WY(y) + (h - FONT_HEIGHT) / 2, query, room, theme->text);
        int end = tx + gfx_text_width(query) + 1;
        if (end < MARGIN + w - 16)
            gfx_fill(WX(end), WY(y + 11), 2, h - 22, theme->accent);
    }
    else
    {
        gfx_text_fit(WX(tx), WY(y) + (h - FONT_HEIGHT) / 2, tr("Search apps, developers and categories"), room,
                     theme->muted);
        if (searching)
            gfx_fill(WX(tx - 3), WY(y + 11), 2, h - 22, theme->accent);
    }
    add_hit(MARGIN, y, w, h, HIT_SEARCH, 0);
    return y + h + 26;
}

static bool matches(const store_app_t *a)
{
    /* a driver is found by its description and its devices too: 1969:2060 of Drivers' list */
    const store_driver_t *d = driver_of(a);
    return find_nocase(a->name, query) || find_nocase(a->developer, query) || find_nocase(a->category, query) ||
           find_nocase(a->tagline, query) || find_nocase(a->id, query) ||
           (a->driver && find_nocase(a->text, query)) || (d && (find_nocase(d->devices, query) || find_nocase(d->names, query)));
}

/* Lists in the chosen order (SORT_*); SORT_STORE keeps the repository's */
static bool sorted_before(const store_app_t *a, const store_app_t *b)
{
    switch (sort_order)
    {
    case SORT_NAME:
        return text_compare_nocase(a->name, b->name) < 0;
    case SORT_NEWEST:
        return text_compare_nocase(a->added, b->added) > 0;
    case SORT_SIZE:
        return a->size < b->size;
    default:
        return false;
    }
}

static void sort_apps(int *chosen, int count)
{
    for (int i = 1; i < count; ++i)
        for (int j = i; j > 0 && sorted_before(&apps[chosen[j]], &apps[chosen[j - 1]]); --j)
        {
            int swap = chosen[j];
            chosen[j] = chosen[j - 1];
            chosen[j - 1] = swap;
        }
}

/* Sort by: Featured, Name, Newest, Size; returns the y below the row */
static int draw_sort_row(int y)
{
    int x = MARGIN;
    const char *label = tr("Sort by");
    gfx_text(WX(x), WY(y) + (28 - FONT_HEIGHT) / 2, label, theme->muted);
    x += gfx_text_width(label) + 12;
    for (int i = 0; i < SORT_COUNT; ++i)
    {
        int w = gfx_text_width(tr(sort_names[i])) + 28;
        pill(x, y, w, 28, sort_names[i], sort_order == i, HIT_SORT, i);
        x += w + 8;
    }
    return y + 28 + 16;
}

/* The categories among the results, as chips with their counts; a click shows only that one */
static int draw_filters(int y, const int *found, int count)
{
    int x = MARGIN;
    int all_w = gfx_text_width(tr("All")) + 28;
    pill(x, y, all_w, 28, "All", result_filter < 0, HIT_FILTER, -1);
    x += all_w + 8;
    for (int c = 0; c < category_count; ++c)
    {
        int in = 0;
        for (int i = 0; i < count; ++i)
            in += text_same_nocase(apps[found[i]].category, categories[c]);
        if (!in)
            continue;
        char label[32];
        text_append_number(text_append(text_append(label, tr(categories[c])), " "), (uint32_t)in);
        int w = gfx_text_width(label) + 28;
        if (x + w > area.w - MARGIN && x > MARGIN)
        {
            x = MARGIN;
            y += 36;
        }
        pill(x, y, w, 28, label, result_filter == c, HIT_FILTER, c);
        x += w + 8;
    }
    return y + 28 + 12;
}

static int draw_results(int y)
{
    int found[APP_LIMIT], found_count = 0;
    for (int i = 0; i < app_count; ++i)
        if (matches(&apps[i]))
            found[found_count++] = i;
    if (result_filter >= category_count)
        result_filter = -1;
    int chosen[APP_LIMIT], count = 0;
    for (int i = 0; i < found_count; ++i)
        if (result_filter < 0 || text_same_nocase(apps[found[i]].category, categories[result_filter]))
            chosen[count++] = found[i];
    sort_apps(chosen, count);
    char title[QUERY_CAPACITY + 48];
    text_append(text_append(text_append(text_append(title, tr("Results for")), " \xE2\x80\x9E"), query), "\xE2\x80\x9D");
    big_text(WX(MARGIN), WY(y), title, 2, theme->text);
    y += 2 * FONT_HEIGHT + 4;
    char line[48];
    text_append(text_append_number(line, (uint32_t)count), tr(count == 1 ? " app" : " apps"));
    gfx_text(WX(MARGIN), WY(y), line, theme->muted);
    y += 30;
    if (!found_count)
        return empty_state(y + 16, "No apps match. Esc clears the search.", false);
    y = draw_filters(y, found, found_count);
    y = draw_sort_row(y);
    return draw_cards(y, chosen, count, false, true);
}

/* The featured app on a banner in the colors of its logo */
static int draw_featured(int y, int featured)
{
    const store_app_t *a = &apps[featured];
    int w = area.w - 2 * MARGIN, h = 204;
    uint32_t top = a->tint, bottom = mix(a->tint, 0x120A2Eu, 150);
    gfx_soft_shadow(WX(MARGIN), WY(y + 6), w, h, 22, 18, 70);
    round_gradient(WX(MARGIN), WY(y), w, h, 22, mix(top, 0xFFFFFFu, 18), bottom);
    /* light bubbles for depth, inside the banner */
    if (w > 420)
    {
        gfx_soft_round(WX(MARGIN + w - 210), WY(y + 24), 160, 160, 80, 0xFFFFFFu, 16);
        gfx_soft_round(WX(MARGIN + w - 120), WY(y + 96), 90, 90, 45, 0xFFFFFFu, 22);
    }
    add_hit(MARGIN, y, w, h, HIT_APP, featured);
    int ly = y + (h - LOGO) / 2;
    gfx_soft_shadow(WX(MARGIN + 32), WY(ly + 6), LOGO, LOGO, 26, 14, 90);
    draw_logo(MARGIN + 32, ly, a, LOGO);
    int tx = MARGIN + 32 + LOGO + 28, room = w - (tx - MARGIN) - 28;
    int font = gfx_font(GFX_FONT_BOLD);
    gfx_text(WX(tx), WY(y + 30), tr("FEATURED"), mix(top, 0xFFFFFFu, 190));
    (void)gfx_font(font);
    int scale = gfx_text_width(a->name) * 3 <= room ? 3 : 2;
    big_text(WX(tx), WY(y + 52), a->name, scale, 0xFFFFFFu);
    int text_y = y + 52 + FONT_HEIGHT * scale + 8;
    gfx_text_fit(WX(tx), WY(text_y), a->tagline[0] ? a->tagline : a->developer, room, 0xF2F4F8u);
    gfx_text_fit(WX(tx), WY(text_y + 22), a->developer, room, mix(top, 0xFFFFFFu, 190));
    /* a white pill: Get, Update or Open */
    const char *action = tr(action_of(a));
    bool over = hovered(HIT_GET, featured);
    int pw = gfx_text_width(action) + 44, py = y + h - 52;
    if (py > text_y + 40)
    {
        gfx_soft_round(WX(tx), WY(py), pw, 32, 16, over ? 0xE8ECF4u : 0xFFFFFFu, 255);
        font = gfx_font(GFX_FONT_BOLD);
        gfx_text(WX(tx) + 22, WY(py) + 8, action, mix(top, 0x000000u, 60));
        (void)gfx_font(font);
        add_hit(tx, py, pw, 32, HIT_GET, featured);
    }
    return y + h + 32;
}

static const char *no_apps_text(void);

static int draw_home(int y)
{
    y = draw_search(y);
    if (query[0])
        return draw_results(y);
    int featured = -1;
    for (int i = 0; i < app_count && featured < 0; ++i)
        if (apps[i].important)
            featured = i;
    if (featured < 0 && app_count && !apps[0].driver)
        featured = 0;
    if (featured >= 0)
        y = draw_featured(y, featured);
    int chosen[APP_LIMIT], count = 0;
    for (int i = 0; i < app_count; ++i)
        if (apps[i].important)
            chosen[count++] = i;
    if (count)
    {
        y = section(y, "Important apps");
        y = draw_cards(y, chosen, count, false, true) + 16;
    }
    y = draw_newest(y);
    if (category_count)
    {
        y = section(y, "Categories");
        int x = MARGIN;
        for (int i = 0; i < category_count; ++i)
        {
            char count_text[8];
            text_append_number(count_text, (uint32_t)count_in(categories[i]));
            int w = gfx_text_width(categories[i]) + gfx_text_width(count_text) + 52;
            if (x + w > area.w - MARGIN && x > MARGIN)
            {
                x = MARGIN;
                y += 46;
            }
            bool over = hovered(HIT_CATEGORY, i);
            uint32_t tint = category_tint(i);
            gfx_soft_shadow(WX(x), WY(y + 2), w, 34, 17, 6, over ? 50u : 24u);
            gfx_soft_round(WX(x), WY(y), w, 34, 17, over ? mix(card_color(false), tint, 60) : card_color(false), 255);
            gfx_soft_edge(WX(x), WY(y), w, 34, 17, theme->line, 150);
            gfx_soft_round(WX(x + 14), WY(y + 13), 8, 8, 4, tint, 255);
            gfx_text(WX(x + 30), WY(y) + 9, categories[i], theme->text);
            gfx_text(WX(x + 30 + gfx_text_width(categories[i]) + 8), WY(y) + 9, count_text, theme->muted);
            add_hit(x, y, w, 34, HIT_CATEGORY, i);
            x += w + 10;
        }
        y += 34 + 32;
    }
    y = section(y, "All apps");
    count = 0;
    for (int i = 0; i < app_count; ++i)
        if (!apps[i].driver) /* drivers are in their category */
            chosen[count++] = i;
    if (count > 1)
        y = draw_sort_row(y);
    sort_apps(chosen, count);
    if (count)
        return draw_cards(y, chosen, count, false, true);
    /* SYtem comes with no apps of its own: they are in the repository on GitHub */
    y = empty_state(y + 16, no_apps_text(), false);
    button(area.w / 2 - 65, y - 8, 130, 32, "Check again", false, HIT_UPDATE_ALL, -1);
    return y + 40;
}

static int draw_category(int y, const char *name, const char *empty)
{
    int chosen[APP_LIMIT], count = 0;
    for (int i = 0; i < app_count; ++i)
        if (text_same_nocase(apps[i].category, name))
            chosen[count++] = i;
    /* drivers keep their order: the system's first, then the store's */
    if (count > 1 && !apps[chosen[0]].driver)
    {
        y = draw_sort_row(y);
        sort_apps(chosen, count);
    }
    return count ? draw_cards(y, chosen, count, false, true) : empty_state(y + 16, empty, false);
}

static bool asks_for(const store_app_t *a, const char *permission)
{
    char list[64];
    text_copy(list, a->permissions, sizeof(list));
    for (char *p = list; *p; ++p)
        if (*p == ',')
            *p = ' ';
    char *cursor = list;
    for (char *word = text_word(&cursor); word[0]; word = text_word(&cursor))
        if (text_same_nocase(word, permission))
            return true;
    return false;
}

/* Below the header of a driver's page: its devices, the description, the comments and the
   other drivers */
static int draw_comments(int y);

static int draw_driver_page(int y, const store_app_t *a)
{
    const store_driver_t *driver = driver_of(a);
    heading(MARGIN, y, "Devices");
    y += 28;
    if (driver && driver->devices[0])
    {
        gfx_text_fit(WX(MARGIN), WY(y), tr("Works with these PCI devices:"), area.w - 2 * MARGIN, theme->muted);
        y += 22;
        gfx_text_fit(WX(MARGIN), WY(y), driver->devices, area.w - 2 * MARGIN, theme->text);
        y += 22;
    }
    if (a->driver == DRIVER_SYSTEM)
    {
        gfx_text_fit(WX(MARGIN), WY(y), tr("Part of SYtem: the system needs it, so it cannot be removed."),
                     area.w - 2 * MARGIN, theme->muted);
        y += 22;
    }
    y += 16;
    heading(MARGIN, y, "Description");
    y += 28;
    int lines = gfx_text_wrap(WX(MARGIN), WY(y), a->text[0] ? a->text : "No description.", area.w - 2 * MARGIN, 20,
                              theme->text);
    y += lines * 20 + 24;
    y = draw_comments(y);
    heading(MARGIN, y, "Other drivers");
    y += 28;
    int chosen[APP_LIMIT], count = 0;
    for (int i = 0; i < app_count && count < 4; ++i)
        if (i != current && apps[i].driver)
            chosen[count++] = i;
    return count ? draw_cards(y, chosen, count, false, false) : none_text(y, "No other drivers yet.");
}

static int draw_app(int y)
{
    const store_app_t *a = &apps[current];
    bool is_installed = installed(a);
    /* the top: the logo, the name with the developer under it, the buttons on the right */
    bool over = hovered(HIT_BACK, 0);
    const char *back = tr("Back");
    int back_w = gfx_text_width(back) + 34;
    if (over)
        gfx_soft_round(WX(MARGIN - 8), WY(y - 5), back_w, 26, 13, card_color(true), 255);
    gfx_soft_line(WX(MARGIN + 6) * 16, WY(y + 8) * 16, WX(MARGIN + 1) * 16, WY(y + 3) * 16 + 8, 28,
                  over ? theme->accent : theme->muted, 255);
    gfx_soft_line(WX(MARGIN + 1) * 16, WY(y + 3) * 16 + 8, WX(MARGIN + 6) * 16, WY(y - 2) * 16 + 16, 28,
                  over ? theme->accent : theme->muted, 255);
    gfx_text(WX(MARGIN + 14), WY(y) - 4, back, over ? theme->accent : theme->muted);
    add_hit(MARGIN - 8, y - 5, back_w, 26, HIT_BACK, 0);
    y += 28;
    /* the header: a soft panel in the logo's color behind the logo, the name and the buttons */
    int header_w = area.w - 2 * MARGIN + 24;
    gfx_soft_round(WX(MARGIN - 12), WY(y - 12), header_w, LOGO + 24, 24,
                   mix(theme->window, a->tint, dark_theme() ? 60 : 34), 255);
    gfx_soft_shadow(WX(MARGIN), WY(y + 5), LOGO, LOGO, 26, 12, 80);
    draw_logo(MARGIN, y, a, LOGO);
    int tx = MARGIN + LOGO + 24;
    bool update = has_update(a);
    const store_driver_t *driver = driver_of(a);
    int buttons_w = a->driver == DRIVER_SYSTEM ? 0
                    : a->driver               ? (is_installed ? 110 : 120)
                                              : (is_installed ? 2 * 110 + 10 : 120);
    int buttons_x = area.w - MARGIN - buttons_w - (update ? 120 : 0);
    int room = buttons_x - tx - 16;
    int scale = gfx_text_width(a->name) * 3 <= room ? 3 : 2;
    big_text(WX(tx), WY(y + 8), a->name, scale, theme->text);
    char byline[96];
    char *by = text_append(byline, a->developer);
    if (a->repo[0] && text_length(a->developer) + text_length(a->repo) + 56 < sizeof(byline))
    {
        by = text_append(text_append(text_append(by, " \xC2\xB7 "), tr("from the repository ")), a->repo);
        if (a->signed_repo)
            text_append(text_append(by, " "), tr("(signed)"));
    }
    gfx_text_fit(WX(tx), WY(y + 8 + FONT_HEIGHT * scale + 6), byline, room, theme->muted);
    /* chips: the category, the version and the size */
    char version[24], size[48];
    text_append(text_append(text_append(version, tr("version")), " "), a->version[0] ? a->version : "1.0");
    if (a->driver == DRIVER_SYSTEM)
        text_copy(size, tr("Part of the system"), sizeof(size));
    else if (driver)
        text_copy(size, driver->names, sizeof(size));
    else
        text_append_size(size, a->size);
    int cx = tx, chip_y = y + LOGO - 50;
    cx += chip(cx, chip_y, a->category, a->tint, room) + 8;
    if (cx < tx + room && a->driver != DRIVER_SYSTEM)
        cx += chip(cx, chip_y, version, theme->muted, tx + room - cx) + 8;
    if (cx < tx + room)
        (void)chip(cx, chip_y, size, theme->muted, tx + room - cx);
    if (a->tagline[0])
        gfx_text_fit(WX(tx), WY(y + LOGO - 20), a->tagline, room, theme->text);
    if (a->driver)
    {
        /* a driver: Remove (and Update) or Install; the system's own have none */
        if (a->driver != DRIVER_SYSTEM && is_installed)
        {
            button(buttons_x, y + 16, 110, 36, "Remove", false, HIT_REMOVE, 0);
            if (update)
                button(buttons_x + 120, y + 16, 110, 36, "Update", true, HIT_UPDATE, current);
            char line[48];
            text_append(text_append(text_append(line, tr("Installed")), " "), driver ? driver->installed : "");
            gfx_text(WX(buttons_x) + 14, WY(y + 60), line, theme->muted);
        }
        else if (a->driver != DRIVER_SYSTEM)
            button(buttons_x, y + 16, 120, 36, "Install", true, HIT_INSTALL, 0);
    }
    else if (is_installed)
    {
        int open_x = buttons_x + 120 + (update ? 120 : 0);
        button(buttons_x, y + 16, 110, 36, "Remove", false, HIT_REMOVE, 0);
        if (update)
            button(buttons_x + 120, y + 16, 110, 36, "Update", true, HIT_UPDATE, current);
        button(open_x, y + 16, 110, 36, "Open", !update, HIT_OPEN, 0);
        const record_t *r = record_of(a);
        char line[48];
        text_append(text_append(text_append(line, tr("Installed")), r ? " " : ""), r ? r->version : "");
        gfx_text(WX(open_x) + 14, WY(y + 60), line, theme->muted);
    }
    else
        button(buttons_x, y + 16, 120, 36, "Install", true, HIT_INSTALL, 0);
    y += LOGO + 36;
    if (a->driver)
        return draw_driver_page(y, a);
    /* screenshots */
    heading(MARGIN, y, "Screenshots");
    y += 28;
    int x = MARGIN, row_h = 0;
    for (int i = 0; i < shot_count; ++i)
    {
        if (x + shot_w[i] > area.w - MARGIN && x > MARGIN)
        {
            x = MARGIN;
            y += row_h + 16;
            row_h = 0;
        }
        bool over_shot = hovered(HIT_SHOT, i);
        gfx_soft_shadow(WX(x), WY(y + 4), shot_w[i], shot_h[i], 10, over_shot ? 18 : 12, over_shot ? 90u : 54u);
        gfx_blit(WX(x), WY(y), shot_pixels[i], shot_w[i], shot_h[i], shot_w[i]);
        gfx_soft_edge(WX(x), WY(y), shot_w[i], shot_h[i], 2, over_shot ? theme->accent : theme->line, 255);
        add_hit(x, y, shot_w[i], shot_h[i], HIT_SHOT, i);
        x += shot_w[i] + 16;
        if (shot_h[i] > row_h)
            row_h = shot_h[i];
    }
    y = shot_count ? y + row_h + 24 : none_text(y, "No screenshots.");
    /* permissions: what the app may use (the kernel enforces the network) */
    heading(MARGIN, y, "Permissions");
    y += 28;
    static const char *const kinds[][2] = {
        {"network", "Network: sends and receives data on the internet"},
        {"files", "Files: opens and saves files beyond its own"},
        {"sound", "Sound: plays sound"},
        {"clipboard", "Clipboard: reads and writes what is copied"}};
    int asked = 0;
    for (unsigned k = 0; k < sizeof(kinds) / sizeof(kinds[0]); ++k)
        if (asks_for(a, kinds[k][0]))
        {
            gfx_soft_round(WX(MARGIN), WY(y), 22, 22, 11, a->tint, dark_theme() ? 110u : 56u);
            gfx_soft_round(WX(MARGIN + 7), WY(y + 7), 8, 8, 4, chip_text(a->tint), 255);
            gfx_text_fit(WX(MARGIN + 32), WY(y) + 3, tr(kinds[k][1]), area.w - 2 * MARGIN - 32, theme->text);
            y += 30;
            ++asked;
        }
    if (!asked)
    {
        gfx_text_fit(WX(MARGIN), WY(y), tr("No permissions: it cannot use the network."), area.w - 2 * MARGIN, theme->muted);
        y += 22;
    }
    else if (!asks_for(a, "network"))
    {
        gfx_text_fit(WX(MARGIN), WY(y), tr("It cannot use the network."), area.w - 2 * MARGIN, theme->muted);
        y += 22;
    }
    y += 16;
    /* what the version brings (Changes= lines) */
    if (a->changes[0])
    {
        char title[64];
        text_append(text_append(text_append(title, tr("What's new in version")), " "), version_of(a));
        heading(MARGIN, y, title);
        y += 28;
        char change[160];
        for (const char *c = a->changes; *c;)
        {
            unsigned n = 0;
            while (c[n] && c[n] != '\n')
                ++n;
            unsigned copy = n < sizeof(change) - 1 ? n : sizeof(change) - 1;
            for (unsigned k = 0; k < copy; ++k)
                change[k] = c[k];
            change[copy] = 0;
            gfx_soft_round(WX(MARGIN + 6), WY(y + 7), 6, 6, 3, a->tint, 255);
            int lines = gfx_text_wrap(WX(MARGIN + 22), WY(y), change, area.w - 2 * MARGIN - 22, 20, theme->text);
            y += lines * 20 + 4;
            c += n;
            if (*c == '\n')
                ++c;
        }
        y += 20;
    }
    /* description */
    heading(MARGIN, y, "Description");
    y += 28;
    int lines = gfx_text_wrap(WX(MARGIN), WY(y), a->text[0] ? a->text : "No description.", area.w - 2 * MARGIN, 20,
                              theme->text);
    y += lines * 20 + 24;
    /* information: a table of the facts */
    heading(MARGIN, y, "Information");
    y += 28;
    char size_text[24], added[24];
    text_append_size(size_text, a->size);
    text_copy(added, a->added[0] ? a->added : "-", 11); /* the date of YYYY-MM-DD HH:MM */
    const char *facts[][2] = {{"Developer", a->developer},
                              {"Category", tr(a->category)},
                              {"Version", version_of(a)},
                              {"Size", size_text},
                              {"Added", added},
                              {"Program", a->program},
                              {"Source", a->repo[0] ? a->repo : tr("This computer (/Store)")}};
    int label_w = 0;
    for (unsigned f = 0; f < sizeof(facts) / sizeof(facts[0]); ++f)
        if (gfx_text_width(tr(facts[f][0])) > label_w)
            label_w = gfx_text_width(tr(facts[f][0]));
    for (unsigned f = 0; f < sizeof(facts) / sizeof(facts[0]); ++f)
    {
        gfx_text(WX(MARGIN), WY(y), tr(facts[f][0]), theme->muted);
        gfx_text_fit(WX(MARGIN + label_w + 24), WY(y), facts[f][1], area.w - 2 * MARGIN - label_w - 24, theme->text);
        y += 22;
    }
    y += 24;
    y = draw_comments(y);
    /* similar apps: those it names, then others of its category, then the rest */
    heading(MARGIN, y, "Similar apps");
    y += 28;
    int chosen[APP_LIMIT], count = 0;
    char list[64];
    text_copy(list, a->similar, sizeof(list));
    for (char *p = list; *p; ++p)
        if (*p == ',')
            *p = ' ';
    char *cursor = list;
    for (char *word = text_word(&cursor); word[0]; word = text_word(&cursor))
    {
        int index = find_app(word);
        bool seen = index == current;
        for (int k = 0; k < count; ++k)
            seen |= chosen[k] == index;
        if (index >= 0 && !seen && count < 4)
            chosen[count++] = index;
    }
    for (int pass = 0; pass < 2; ++pass)
        for (int i = 0; i < app_count && count < 4; ++i)
        {
            bool seen = i == current;
            for (int k = 0; k < count; ++k)
                seen |= chosen[k] == i;
            if (!seen && (pass == 1 || text_same_nocase(apps[i].category, a->category)))
                chosen[count++] = i;
        }
    return count ? draw_cards(y, chosen, count, false, false) : none_text(y, "No other apps yet.");
}

/* The comments of the app of the page (on this computer only) */
static int draw_comments(int y)
{
    /* comments */
    heading(MARGIN, y, "Comments");
    button(area.w - MARGIN - 150, y - 8, 150, 30, "Write a comment", false, HIT_COMMENT, 0);
    y += 32;
    gfx_text(WX(MARGIN), WY(y), "Comments stay on this computer, in your home folder.", theme->muted);
    y += 26;
    if (!comment_count)
        y = none_text(y, "No comments yet.");
    for (int i = comment_count - 1; i >= 0; --i)
    {
        const comment_t *c = &comments[i];
        int text_lines = gfx_text_lines(c->text, area.w - 2 * MARGIN - 24);
        int h = 30 + text_lines * 18 + 8;
        surface(MARGIN, y, area.w - 2 * MARGIN, h, 12, false);
        gfx_text(WX(MARGIN + 12), WY(y + 8), c->author, theme->text);
        gfx_text(WX(MARGIN + 12) + 1, WY(y + 8), c->author, theme->text);
        gfx_text(WX(MARGIN + 12 + gfx_text_width(c->author) + 16), WY(y + 8), c->date, theme->muted);
        const char *remove = "Delete";
        int rx = area.w - MARGIN - 12 - gfx_text_width(remove);
        gfx_text(WX(rx), WY(y + 8), remove, hovered(HIT_DELETE, i) ? theme->error : theme->muted);
        add_hit(rx - 4, y + 4, gfx_text_width(remove) + 8, 24, HIT_DELETE, i);
        gfx_text_wrap(WX(MARGIN + 12), WY(y + 30), c->text, area.w - 2 * MARGIN - 24, 18, theme->text);
        y += h + 10;
    }
    y += 14;
    return y;
}

static void paint_content(ui_widget_t *widget)
{
    area = widget->area;
    view_top = scroll.first * STEP;
    hit_count = 0;
    gfx_fill(area.x, area.y, area.w, area.h, theme->window);
    if (zoomed >= 0 && zoomed < shot_count)
    {
        /* a screenshot as large as the view allows */
        gui_image_t *image = &shots[zoomed];
        int w = image->width, h = image->height;
        int room_w = area.w - 40 < ZOOM_W ? area.w - 40 : ZOOM_W, room_h = area.h - 60 < ZOOM_H ? area.h - 60 : ZOOM_H;
        if (w > room_w)
        {
            h = h * room_w / w;
            w = room_w;
        }
        if (h > room_h)
        {
            w = w * room_h / h;
            h = room_h;
        }
        gfx_fill(area.x, area.y, area.w, area.h, 0x0D1117u);
        if (w > 0 && h > 0)
        {
            image_scale(image, big, w, h, w);
            gfx_blit(area.x + (area.w - w) / 2, area.y + 16, big, w, h, w);
        }
        const char *hint = "A click or Esc goes back.";
        gfx_text(area.x + (area.w - gfx_text_width(hint)) / 2, area.y + area.h - 30, hint, 0x8B949Eu);
        content_height = area.h;
        return;
    }
    int y = 20;
    if (view == VIEW_APP && current >= 0)
        y = draw_app(y);
    else if (view == VIEW_CATEGORY && category >= 0)
    {
        bool over = hovered(HIT_BACK, 0);
        gfx_text(WX(MARGIN), WY(y), "< Back", over ? theme->accent : theme->muted);
        add_hit(MARGIN - 4, y - 4, 64, 24, HIT_BACK, 0);
        y += 30;
        big_text(WX(MARGIN), WY(y), categories[category], 2, theme->text);
        y += 48;
        y = draw_category(y, categories[category], "No apps in this category yet.");
    }
    else
        switch (tabs->value)
        {
        case TAB_CATEGORIES:
            y = draw_categories(y);
            break;
        case TAB_UPDATES:
            y = draw_updates(y);
            break;
        case TAB_INSTALLED:
            y = draw_rows(y, false);
            break;
        default:
            y = draw_home(y);
            break;
        }
    content_height = y + 24;
}

/* After a paint the height of the content is known: the scroll bar follows it. */
static void fit_scroll(void)
{
    int total = (content_height + STEP - 1) / STEP;
    int visible = content->area.h / STEP;
    if (total != scroll.total || visible != scroll.visible)
    {
        scroll.total = total;
        scroll.visible = visible;
        scroll_clamp(&scroll);
        ui_refresh(bar);
    }
}

/* Lays the content out without drawing, so the scroll bar knows its height. */
static void measure(void)
{
    gfx_set_clip(&(rect_t){0, 0, 0, 0});
    paint_content(content);
    gfx_set_clip(&(rect_t){0, 0, gui_width(), gui_height()});
    fit_scroll();
}

static void show_list(void)
{
    hover_kind = 0;
    hover_value = -1;
    view = VIEW_LIST;
    current = category = -1;
    zoomed = -1;
    free_shots();
    scroll.first = 0;
    say_default();
    measure();
    ui_refresh(content);
}

static void open_app(int index)
{
    if (index < 0 || index >= app_count)
        return;
    if (view != VIEW_APP)
        previous_view = view;
    view = VIEW_APP;
    current = index;
    hover_kind = 0;
    hover_value = -1;
    zoomed = -1;
    load_shots(&apps[index]);
    load_comments(&apps[index]);
    scroll.first = 0;
    char text[96];
    text_append(text_append(text_append(text, apps[index].name), " - "), apps[index].developer);
    say(text);
    measure();
    ui_refresh(content);
}

static void go_back(void)
{
    if (zoomed >= 0)
    {
        zoomed = -1;
        ui_refresh(content);
        return;
    }
    if (view == VIEW_APP && previous_view == VIEW_CATEGORY && category >= 0)
    {
        view = VIEW_CATEGORY;
        free_shots();
        current = -1;
        scroll.first = 0;
        paint_content(content);
        fit_scroll();
        ui_refresh(content);
        return;
    }
    show_list();
}

static void tab_changed(ui_widget_t *widget)
{
    (void)widget;
    previous_view = VIEW_LIST;
    load_drivers(); /* the driver command may have changed them meanwhile */
    say_default();
    show_list();
}

/* A category's apps, as a click on its tile shows them */
static void open_category(int index)
{
    view = VIEW_CATEGORY;
    previous_view = VIEW_CATEGORY;
    category = index;
    scroll.first = 0;
    paint_content(content);
    fit_scroll();
    ui_refresh(content);
}

/* Repositories */

typedef store_repo_t repo_t;

static bool starts_nocase(const char *text, const char *prefix)
{
    while (*prefix && text_upper(*text) == text_upper(*prefix))
        ++text, ++prefix;
    return !*prefix;
}

static bool find_nocase(const char *text, const char *word)
{
    for (; *text; ++text)
        if (starts_nocase(text, word))
            return true;
    return false;
}

static repo_t repos[REPO_LIMIT];
static int repo_count;
static int downloaded, download_failures;
static bool refresh_pending;

/* Why All apps is empty, translated (empty_state's tr leaves a translation as it is) */
static const char *no_apps_text(void)
{
    if (refresh_pending)
        return tr("Asking the repository for its apps...");
    if (!repo_count)
        return tr("No apps: /Store/REPOS.CFG names no repository.");
    if (download_failures)
        return tr("The repository could not be reached. Connect to the internet.");
    return tr("The repository has no apps yet.");
}
static char wanted[16]; /* the ID given to Store.bin, when only a repository has it */

static void repo_line(char *line)
{
    /* only https: the repository's server shows a certificate SYtem trusts; key= its own key */
    if (repo_count < REPO_LIMIT && store_repo_parse(line, &repos[repo_count]))
        ++repo_count;
}

/* GETs base + id/file; the body stays in *response (http_free) */
static bool download(const repo_t *r, const char *id, const char *file, uint32_t limit, http_response_t *response)
{
    char address[300];
    text_append(text_append(text_append(text_append(address, r->url), id), id[0] ? "/" : ""), file);
    http_url_t url;
    *response = (http_response_t){0};
    if (!http_parse_url(address, &url) || !url.secure)
        return false;
    int32_t result = http_fetch(&url, limit, response, 0);
    if (result < 0)
        return false;
    if (response->status != 200)
    {
        http_free(response);
        return false;
    }
    return true;
}

static bool save_file(const char *path, const uint8_t *data, uint32_t size)
{
    (void)app_api->create_file(path);
    return app_api->write_file(path, data, size) == FAT32_OK;
}

/* The Sha256= value in an APP.CFG of /Store/Net, "" when none */
static char known_sha[2 * SHA256_SIZE + 1];

static void sha_line(char *line)
{
    if (starts_nocase(line, "Sha256="))
        text_copy(known_sha, line + 7, sizeof(known_sha));
}

/* A downloaded file may be kept: it has the checksum the index gives it, or the index gives
   none and the repository has no key (docs/STORE.TXT) */
static bool file_trusted(const repo_t *r, const store_entry_t *e, const char *file, const http_response_t *got)
{
    uint8_t sha[SHA256_SIZE];
    if (!store_entry_sha(e, file, sha))
        return !r->has_key;
    return store_sha_same(got->body, got->body_size, sha);
}

/* One line of INDEX.TXT: ID PROGRAM.BIN SHA256 [FILE[:SHA256]...]; the app is downloaded when
   it is new or its checksum changed */
static void sync_app(const repo_t *r, char *line, char *taken, unsigned taken_capacity)
{
    store_entry_t listed;
    if (!store_entry_parse(line, &listed))
        return;
    char *id = listed.id, *program = listed.program;
    char sha[2 * SHA256_SIZE + 1];
    for (unsigned k = 0; k < SHA256_SIZE; ++k)
    {
        sha[2 * k] = "0123456789abcdef"[listed.program_sha[k] >> 4];
        sha[2 * k + 1] = "0123456789abcdef"[listed.program_sha[k] & 15u];
    }
    sha[2 * SHA256_SIZE] = '\0';
    /* an ID of /Store, or one an earlier repository gave, stays theirs */
    char path[PATH_CAPACITY];
    fat32_entry_t entry;
    text_append(text_append(text_append(path, STORE_FOLDER "/"), id), "/APP.CFG");
    char mark[12];
    text_append(text_append(text_append(mark, " "), id), " ");
    if (app_api->stat(path, &entry) == FAT32_OK || find_nocase(taken, mark))
        return;
    if (text_length(taken) + text_length(mark) < taken_capacity)
        text_append(taken + text_length(taken), mark + 1);
    char folder[PATH_CAPACITY];
    text_append(text_append(folder, NET_FOLDER "/"), id);
    text_append(text_append(path, folder), "/APP.CFG");
    known_sha[0] = '\0';
    char program_path[PATH_CAPACITY];
    text_append(text_append(text_append(program_path, folder), "/"), program);
    if (text_file_lines(path, sha_line) && text_same_nocase(known_sha, sha) &&
        app_api->stat(program_path, &entry) == FAT32_OK)
        return; /* up to date */
    char text[120];
    text_append(text_append(text_append(text, tr("Downloading ")), id), "...");
    say(text);
    http_response_t config, binary;
    if (!download(r, id, "APP.CFG", CONFIG_LIMIT, &config))
    {
        ++download_failures;
        return;
    }
    if (!file_trusted(r, &listed, "APP.CFG", &config))
    {
        /* its description and permissions are not the ones the repository signed */
        http_free(&config);
        ++download_failures;
        return;
    }
    if (!download(r, id, program, PROGRAM_LIMIT, &binary))
    {
        http_free(&config);
        ++download_failures;
        return;
    }
    if (!store_sha_same(binary.body, binary.body_size, listed.program_sha))
    {
        /* not what the index promised: nothing of it is kept */
        http_free(&config);
        http_free(&binary);
        ++download_failures;
        return;
    }
    /* APP.CFG goes last: without it the folder is no app yet, and its old checksum goes first */
    (void)app_api->make_directory(NET_FOLDER);
    (void)app_api->make_directory(folder);
    (void)app_api->remove(path, false);
    bool saved = save_file(program_path, binary.body, binary.body_size);
    http_free(&binary);
    for (unsigned f = 0; saved && f < listed.files; ++f)
    {
        const char *file = listed.file[f];
        http_response_t picture;
        if (text_same_nocase(file, "APP.CFG") || text_same_nocase(file, program) ||
            !download(r, id, file, PICTURE_LIMIT, &picture))
            continue;
        if (!file_trusted(r, &listed, file, &picture))
        {
            http_free(&picture);
            continue;
        }
        char file_path[PATH_CAPACITY];
        text_append(text_append(text_append(file_path, folder), "/"), file);
        (void)save_file(file_path, picture.body, picture.body_size);
        http_free(&picture);
    }
    if (saved)
    {
        /* the repository's own lines, without Sha256= and Repository=, then the store's */
        uint32_t room = config.body_size + 2 * SHA256_SIZE + sizeof(r->name) + 40;
        char *out = heap_alloc(room);
        uint32_t used = 0;
        for (uint32_t at = 0; out && at < config.body_size;)
        {
            uint32_t end = at;
            while (end < config.body_size && config.body[end] != '\n')
                ++end;
            const char *start = (const char *)config.body + at;
            bool own = starts_nocase(start, "Sha256=") || starts_nocase(start, "Repository=") ||
                       starts_nocase(start, "Signed=");
            if (!own)
                for (uint32_t k = at; k < end; ++k)
                    if (config.body[k] != '\r')
                        out[used++] = (char)config.body[k];
            if (!own && end > at)
                out[used++] = '\r', out[used++] = '\n';
            at = end + 1;
        }
        if (out)
        {
            char tail[160];
            text_append(text_append(text_append(text_append(text_append(tail, "Sha256="), sha), "\r\nRepository="), r->name),
                        r->has_key ? "\r\nSigned=yes\r\n" : "\r\n");
            for (const char *c = tail; *c; ++c)
                out[used++] = *c;
            saved = save_file(path, (const uint8_t *)out, used);
            heap_free(out);
        }
        else
            saved = false;
    }
    http_free(&config);
    if (saved)
        ++downloaded;
    else
        ++download_failures;
}

/* The last @serial taken from each repository: /Store/Net/SERIALS.CFG, lines NAME=SERIAL */
#define SERIALS_FILE NET_FOLDER "/SERIALS.CFG"
static struct
{
    char name[32];
    uint64_t serial;
} serials[REPO_LIMIT];
static int serial_count;

static void serial_line(char *line)
{
    char *value = line;
    while (*value && *value != '=')
        ++value;
    if (!*value || serial_count >= REPO_LIMIT)
        return;
    *value++ = '\0';
    uint64_t number = 0;
    for (; *value >= '0' && *value <= '9'; ++value)
        number = number * 10u + (uint64_t)(*value - '0');
    text_copy(serials[serial_count].name, line, sizeof(serials[0].name));
    serials[serial_count++].serial = number;
}

static uint64_t *serial_of(const char *name)
{
    for (int i = 0; i < serial_count; ++i)
        if (text_same_nocase(serials[i].name, name))
            return &serials[i].serial;
    if (serial_count >= REPO_LIMIT)
        return 0;
    text_copy(serials[serial_count].name, name, sizeof(serials[0].name));
    serials[serial_count].serial = 0;
    return &serials[serial_count++].serial;
}

static void save_serials(void)
{
    char text[REPO_LIMIT * 56];
    char *end = text;
    *end = '\0';
    for (int i = 0; i < serial_count; ++i)
    {
        char number[24];
        uint64_t v = serials[i].serial;
        int n = 0;
        char digits[24];
        do
            digits[n++] = (char)('0' + v % 10u);
        while ((v /= 10u));
        for (int k = 0; k < n; ++k)
            number[k] = digits[n - 1 - k];
        number[n] = '\0';
        end = text_append(text_append(text_append(text_append(end, serials[i].name), "="), number), "\r\n");
    }
    (void)app_api->make_directory(NET_FOLDER);
    (void)save_file(SERIALS_FILE, (const uint8_t *)text, (uint32_t)(end - text));
}

/* Reads REPOS.CFG and brings the apps of each repository into /Store/Net */
static bool refresh_repositories(void)
{
    repo_count = 0;
    downloaded = download_failures = 0;
    (void)text_file_lines(REPOS_FILE, repo_line);
    if (!repo_count)
        return false;
    char taken[512] = " ";
    serial_count = 0;
    (void)text_file_lines(SERIALS_FILE, serial_line);
    rtc_time_t now;
    uint32_t today = app_api->rtc_read && app_api->rtc_read(&now) && now.year >= 2020
                         ? (uint32_t)now.year * 10000u + now.month * 100u + now.day
                         : 0;
    bool serials_changed = false;
    for (int i = 0; i < repo_count; ++i)
    {
        char text[120];
        text_append(text_append(text_append(text, tr("Checking the repository ")), repos[i].name), "...");
        say(text);
        http_response_t index;
        if (!download(&repos[i], "", "INDEX.TXT", INDEX_LIMIT, &index))
        {
            ++download_failures;
            continue;
        }
        /* a repository with a key: its signature, then format, serial and expiry (docs/STORE.TXT) */
        http_response_t signature = {0};
        bool have_signature = repos[i].has_key && download(&repos[i], "", "INDEX.SIG", 1024, &signature);
        uint64_t *last = serial_of(repos[i].name);
        store_index_info_t info;
        const char *problem = store_index_check(&repos[i], index.body, index.body_size,
                                                have_signature ? signature.body : 0,
                                                have_signature ? signature.body_size : 0, last ? *last : 0, today, &info);
        if (have_signature)
            http_free(&signature);
        if (problem)
        {
            char text[200];
            text_append(text_append(text_append(text_append(text, tr("Repository ")), repos[i].name), ": "), tr(problem));
            say(text);
            ++download_failures;
            http_free(&index);
            continue;
        }
        if (last && info.has_serial && info.serial > *last)
        {
            *last = info.serial;
            serials_changed = true;
        }
        char *body = heap_alloc(index.body_size + 1);
        if (body)
        {
            for (uint32_t k = 0; k < index.body_size; ++k)
                body[k] = (char)index.body[k];
            body[index.body_size] = '\0';
            for (char *line = body; *line;)
            {
                char *end = line;
                while (*end && *end != '\n')
                    ++end;
                bool more = *end != '\0';
                *end = '\0';
                if (end > line && end[-1] == '\r')
                    end[-1] = '\0';
                sync_app(&repos[i], line, taken, sizeof(taken));
                line = more ? end + 1 : end;
            }
            heap_free(body);
        }
        http_free(&index);
    }
    if (serials_changed)
        save_serials();
    return true;
}

/* Install, Open, Remove */

static void install_driver(const store_driver_t *d);
static void remove_driver(const store_driver_t *d);

static void install(const store_app_t *a)
{
    if (a->driver)
    {
        if (driver_of(a))
            install_driver(driver_of(a));
        return;
    }
    if (asks_for(a, "network"))
    {
        char question[160];
        text_append(text_append(text_append(question, a->name), " "),
                    tr("will use the network: it may send and receive data on the internet. Install it?"));
        if (!gui_confirm("Install", question))
            return;
    }
    char source[PATH_CAPACITY], target[PATH_CAPACITY];
    make_path(source, a, a->program);
    installed_path(target, a);
    fat32_result_t result = app_api->copy(source, target);
    char text[120];
    if (result == FAT32_OK)
    {
        remember(a);
        note_history(DONE_INSTALL, a->name, version_of(a));
        gui_notify_files(APPS_FOLDER);
        text_append(text_append(text, a->name), " is installed. Start lists it under All programs.");
        say(text);
    }
    else
    {
        gui_alert("Install", result == FAT32_PERMISSION && a->repo[0] ? "The downloaded program is not the one the repository's index names (another SHA-256), so it was not installed. Check again to download it anew."
                             : result == FAT32_PERMISSION ? "SYStore may install programs only when it runs as " APPS_FOLDER "/Store.bin."
                             : result == FAT32_NO_SPACE ? "The disk is full."
                                                    : "The program could not be copied to " APPS_FOLDER ".");
    }
    ui_refresh(content);
}

/* The repository's version over the installed one (the kernel lets the store overwrite only
   programs its record names, so an app from before the record gets one first) */
static bool update_app(const store_app_t *a, bool tell)
{
    if (a->driver)
    {
        if (!driver_of(a))
            return false;
        install_driver(driver_of(a)); /* the kernel replaces the file and restarts it */
        return !has_update(a);
    }
    char source[PATH_CAPACITY], target[PATH_CAPACITY];
    make_path(source, a, a->program);
    installed_path(target, a);
    if (!record_of(a))
    {
        record_t *r = record_count < RECORD_LIMIT ? &records[record_count++] : 0;
        if (r)
        {
            *r = (record_t){0};
            text_copy(r->id, a->id, sizeof(r->id));
            text_copy(r->program, a->program, sizeof(r->program));
            text_copy(r->version, "?", sizeof(r->version));
            (void)save_records();
        }
    }
    fat32_result_t result = app_api->copy(source, target);
    if (result == FAT32_OK)
    {
        remember(a);
        note_history(DONE_UPDATE, a->name, version_of(a));
    }
    if (tell)
    {
        char text[120];
        if (result == FAT32_OK)
        {
            gui_notify_files(APPS_FOLDER);
            text_append(text_append(text_append(text_append(text, a->name), tr(" is updated to version ")), version_of(a)), ".");
            say(text);
        }
        else
            gui_alert("Update", result == FAT32_PERMISSION ? "SYStore may update only the programs it installed."
                                : result == FAT32_NO_SPACE ? "The disk is full."
                                                           : "The new version could not be copied.");
        measure();
        ui_refresh(content);
    }
    return result == FAT32_OK;
}

static void update_all(void)
{
    int done = 0, failed = 0;
    for (int i = 0; i < app_count; ++i)
        if (has_update(&apps[i]))
        {
            if (update_app(&apps[i], false))
                ++done;
            else
                ++failed;
        }
    gui_notify_files(APPS_FOLDER);
    char text[96];
    char *end = text_append(text_append_number(text, (uint32_t)done), tr(done == 1 ? " app updated" : " apps updated"));
    if (failed)
        text_append(text_append(text_append_number(text_append(end, ", "), (uint32_t)failed), " "), tr("could not be updated"));
    say(text);
    measure();
    ui_refresh(content);
}

static void remove_app(const store_app_t *a)
{
    if (a->driver)
    {
        if (driver_of(a))
            remove_driver(driver_of(a));
        return;
    }
    char question[96];
    text_append(text_append(text_append(question, "Remove "), a->name), " from this computer?");
    if (!gui_confirm("Remove", question))
        return;
    char path[PATH_CAPACITY];
    installed_path(path, a);
    fat32_result_t result = app_api->remove(path, false);
    if (result == FAT32_OK)
    {
        forget(a);
        note_history(DONE_REMOVE, a->name, version_of(a));
        gui_notify_files(APPS_FOLDER);
        char text[96];
        text_append(text_append(text, a->name), " is removed.");
        say(text);
    }
    else
        gui_alert("Remove", result == FAT32_PERMISSION ? "Only programs of the store can be removed here."
                                                       : "The program could not be removed.");
    ui_refresh(content);
}

/* Install, Update and Remove of a driver: the kernel does the work (driver_control) */
static void install_driver(const store_driver_t *d)
{
    bool update = d->installed[0] != '\0';
    int32_t result = app_api->driver_control(d->id, DRIVER_INSTALL, "");
    char text[120];
    if (result >= 0)
    {
        text_append(text_append(text, d->name), tr(update ? " is updated." : " is installed and running."));
        say(text);
    }
    else
        gui_alert(update ? "Update" : "Install",
                  result == PROCESS_DENIED  ? "Only an administrator may install drivers."
                  : result == PROCESS_BUSY ? "The driver did not stop in time. Try again in a moment."
                                           : "The driver could not be installed.");
    load_drivers();
    ui_refresh(content);
}

static void remove_driver(const store_driver_t *d)
{
    char question[120];
    text_append(text_append(text_append(question, tr("Remove ")), d->name), tr("? The cards it drives stop working until it is installed again."));
    if (!gui_confirm("Remove", question))
        return;
    int32_t result = app_api->driver_control(d->id, DRIVER_REMOVE, "");
    char text[120];
    if (result >= 0)
    {
        text_append(text_append(text, d->name), tr(" is removed."));
        say(text);
    }
    else
        gui_alert("Remove", result == PROCESS_DENIED  ? "Only an administrator may remove drivers."
                            : result == PROCESS_BUSY ? "The driver did not stop in time. Try again in a moment."
                                                     : "The driver could not be removed.");
    load_drivers();
    ui_refresh(content);
}

static void open_installed(const store_app_t *a)
{
    char path[PATH_CAPACITY];
    installed_path(path, a);
    if (gui_launch(path, 0) < 0)
        gui_alert("Open", "The program could not start.");
}

static void write_comment(void)
{
    store_app_t *a = &apps[current];
    char text[COMMENT_CAPACITY] = "";
    char title[64];
    text_append(text_append(title, "Comment on "), a->name);
    if (!gui_prompt(title, "Your comment:", text, sizeof(text)) || !text[0])
        return;
    for (char *p = text; *p; ++p)
        if (*p == '|' || *p == '\n' || *p == '\r')
            *p = ' ';
    if (comment_count == COMMENT_LIMIT)
    {
        for (int i = 1; i < comment_count; ++i)
            comments[i - 1] = comments[i];
        --comment_count;
    }
    comment_t *c = &comments[comment_count++];
    *c = (comment_t){0};
    rtc_time_t t;
    if (app_api->rtc_read(&t))
    {
        char *end = text_append_number(c->date, t.year);
        *end++ = '-';
        end = text_append_two_digits(end, t.month);
        *end++ = '-';
        end = text_append_two_digits(end, t.day);
        *end++ = ' ';
        end = text_append_two_digits(end, t.hour);
        *end++ = ':';
        text_append_two_digits(end, t.minute);
    }
    text_copy(c->author, user_name, sizeof(c->author));
    text_copy(c->text, text, sizeof(c->text));
    if (!save_comments(a))
    {
        --comment_count;
        gui_alert("Comment", "The comment could not be saved in your home folder.");
    }
    else
        say("Your comment is saved on this computer.");
    measure();
    ui_refresh(content);
}

static void delete_comment(int index)
{
    if (index < 0 || index >= comment_count || !gui_confirm("Comment", "Delete this comment?"))
        return;
    comment_t removed = comments[index];
    for (int i = index + 1; i < comment_count; ++i)
        comments[i - 1] = comments[i];
    --comment_count;
    if (!save_comments(&apps[current]))
    {
        for (int i = comment_count; i > index; --i)
            comments[i] = comments[i - 1];
        comments[index] = removed;
        ++comment_count;
        gui_alert("Comment", "The comment could not be deleted.");
    }
    measure();
    ui_refresh(content);
}

/* Mouse and keys */

static const hit_t *hit_at(int x, int y)
{
    int cy = y + view_top;
    for (int i = hit_count - 1; i >= 0; --i)
        if (rect_contains(&hits[i].area, x, cy))
            return &hits[i];
    return 0;
}

static void act(const hit_t *hit)
{
    switch (hit->kind)
    {
    case HIT_APP:
        open_app(hit->value);
        break;
    case HIT_CATEGORY:
        open_category(hit->value);
        break;
    case HIT_SORT:
        sort_order = hit->value;
        save_preferences();
        gui_refresh();
        break;
    case HIT_FILTER:
        result_filter = hit->value;
        gui_refresh();
        break;
    case HIT_NOTIFY:
        notify_updates = !notify_updates;
        save_preferences();
        gui_refresh();
        break;
    case HIT_AUTO:
        auto_updates = !auto_updates;
        save_preferences();
        gui_refresh();
        break;
    case HIT_UPDATE:
        update_app(&apps[hit->value], true);
        break;
    case HIT_UPDATE_ALL:
        if (hit->value < 0)
        {
            (void)refresh_repositories();
            load_store();
            load_records();
            say_default();
            measure();
            ui_refresh(content);
            break;
        }
        update_all();
        break;
    case HIT_OPEN_APP:
        open_installed(&apps[hit->value]);
        break;
    case HIT_REMOVE_APP:
        remove_app(&apps[hit->value]);
        break;
    case HIT_BACK:
        go_back();
        break;
    case HIT_INSTALL:
        install(&apps[current]);
        break;
    case HIT_OPEN:
        open_installed(&apps[current]);
        break;
    case HIT_REMOVE:
        remove_app(&apps[current]);
        break;
    case HIT_SHOT:
        zoomed = hit->value;
        ui_refresh(content);
        break;
    case HIT_COMMENT:
        write_comment();
        break;
    case HIT_DELETE:
        delete_comment(hit->value);
        break;
    case HIT_GET:
    {
        const store_app_t *a = &apps[hit->value];
        if (!installed(a))
            install(a);
        else if (has_update(a))
            (void)update_app(a, true);
        else if (a->driver)
            open_app(hit->value); /* Installed or System: its page */
        else
            open_installed(a);
        break;
    }
    case HIT_SEARCH:
        searching = true;
        ui_refresh(content);
        break;
    default:
        break;
    }
}

static void content_mouse(ui_widget_t *widget, int event, int x, int y)
{
    (void)widget;
    if (event == UI_MOUSE_WHEEL)
    {
        if (zoomed < 0 && scroll_by(&scroll, x * 6))
        {
            ui_refresh(content);
            ui_refresh(bar);
        }
        return;
    }
    if (event == UI_MOUSE_LEAVE)
    {
        if (hover_kind)
        {
            hover_kind = 0;
            hover_value = -1;
            ui_refresh(content);
        }
        return;
    }
    /* what is clicked acts when the button is let go over the same thing it was pressed on */
    static hit_t held;
    static bool holding;
    if (zoomed >= 0)
    {
        if (event == UI_MOUSE_PRESS)
            holding = true;
        else if (event == UI_MOUSE_RELEASE && holding)
        {
            holding = false;
            zoomed = -1;
            ui_refresh(content);
        }
        return;
    }
    const hit_t *hit = hit_at(x, y);
    if (event == UI_MOUSE_MOVE)
    {
        int kind = hit ? hit->kind : 0, value = hit ? hit->value : -1;
        if (kind != hover_kind || value != hover_value)
        {
            hover_kind = kind;
            hover_value = value;
            ui_refresh(content);
        }
        return;
    }
    if (event == UI_MOUSE_PRESS)
    {
        holding = hit != 0;
        if (hit)
            held = *hit;
        if (searching && (!hit || hit->kind != HIT_SEARCH))
        {
            searching = false;
            ui_refresh(content);
        }
    }
    else if (event == UI_MOUSE_RELEASE && holding)
    {
        holding = false;
        if (hit && hit->kind == held.kind && hit->value == held.value)
        {
            hit_t chosen = *hit;
            act(&chosen);
        }
    }
}

static void scrolled(ui_widget_t *widget)
{
    (void)widget;
    ui_refresh(content);
}

/* The query changed: Discover shows the apps that match it, from the top */
static void search_changed(void)
{
    if (tabs->value != TAB_DISCOVER)
        ui_set_value(tabs, TAB_DISCOVER);
    previous_view = VIEW_LIST;
    show_list();
    ui_refresh(bar);
}

static void key(uint8_t key, uint8_t mods)
{
    unsigned length = text_length(query);
    if ((mods & KEY_MOD_CTRL) && (key == 'f' || key == 'F'))
    {
        searching = true;
        search_changed();
        return;
    }
    if (mods & (KEY_MOD_CTRL | KEY_MOD_ALT))
    {
        if (key == KEY_LEFT && (mods & KEY_MOD_ALT))
            go_back();
        return;
    }
    /* letters search; a space only adds to a query already begun (otherwise it scrolls) */
    if (key >= 32 && key < 127 && zoomed < 0 && (key != ' ' || length) && length + 1 < sizeof(query))
    {
        query[length] = (char)key;
        query[length + 1] = '\0';
        searching = true;
        search_changed();
        return;
    }
    /* Backspace and Esc edit the query on the list; on an app's page they go back */
    if (((key == '\b' && length) || (key == 27 && length)) && view == VIEW_LIST && zoomed < 0)
    {
        if (key == 27)
            query[0] = '\0';
        else
            query[text_previous(query, length)] = '\0';
        searching = query[0] != '\0';
        search_changed();
        return;
    }
    int page = scroll.visible > 4 ? scroll.visible - 4 : 1;
    bool moved = false;
    switch (key)
    {
    case 27:
    case '\b':
        if (zoomed >= 0 || view != VIEW_LIST)
            go_back();
        else if (key == 27)
            gui_quit();
        return;
    case KEY_UP: moved = scroll_by(&scroll, -4); break;
    case KEY_DOWN: moved = scroll_by(&scroll, 4); break;
    case KEY_PAGE_UP: moved = scroll_by(&scroll, -page); break;
    case KEY_PAGE_DOWN:
    case ' ': moved = scroll_by(&scroll, page); break;
    case KEY_HOME: moved = scroll_by(&scroll, -scroll.total); break;
    case KEY_END: moved = scroll_by(&scroll, scroll.total); break;
    case KEY_F5:
        (void)refresh_repositories();
        load_store();
        load_records();
        show_list();
        return;
    default:
        return;
    }
    if (moved)
    {
        ui_refresh(content);
        ui_refresh(bar);
    }
}

/* The content starts below the top row, or below the tabs when they had to leave it */
static void place_parts(void)
{
    int top = ui_top() + 4;
    if (content->y != top)
    {
        content->y = (int16_t)top;
        bar->y = (int16_t)top;
        ui_layout();
    }
}

static void resized(void)
{
    place_parts();
    measure();
}

/* Another program installed or removed something: the buttons follow. */
static void files_changed(const char *folder)
{
    if (text_same_nocase(folder, APPS_FOLDER))
        ui_refresh(content);
}

static void find_user(void)
{
    account_info_t me;
    if (app_api->account(ACCOUNT_SELF, (uint32_t)(uintptr_t)&me, 0, 0) == 1 && me.name[0])
    {
        text_copy(user_name, me.name, sizeof(user_name));
        text_copy(home, me.home, sizeof(home));
    }
    else
        text_copy(user_name, "You", sizeof(user_name));
    const char *env_home = app_api->env_get("HOME");
    if (env_home && env_home[0])
        text_copy(home, env_home, sizeof(home));
    unsigned length = text_length(home);
    while (length && home[length - 1] == '/')
        home[--length] = '\0';
}

static void say_downloads(void)
{
    if (!downloaded && !download_failures)
        return;
    char text[160];
    char *end = text;
    *end = '\0';
    if (downloaded)
        end = text_append(text_append_number(text_append(end, tr("From the repositories: ")), (uint32_t)downloaded),
                          tr(" new or changed app(s)"));
    if (download_failures)
        end = text_append(text_append_number(text_append(end, downloaded ? "; " : ""), (uint32_t)download_failures),
                          tr(" could not be downloaded"));
    text_append(end, ".");
    say(text);
}

/* The repositories are asked once the window shows */
static void tick(uint32_t now)
{
    (void)now;
    if (!refresh_pending)
        return;
    refresh_pending = false;
    if (!refresh_repositories())
        return;
    char opened[sizeof(apps[0].id)] = "";
    if (wanted[0])
        text_copy(opened, wanted, sizeof(opened));
    else if (view == VIEW_APP && current >= 0)
        text_copy(opened, apps[current].id, sizeof(opened));
    wanted[0] = '\0';
    char shown_category[sizeof(categories[0])] = "";
    if (view == VIEW_CATEGORY && category >= 0)
        text_copy(shown_category, categories[category], sizeof(shown_category));
    load_store();
    load_records();
    say_default();
    say_downloads();
    if (opened[0] && find_app(opened) >= 0)
        open_app(find_app(opened));
    else
    {
        show_list();
        for (int i = 0; shown_category[0] && i < category_count; ++i)
            if (text_same_nocase(categories[i], shown_category))
                open_category(i);
    }
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 8)
        return -1;
    app_bind(api);
    /* Store.bin check (the desktop starts it at sign-in): a notice when updates are ready */
    const char *asked = text_arguments();
    if (asked && text_same_nocase(asked, "check"))
    {
        checking = true;
        find_user();
        load_preferences();
        if (!notify_updates && !auto_updates)
            return 0;
        /* the desktop draws its icons and starts its programs first */
        app_api->sleep(CHECK_DELAY_MS);
        if (!gui_connect())
            return 0;
        load_store();
        load_records();
        load_history();
        /* AUTO=ON: the apps' updates go in now (not the drivers': they restart, so they wait for
           the Updates tab); the notice names them */
        char updated[120] = "", *at = updated;
        int done = 0;
        for (int i = 0; auto_updates && i < app_count; ++i)
            if (!apps[i].driver && has_update(&apps[i]) && update_app(&apps[i], false))
            {
                if (text_length(updated) + text_length(apps[i].name) + 4 < sizeof(updated))
                    at = text_append(text_append(at, done ? ", " : ""), apps[i].name);
                ++done;
            }
        if (done && notify_updates)
        {
            char text[160];
            text_append(text_append(text_append(text, tr(done == 1 ? "Updated: " : "Updated apps: ")), updated), ".");
            gui_notify("SYStore", text, "/GUI/Apps/Store.bin");
        }
        if (done)
            gui_notify_files(APPS_FOLDER);
        int count = update_count();
        if (count > 0 && notify_updates)
        {
            char text[96];
            text_append(text_append_number(text, (uint32_t)count), tr(count == 1 ? " update is ready." : " updates are ready."));
            gui_notify("SYStore", text, "/GUI/Apps/Store.bin");
        }
        return 0;
    }
    gui_spec_t spec = {.title = "SYStore", .width = 860, .height = 600, .min_width = 620, .min_height = 420,
                       .flags = WINDOW_FULL, .x = GUI_PLACE, .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    if (!make_picture_memory())
    {
        gui_alert("SYStore", "There is not enough memory for the pictures of the store.");
        return 1;
    }
    make_mask(logo_mask, LOGO);
    make_mask(card_mask, CARD_LOGO);
    find_user();
    load_preferences();
    load_store(); /* with the drivers */
    load_records();
    load_history();
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    tabs = ui_tabs(8, 6, -8, tab_names, TAB_COUNT, tab_changed);
    content = ui_canvas(0, CONTENT_TOP, -SCROLLBAR_WIDTH, -UI_STATUS_HEIGHT, paint_content, content_mouse);
    content->flags |= UI_OPAQUE;
    bar = ui_scrollbar(-SCROLLBAR_WIDTH, CONTENT_TOP, SCROLLBAR_WIDTH, -UI_STATUS_HEIGHT, &scroll, false, scrolled);
    status = ui_status(status_text);
    ui_top_widget(tabs);
    place_parts();
    ui_layout();
    say_default();
    const char *argument = text_arguments();
    /* an app's ID opens its page; a tab's name (store updates) that tab, a category's name
       (store drivers) the category */
    int named_category = -1;
    for (int i = 0; argument && i < TAB_COUNT; ++i)
        if (text_same_nocase(argument, tab_names[i]))
            ui_set_value(tabs, i);
    for (int i = 0; argument && i < category_count; ++i)
        if (text_same_nocase(argument, categories[i]))
            named_category = i;
    if (argument && argument[0] && find_app(argument) >= 0)
        open_app(find_app(argument));
    else
    {
        tab_changed(tabs);
        if (named_category >= 0)
        {
            ui_set_value(tabs, TAB_CATEGORIES);
            open_category(named_category);
        }
    }
    /* an app only a repository has opens once it is downloaded */
    if (argument && argument[0] && find_app(argument) < 0 && named_category < 0)
        text_copy(wanted, argument, sizeof(wanted));
    refresh_pending = true;
    ui_run(&(gui_handlers_t){.key = key, .resize = resized, .files = files_changed, .tick = tick, .tick_ms = 300});
    return 0;
}

/* SYStore is an ELF program (its heap holds the downloads) */
int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    return app_entry(app_api);
}
