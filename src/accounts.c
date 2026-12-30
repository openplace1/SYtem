#include "accounts.h"
#include "console.h"
#include "crypto.h"
#include "environment.h"
#include "fat32.h"
#include "input.h"
#include "levels.h"
#include "process.h"
#include "random.h"
#include "scheduler.h"

/* User accounts: see accounts.h. The file is read again for every question, so a change made
   by any program is seen at once; it is small (ACCOUNT_LIMIT lines).

   The kernel runs with interrupts off and switches processes only where it waits, so the
   records below never change under a function, except across derive: it pauses for other
   processes, which may change the file meanwhile. Whatever derives works on a copy of the
   record and reads the file again before it uses the result. */

#define FILE_CAPACITY 4096u
#define SALT_SIZE 16u
#define KEY_SIZE 32u
#define FIRST_ID 1000u

typedef struct
{
    char name[ACCOUNT_NAME_CAPACITY];
    uint16_t id;
    bool admin;
    bool automatic;
    uint8_t salt[SALT_SIZE];
    uint8_t key[KEY_SIZE];
    uint32_t rounds; /* of PBKDF2 for key */
} record_t;

static record_t records[ACCOUNT_LIMIT];
static unsigned record_count;
static uint8_t file_data[FILE_CAPACITY];

static void wipe(void *data, uint32_t size)
{
    volatile uint8_t *bytes = data;
    while (size--)
        *bytes++ = 0;
}

static unsigned length_of(const char *text)
{
    unsigned length = 0;
    while (text[length])
        ++length;
    return length;
}

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

/* 1 to 8 of a-z and 0-9, starting with a letter; capital letters are taken as small ones */
static bool clean_name(const char *name, char out[ACCOUNT_NAME_CAPACITY])
{
    unsigned i = 0;
    if (!name)
        return false;
    for (; name[i]; ++i)
    {
        char c = lower(name[i]);
        if (i >= ACCOUNT_NAME_CAPACITY - 1 || !((c >= 'a' && c <= 'z') || (i && c >= '0' && c <= '9')))
            return false;
        out[i] = c;
    }
    out[i] = '\0';
    return i > 0;
}

