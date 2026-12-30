#ifndef SYTEM_ACCOUNTS_H
#define SYTEM_ACCOUNTS_H
#include <stdbool.h>
#include <stdint.h>

/* User accounts (src/accounts.c). The kernel keeps them in /ACCOUNTS.CFG, which programs can
   neither read nor change: "name:id:admin|user:salt:key:rNUMBER" lines, where key is PBKDF2
   with HMAC-SHA-256 of the password (NUMBER rounds, 16 random bytes of salt), both in hex,
   and ":auto" at the end of the one account the desktop logs in without asking. Lines
   without ":r" come from older systems and mean ACCOUNT_LEGACY_ROUNDS; after the next right
   password the kernel stores such a key again with ACCOUNT_ROUNDS and a new salt.
   Without that file there are no accounts and the system works as before: every program
   has the system account 0, which may do everything.

   With accounts the boot shell asks for a name and a password (the kernel reads them)
   before it runs anything, also /ATSTART.TXT, and the programs started from it have that
   account; logout in the shell ends them and asks again. An administrator may do what the
   system account may. A user account cannot:
   - read or change the home folders of other accounts (/HOME/NAME);
   - change /BIN, /BOOT, /Drivers, /GUI/Apps, /GUI/Core, /SHELL.BIN, /BOOT.CFG or /ATSTART.TXT;
   - get the tickets of level, mount, driver, net and the disk tools, nor those of Setup,
     Drivers, Disks and Accounts (Setup still runs, without saving the network settings);
   - end the programs of other accounts. */

#define ACCOUNTS_FILE "/ACCOUNTS.CFG"
#define ACCOUNT_NAME_CAPACITY 9u      /* 1 to 8 of a-z, 0-9, starting with a letter */
#define ACCOUNT_PASSWORD_CAPACITY 64u /* at most 63 printable characters */
#define ACCOUNT_LIMIT 16u
/* PBKDF2 rounds of new keys; the derivation pauses for other processes now and then, so a
   login does not stop the desktop (accounts.c) */
#define ACCOUNT_ROUNDS 600000u
#define ACCOUNT_LEGACY_ROUNDS 4096u  /* keys of lines without ":r" */
#define ACCOUNT_ROUNDS_LOWEST 1000u  /* bounds of ":r" read from the file */
#define ACCOUNT_ROUNDS_HIGHEST 10000000u
#define ACCOUNT_HOME_CAPACITY 16u

typedef struct
{
    uint16_t id;   /* 0: the system account (no accounts), else 1000 and up */
    uint8_t admin; /* 1 for administrators and the system account */
    uint8_t automatic; /* the desktop logs in to it without asking (ACCOUNT_SET_AUTO) */
    char name[ACCOUNT_NAME_CAPACITY]; /* "system" for account 0 */
    char home[ACCOUNT_HOME_CAPACITY]; /* "/HOME/NAME", "/" for account 0 */
} account_info_t;

/* SYS_ACCOUNT operations (app_api->account(op, a, b, c)) */
enum
{
    ACCOUNT_SELF,        /* a: account_info_t * -> 1 when there are accounts, else 0 */
    ACCOUNT_LIST,        /* a: index, b: account_info_t * -> 1, 0 past the last */
    ACCOUNT_ADD,         /* a: name, b: password, c: 1 for an administrator */
    ACCOUNT_REMOVE,      /* a: name; the home folder stays */
    ACCOUNT_PASSWORD,    /* a: name (0: own), b: old password (0 for an administrator), c: new */
    ACCOUNT_LOGOUT,      /* only the boot shell: ends its programs and asks for a login */
    ACCOUNT_READ_SECRET, /* a: prompt, b: buffer, c: capacity: a line shown as stars */
    ACCOUNT_SET_ADMIN,   /* a: name, b: 1 or 0 */
    ACCOUNT_LOGIN,       /* a: name, b: password: the desktop's session leader, not logged in
                            yet, becomes that account (the login screen of the desktop) */
    ACCOUNT_SET_AUTO,    /* a: name, or 0 for none: the account the desktop logs in to without
                            asking; administrators with the accounts or the setup ticket */
    ACCOUNT_AUTOLOGIN,   /* the desktop's session leader, as ACCOUNT_LOGIN, becomes the automatic
                            account, once after the start; ACCOUNT_NOT_FOUND when there is none or it was used */
    ACCOUNT_SESSION,     /* /GUI/Core only; a: pid of a desktop's session leader, b: account_info_t *
                            -> 1 when that desktop is logged in to an account, else 0 */
    ACCOUNT_UNLOCK       /* /GUI/Core only (the lock screen); a: pid of a desktop's session leader,
                            b: password -> ACCOUNT_OK when it is the password of that desktop's
                            account; wrong ones wait longer each time, as logins do */
};

/* Results below zero */
enum
{
    ACCOUNT_OK = 0,
    ACCOUNT_DENIED = -1,         /* administrators only, with the ticket */
    ACCOUNT_EXISTS = -2,
    ACCOUNT_NOT_FOUND = -3,
    ACCOUNT_BAD_NAME = -4,
    ACCOUNT_WRONG_PASSWORD = -5,
    ACCOUNT_LAST_ADMIN = -6,     /* one administrator must stay */
    ACCOUNT_FULL = -7,
    ACCOUNT_DISK = -8,           /* the file could not be written */
    ACCOUNT_BAD_PASSWORD = -9,   /* empty or too long */
    ACCOUNT_SELF_REMOVE = -10
};

/* The kernel side; ring0 callers (and Ring 3 administrators with the accounts ticket, given
   to user typed at the system shell prompt and to /GUI/Apps/Accounts.bin) manage accounts. */
struct process;
bool accounts_exist(void);
bool account_admin(const struct process *process);
/* Asks for a login at the console until one is right; the process gets that account, USER
   and HOME, and starts in the home folder. */
void accounts_login(struct process *process);
bool account_self(const struct process *process, account_info_t *info);
int32_t account_login_as(struct process *caller, const char *name, const char *password);
bool account_list(uint32_t index, account_info_t *info);
int32_t account_add(const struct process *caller, bool ring0, const char *name, const char *password, bool admin);
int32_t account_remove(const struct process *caller, bool ring0, const char *name);
int32_t account_password(const struct process *caller, bool ring0, const char *name, const char *old,
                         const char *password);
int32_t account_set_admin(const struct process *caller, bool ring0, const char *name, bool admin);
int32_t account_set_auto(const struct process *caller, bool ring0, const char *name);
int32_t account_login_auto(struct process *caller);
int32_t account_session(const struct process *caller, uint32_t leader, account_info_t *info);
int32_t account_unlock(const struct process *caller, uint32_t leader, const char *password);
int32_t account_logout(struct process *caller);
/* Checks of paths for a process (true: allowed); relative paths start at its folder */
bool account_may_read(const struct process *process, const char *path);
bool account_may_write(const struct process *process, const char *path);
#endif