static bool good_password(const char *password)
{
    if (!password || !password[0])
        return false;
    unsigned i = 0;
    for (; password[i]; ++i)
        if (i >= ACCOUNT_PASSWORD_CAPACITY - 1 || (uint8_t)password[i] < 32 || password[i] == 127)
            return false;
    return true;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    c = lower(c);
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static bool read_hex(const char *text, unsigned length, uint8_t *out, unsigned size)
{
    if (length != size * 2)
        return false;
    for (unsigned i = 0; i < size; ++i)
    {
        int high = hex_value(text[2 * i]);
        int low = hex_value(text[2 * i + 1]);
        if (high < 0 || low < 0)
            return false;
        out[i] = (uint8_t)(high << 4 | low);
    }
    return true;
}

static char *write_hex(char *out, const uint8_t *data, unsigned size)
{
    static const char digits[] = "0123456789abcdef";
    for (unsigned i = 0; i < size; ++i)
    {
        *out++ = digits[data[i] >> 4];
        *out++ = digits[data[i] & 15];
    }
    return out;
}

/* ":auto" or ":rNUMBER" after the key, in any order */
static bool parse_extra(const char *field, unsigned size, record_t *record)
{
    if (size == 4 && field[0] == 'a' && field[1] == 'u' && field[2] == 't' && field[3] == 'o')
    {
        record->automatic = true;
        return true;
    }
    if (size < 2 || size > 9 || field[0] != 'r')
        return false;
    uint32_t rounds = 0;
    for (unsigned i = 1; i < size; ++i)
    {
        if (field[i] < '0' || field[i] > '9')
            return false;
        rounds = rounds * 10 + (uint32_t)(field[i] - '0');
    }
    if (rounds < ACCOUNT_ROUNDS_LOWEST || rounds > ACCOUNT_ROUNDS_HIGHEST)
        return false;
    record->rounds = rounds;
    return true;
}

/* One line: name:id:admin|user:salt:key, then :auto and :rNUMBER if they apply */
static bool parse_line(const char *line, unsigned length, record_t *record)
{
    const char *fields[7];
    unsigned sizes[7];
    unsigned count = 0;
    unsigned start = 0;
    for (unsigned i = 0; i <= length; ++i)
        if (i == length || line[i] == ':')
        {
            if (count == 7)
                return false;
            fields[count] = line + start;
            sizes[count++] = i - start;
            start = i + 1;
        }
    if (count < 5 || !sizes[0] || sizes[0] >= ACCOUNT_NAME_CAPACITY)
        return false;
    record->automatic = false;
    record->rounds = ACCOUNT_LEGACY_ROUNDS;
    for (unsigned extra = 5; extra < count; ++extra)
        if (!parse_extra(fields[extra], sizes[extra], record))
            return false;
    char name[ACCOUNT_NAME_CAPACITY];
    for (unsigned i = 0; i < sizes[0]; ++i)
        name[i] = fields[0][i];
    name[sizes[0]] = '\0';
    if (!clean_name(name, record->name))
        return false;
    uint32_t id = 0;
    for (unsigned i = 0; i < sizes[1]; ++i)
    {
        if (fields[1][i] < '0' || fields[1][i] > '9' || id > 6553)
            return false;
        id = id * 10 + (uint32_t)(fields[1][i] - '0');
    }
    if (id < FIRST_ID || id > 65000)
        return false;
    record->id = (uint16_t)id;
    record->admin = sizes[2] == 5 && fields[2][0] == 'a';
    return read_hex(fields[3], sizes[3], record->salt, SALT_SIZE) &&
           read_hex(fields[4], sizes[4], record->key, KEY_SIZE);
}

static void load(void)
{
    record_count = 0;
    uint32_t size = 0;
    if (fat32_read_file(ACCOUNTS_FILE, file_data, FILE_CAPACITY, &size) != FAT32_OK)
        return;
    unsigned position = 0;
    while (position < size && record_count < ACCOUNT_LIMIT)
    {
        unsigned start = position;
        while (position < size && file_data[position] != '\n' && file_data[position] != '\r')
            ++position;
        if (position > start && parse_line((const char *)file_data + start, position - start, &records[record_count]))
            ++record_count;
        while (position < size && (file_data[position] == '\n' || file_data[position] == '\r'))
            ++position;
    }
    wipe(file_data, sizeof(file_data));
}

static char *append_number(char *out, uint32_t value)
{
    char digits[10];
    unsigned count = 0;
    do
        digits[count++] = (char)('0' + value % 10);
    while (value /= 10);
    while (count)
        *out++ = digits[--count];
    return out;
}

static char *append_text(char *out, const char *text)
{
    while (*text)
        *out++ = *text++;
    return out;
}

static bool save(void)
{
    char *out = (char *)file_data;
    for (unsigned i = 0; i < record_count; ++i)
    {
        const record_t *r = &records[i];
        out = append_text(out, r->name);
        *out++ = ':';
        out = append_number(out, r->id);
        out = append_text(out, r->admin ? ":admin:" : ":user:");
        out = write_hex(out, r->salt, SALT_SIZE);
        *out++ = ':';
        out = write_hex(out, r->key, KEY_SIZE);
        if (r->automatic)
            out = append_text(out, ":auto");
        out = append_text(out, ":r");
        out = append_number(out, r->rounds);
        *out++ = '\n';
    }
    uint32_t size = (uint32_t)(out - (char *)file_data);
    fat32_result_t result = fat32_write_file(ACCOUNTS_FILE, file_data, size);
    if (result != FAT32_OK)
    {
        (void)fat32_create_file(ACCOUNTS_FILE);
        result = fat32_write_file(ACCOUNTS_FILE, file_data, size);
    }
    wipe(file_data, sizeof(file_data));
    return result == FAT32_OK;
}

#define PAUSE_ROUNDS 1024u /* rounds between pauses for other processes */

/* PBKDF2 (RFC 8018) with HMAC-SHA-256, one block. Hundreds of thousands of rounds take a
   while without KVM, so it lets other processes run every PAUSE_ROUNDS rounds: the desktop
   keeps drawing while a login is checked. */
static void derive(const char *password, const uint8_t salt[SALT_SIZE], uint32_t rounds, uint8_t key[KEY_SIZE])
{
    hmac_t keyed;
    hmac_t mac;
    uint8_t u[KEY_SIZE];
    static const uint8_t block[4] = {0, 0, 0, 1};
    hmac_start(&keyed, HASH_SHA256, (const uint8_t *)password, length_of(password));
    mac = keyed;
    hmac_add(&mac, salt, SALT_SIZE);
    hmac_add(&mac, block, sizeof(block));
    hmac_finish(&mac, u);
    for (unsigned i = 0; i < KEY_SIZE; ++i)
        key[i] = u[i];
    for (uint32_t round = 1; round < rounds; ++round)
    {
        mac = keyed;
        hmac_add(&mac, u, KEY_SIZE);
        hmac_finish(&mac, u);
        for (unsigned i = 0; i < KEY_SIZE; ++i)
            key[i] ^= u[i];
        if (round % PAUSE_ROUNDS == 0)
            scheduler_pause();
    }
    wipe(&keyed, sizeof(keyed));
    wipe(&mac, sizeof(mac));
    wipe(u, sizeof(u));
}

/* Compares in constant time. record is a copy: derive lets other processes change the file. */
static bool password_matches(const record_t *record, const char *password)
{
    uint8_t key[KEY_SIZE];
    derive(password, record->salt, record->rounds, key);
    uint8_t difference = 0;
    for (unsigned i = 0; i < KEY_SIZE; ++i)
        difference |= (uint8_t)(key[i] ^ record->key[i]);
    wipe(key, sizeof(key));
    return difference == 0;
}

/* A new salt and key with today's rounds */
static void set_password(record_t *record, const char *password)
{
    random_fill(record->salt, SALT_SIZE);
    record->rounds = ACCOUNT_ROUNDS;
    derive(password, record->salt, record->rounds, record->key);
}

/* Same salt, key and rounds: the record has not changed since it was copied */
static bool same_secret(const record_t *a, const record_t *b)
{
    uint8_t difference = (uint8_t)(a->rounds != b->rounds);
    for (unsigned i = 0; i < SALT_SIZE; ++i)
        difference |= (uint8_t)(a->salt[i] ^ b->salt[i]);
    for (unsigned i = 0; i < KEY_SIZE; ++i)
        difference |= (uint8_t)(a->key[i] ^ b->key[i]);
    return difference == 0;
}

/* Wrong passwords: every further one for the same name waits twice as long (1, 2, 4 ... 30
   seconds), whether the account exists or not; a right one starts again at 1 second. */
#define FAILURE_SLOTS 16u
#define FAILURE_DELAY_MS 1000u
#define FAILURE_DELAY_LIMIT_MS 30000u

static struct
{
    char name[ACCOUNT_NAME_CAPACITY];
    uint8_t count;
    uint32_t used;
} failures[FAILURE_SLOTS];
static uint32_t failure_clock;

static unsigned failure_slot(const char *name)
{
    char clean[ACCOUNT_NAME_CAPACITY];
    if (!clean_name(name, clean))
        clean[0] = '\0';
    unsigned oldest = 0;
    for (unsigned i = 0; i < FAILURE_SLOTS; ++i)
    {
        if (failures[i].count && same(failures[i].name, clean))
            return i;
        if (failures[i].used < failures[oldest].used)
            oldest = i;
    }
    for (unsigned i = 0; i < ACCOUNT_NAME_CAPACITY; ++i)
        failures[oldest].name[i] = clean[i];
    failures[oldest].count = 0;
    return oldest;
}

static void wrong_password(const char *name)
{
    unsigned slot = failure_slot(name ? name : "");
    if (failures[slot].count < 255)
        ++failures[slot].count;
    failures[slot].used = ++failure_clock;
    uint32_t delay = FAILURE_DELAY_MS;
    for (unsigned i = 1; i < failures[slot].count && delay < FAILURE_DELAY_LIMIT_MS; ++i)
        delay *= 2;
    scheduler_sleep(delay < FAILURE_DELAY_LIMIT_MS ? delay : FAILURE_DELAY_LIMIT_MS);
}

static void right_password(const char *name)
{
    unsigned slot = failure_slot(name);
    failures[slot].count = 0;
}

static record_t *find(const char *name)
{
    char clean[ACCOUNT_NAME_CAPACITY];
    if (!clean_name(name, clean))
        return 0;
    for (unsigned i = 0; i < record_count; ++i)
        if (same(records[i].name, clean))
            return &records[i];
    return 0;
}

static record_t *find_id(uint16_t id)
{
    for (unsigned i = 0; i < record_count; ++i)
        if (records[i].id == id)
            return &records[i];
    return 0;
}

static void home_of(const char *name, char home[ACCOUNT_HOME_CAPACITY])
{
    char *out = append_text(home, "/HOME/");
    while (*name)
        *out++ = upper(*name++);
    *out = '\0';
}

static void describe(const record_t *record, account_info_t *info)
{
    *info = (account_info_t){.id = record->id, .admin = record->admin, .automatic = record->automatic};
    for (unsigned i = 0; i < ACCOUNT_NAME_CAPACITY; ++i)
        info->name[i] = record->name[i];
    home_of(record->name, info->home);
}

bool accounts_exist(void)
{
    load();
    return record_count > 0;
}

bool account_admin(const process_t *process)
{
    return !process || process->account == 0 || process->account_admin;
}

static bool may_manage(const process_t *caller, bool ring0)
{
    return ring0 || (caller && account_admin(caller) && caller->authorization == TICKET_ACCOUNTS);
}

static void make_home(const char *home)
{
    (void)fat32_make_directory("/HOME");
    (void)fat32_make_directory(home);
}

static void apply(process_t *process, const record_t *record)
{
    char home[ACCOUNT_HOME_CAPACITY];
    home_of(record->name, home);
    make_home(home);
    process->account = record->id;
    process->account_admin = record->admin;
    (void)environment_set(&process->environment, "USER", record->name);
    (void)environment_set(&process->environment, "HOME", home);
    unsigned i = 0;
    for (; home[i] && i + 1 < sizeof(process->cwd); ++i)
        process->cwd[i] = home[i];
    process->cwd[i] = '\0';
}

/* Checks a password; the record of name in records (read again) when it is right. Unknown
   names take as long as known ones. A key from an older system with fewer rounds is stored
   again with ACCOUNT_ROUNDS and a new salt, unless the account changed meanwhile. */
static const record_t *verify(const char *name, const char *password)
{
    load();
    const record_t *found = name && name[0] ? find(name) : 0;
    record_t copy = found ? *found : (record_t){.rounds = ACCOUNT_ROUNDS};
    bool right = password_matches(&copy, password) && found;
    if (!right)
    {
        wipe(&copy, sizeof(copy));
        wrong_password(name);
        return 0;
    }
    right_password(name);
    if (copy.rounds != ACCOUNT_ROUNDS)
    {
        record_t fresh = copy;
        set_password(&fresh, password);
        load();
        record_t *now = find(name);
        if (now && same_secret(now, &copy))
        {
            for (unsigned i = 0; i < SALT_SIZE; ++i)
                now->salt[i] = fresh.salt[i];
            for (unsigned i = 0; i < KEY_SIZE; ++i)
                now->key[i] = fresh.key[i];
            now->rounds = fresh.rounds;
            (void)save();
        }
        wipe(&fresh, sizeof(fresh));
    }
    wipe(&copy, sizeof(copy));
    load();
    return find(name);
}

void accounts_login(process_t *process)
{
    char name[32];
    char password[ACCOUNT_PASSWORD_CAPACITY];
    for (;;)
    {
        load();
        if (!record_count)
            return; /* the file went away: no accounts */
        kernel_read_line("login: ", name, sizeof(name));
        kernel_read_secret("password: ", password, sizeof(password));
        const record_t *record = verify(name, password);
        wipe(password, sizeof(password));
        if (record)
        {
            apply(process, record);
            console_print("Welcome, ");
            console_print(record->name);
            console_print(record->admin ? " (administrator).\n" : ".\n");
            return;
        }
        console_print("Wrong name or password.\n");
    }
}

/* Only /GUI/Desktop.bin of a session, before its login: it can only lose rights this way, and
   the programs it starts afterwards (taskbar, wallpaper, every program) are the user's. */
/* Only the desktop's session leader, before its login */
static bool desktop_leader(const process_t *caller)
{
    return caller && !caller->account && (caller->flags & PROCESS_GUI_CORE) &&
           level_gui_program(caller->path) == LEVEL_GUI_DESKTOP;
}

/* Only the first desktop after the start logs in by itself: after a log out the login
   screen asks, so that leaving the computer logged out means it. */
static bool automatic_used;

int32_t account_login_auto(process_t *caller)
{
    if (!desktop_leader(caller))
        return ACCOUNT_DENIED;
    if (automatic_used)
        return ACCOUNT_NOT_FOUND;
    automatic_used = true;
    load();
    for (unsigned i = 0; i < record_count; ++i)
        if (records[i].automatic)
        {
            apply(caller, &records[i]);
            return ACCOUNT_OK;
        }
    return ACCOUNT_NOT_FOUND;
}

int32_t account_set_auto(const process_t *caller, bool ring0, const char *name)
{
    if (!ring0 && !(caller && account_admin(caller) &&
                    (caller->authorization == TICKET_ACCOUNTS || caller->authorization == TICKET_SETUP)))
        return ACCOUNT_DENIED;
    load();
    record_t *record = name ? find(name) : 0;
    if (name && !record)
        return ACCOUNT_NOT_FOUND;
    for (unsigned i = 0; i < record_count; ++i)
        records[i].automatic = &records[i] == record;
    return save() ? ACCOUNT_OK : ACCOUNT_DISK;
}

int32_t account_login_as(process_t *caller, const char *name, const char *password)
{
    if (!desktop_leader(caller))
        return ACCOUNT_DENIED;
    const record_t *record = verify(name, password);
    if (!record)
        return ACCOUNT_WRONG_PASSWORD;
    apply(caller, record);
    return ACCOUNT_OK;
}

/* The account of the desktop that leader leads, for the lock screen of /GUI/Core */
static const record_t *session_record(const process_t *caller, uint32_t leader)
{
    if (!caller || !(caller->flags & PROCESS_GUI_CORE))
        return 0;
    const process_t *desktop = process_find(leader);
    if (!desktop || !desktop->account || !(desktop->flags & PROCESS_GUI_CORE) ||
        level_gui_program(desktop->path) != LEVEL_GUI_DESKTOP)
        return 0;
    load();
    return find_id(desktop->account);
}

int32_t account_session(const process_t *caller, uint32_t leader, account_info_t *info)
{
    const record_t *record = session_record(caller, leader);
    if (!record)
        return 0;
    describe(record, info);
    return 1;
}

int32_t account_unlock(const process_t *caller, uint32_t leader, const char *password)
{
    const record_t *record = session_record(caller, leader);
    if (!record)
        return caller && (caller->flags & PROCESS_GUI_CORE) ? ACCOUNT_NOT_FOUND : ACCOUNT_DENIED;
    char name[ACCOUNT_NAME_CAPACITY];
    for (unsigned i = 0; i < ACCOUNT_NAME_CAPACITY; ++i)
        name[i] = record->name[i];
    return verify(name, password) ? ACCOUNT_OK : ACCOUNT_WRONG_PASSWORD;
}

bool account_self(const process_t *process, account_info_t *info)
{
    bool exist = accounts_exist();
    const record_t *record = process && process->account ? find_id(process->account) : 0;
    if (record)
    {
        describe(record, info);
        info->admin = process->account_admin;
    }
    else
    {
        *info = (account_info_t){.id = process ? process->account : 0, .admin = 1, .name = "system", .home = "/"};
        if (process && process->account)
        {
            /* removed while it runs: no rights beyond its own */
            info->admin = process->account_admin;
            info->name[0] = '?';
            info->name[1] = '\0';
        }
    }
    return exist;
}

bool account_list(uint32_t index, account_info_t *info)
{
    load();
    if (index >= record_count)
        return false;
    describe(&records[index], info);
    return true;
}

static unsigned admin_count(void)
{
    unsigned count = 0;
    for (unsigned i = 0; i < record_count; ++i)
        count += records[i].admin;
    return count;
}

int32_t account_add(const process_t *caller, bool ring0, const char *name, const char *password, bool admin)
{
    if (!may_manage(caller, ring0))
        return ACCOUNT_DENIED;
    load();
    record_t added = {0};
    if (!clean_name(name, added.name) || same(added.name, "system"))
        return ACCOUNT_BAD_NAME;
    if (!good_password(password))
        return ACCOUNT_BAD_PASSWORD;
    if (find(added.name))
        return ACCOUNT_EXISTS;
    if (record_count >= ACCOUNT_LIMIT)
        return ACCOUNT_FULL;
    set_password(&added, password);
    load(); /* derive let other processes run */
    if (find(added.name) || record_count >= ACCOUNT_LIMIT)
    {
        wipe(&added, sizeof(added));
        return find(added.name) ? ACCOUNT_EXISTS : ACCOUNT_FULL;
    }
    uint16_t id = FIRST_ID;
    while (find_id(id))
        ++id;
    added.id = id;
    added.admin = admin || !record_count; /* the first account administers */
    records[record_count++] = added;
    wipe(&added, sizeof(added));
    if (!save())
        return ACCOUNT_DISK;
    char home[ACCOUNT_HOME_CAPACITY];
    home_of(records[record_count - 1].name, home);
    make_home(home);
    return ACCOUNT_OK;
}

int32_t account_remove(const process_t *caller, bool ring0, const char *name)
{
    if (!may_manage(caller, ring0))
        return ACCOUNT_DENIED;
    load();
    record_t *record = find(name);
    if (!record)
        return ACCOUNT_NOT_FOUND;
    if (caller && caller->account == record->id)
        return ACCOUNT_SELF_REMOVE;
    if (record->admin && admin_count() == 1 && record_count > 1)
        return ACCOUNT_LAST_ADMIN;
    unsigned index = (unsigned)(record - records);
    for (unsigned i = index; i + 1 < record_count; ++i)
        records[i] = records[i + 1];
    --record_count;
    if (!record_count)
    {
        /* no accounts any more: the file goes, and with it the logins */
        return fat32_remove(ACCOUNTS_FILE, false) == FAT32_OK ? ACCOUNT_OK : ACCOUNT_DISK;
    }
    return save() ? ACCOUNT_OK : ACCOUNT_DISK;
}

int32_t account_password(const process_t *caller, bool ring0, const char *name, const char *old,
                         const char *password)
{
    load();
    const record_t *record = name ? find(name) : (caller ? find_id(caller->account) : 0);
    if (!record)
        return name ? ACCOUNT_NOT_FOUND : ACCOUNT_DENIED;
    char own_name[ACCOUNT_NAME_CAPACITY];
    for (unsigned i = 0; i < ACCOUNT_NAME_CAPACITY; ++i)
        own_name[i] = record->name[i];
    bool own = caller && caller->account == record->id;
    if (own && old)
    {
        if (!verify(own_name, old))
            return ACCOUNT_WRONG_PASSWORD;
    }
    else if (!may_manage(caller, ring0))
        return own ? ACCOUNT_WRONG_PASSWORD : ACCOUNT_DENIED;
    if (!good_password(password))
        return ACCOUNT_BAD_PASSWORD;
    record_t fresh = {0};
    set_password(&fresh, password);
    load();
    record_t *now = find(own_name);
    if (!now)
    {
        wipe(&fresh, sizeof(fresh));
        return ACCOUNT_NOT_FOUND;
    }
    for (unsigned i = 0; i < SALT_SIZE; ++i)
        now->salt[i] = fresh.salt[i];
    for (unsigned i = 0; i < KEY_SIZE; ++i)
        now->key[i] = fresh.key[i];
    now->rounds = fresh.rounds;
    wipe(&fresh, sizeof(fresh));
    return save() ? ACCOUNT_OK : ACCOUNT_DISK;
}

int32_t account_set_admin(const process_t *caller, bool ring0, const char *name, bool admin)
{
    if (!may_manage(caller, ring0))
        return ACCOUNT_DENIED;
    load();
    record_t *record = find(name);
    if (!record)
        return ACCOUNT_NOT_FOUND;
    if (record->admin && !admin && admin_count() == 1)
        return ACCOUNT_LAST_ADMIN;
    record->admin = admin;
    return save() ? ACCOUNT_OK : ACCOUNT_DISK;
}

int32_t account_logout(process_t *caller)
{
    if (!caller || !(caller->flags & PROCESS_SHELL) || !accounts_exist())
        return ACCOUNT_DENIED;
    for (process_t *process = process_first(); process; process = process->next)
        if (process != caller && process->parent == caller && process->state != PROCESS_STATE_EXITED)
            process_stop(process);
    caller->account = 0;
    caller->account_admin = false;
    (void)environment_unset(&caller->environment, "USER");
    (void)environment_unset(&caller->environment, "HOME");
    caller->cwd[0] = '/';
    caller->cwd[1] = '\0';
    console_print("Logged out.\n");
    accounts_login(caller);
    return ACCOUNT_OK;
}

/* Paths */

static bool absolute(const process_t *process, const char *path, char canonical[LEVEL_PATH_CAPACITY])
{
    if (path && path[0] == '/')
        return level_canonical_path(path, canonical);
    char joined[LEVEL_PATH_CAPACITY + 8];
    const char *folder = process ? process->cwd : "/";
    unsigned used = 0;
    while (folder[used] && used < LEVEL_PATH_CAPACITY)
        joined[used] = folder[used], ++used;
    joined[used++] = '/';
    for (unsigned i = 0; path && path[i]; ++i)
    {
        if (used >= sizeof(joined) - 1)
            return false;
        joined[used++] = path[i];
    }
    joined[used] = '\0';
    return level_canonical_path(joined, canonical);
}

/* Starts with the folder: the folder itself or something inside it */
static bool under(const char *path, const char *folder)
{
    unsigned i = 0;
    while (folder[i] && path[i] == folder[i])
        ++i;
    return !folder[i] && (!path[i] || path[i] == '/');
}

/* Inside /HOME and not in the process's own home folder */
static bool other_home(const process_t *process, const char *canonical)
{
    if (!under(canonical, "/HOME") || !canonical[5])
        return false;
    const record_t *record = find_id(process->account);
    if (!record)
        return true;
    char home[ACCOUNT_HOME_CAPACITY];
    home_of(record->name, home);
    return !under(canonical, home);
}

bool account_may_read(const process_t *process, const char *path)
{
    char canonical[LEVEL_PATH_CAPACITY];
    if (!absolute(process, path, canonical))
        return true; /* the file system rejects it too */
    if (same(canonical, ACCOUNTS_FILE))
        return false;
    if (account_admin(process))
        return true;
    load();
    return !other_home(process, canonical);
}

bool account_may_write(const process_t *process, const char *path)
{
    char canonical[LEVEL_PATH_CAPACITY];
    if (!absolute(process, path, canonical))
        return true;
    if (same(canonical, ACCOUNTS_FILE))
        return false;
    if (account_admin(process))
        return true;
    static const char *const system[] = {"/BIN", "/BOOT", "/DRIVERS", "/GUI/APPS", "/GUI/CORE",
                                         "/SHELL.BIN", "/BOOT.CFG", "/ATSTART.TXT", "/GUI/DESKTOP.BIN",
                                         "/STORE", "/SYSTEM"};
    for (unsigned i = 0; i < sizeof(system) / sizeof(system[0]); ++i)
        if (under(canonical, system[i]))
            return false;
    if (same(canonical, "/HOME") || same(canonical, "/"))
        return false;
    load();
    return !other_home(process, canonical);
}
