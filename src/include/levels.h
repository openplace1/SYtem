#ifndef SYTEM_LEVELS_H
#define SYTEM_LEVELS_H
#include <stdbool.h>

bool level_is_kernel(const char *path);
bool level_set(const char *path, bool kernel);
bool level_path_protected(const char *path);
/* An absolute path in upper case without ., .. and repeated slashes. */
/* Paths are compared in upper case, without "." and "..", up to this many bytes */
#define LEVEL_PATH_CAPACITY 1024u
bool level_canonical_path(const char *path, char output[LEVEL_PATH_CAPACITY]);

/* /GUI/Desktop.bin starts the desktop session; programs in /GUI/Core are its system parts.
   Ring 3 programs cannot change either. */
enum
{
    LEVEL_GUI_NONE,
    LEVEL_GUI_DESKTOP,
    LEVEL_GUI_CORE,
    LEVEL_GUI_COMPOSITOR /* /GUI/Core/Compositor.bin, also a /GUI/Core program */
};
int level_gui_program(const char *path);
/* /GUI/Apps/Setup.bin, which Ring 3 programs cannot change either. It may save the network
   settings, as it takes input only from the compositor. */
bool level_setup_program(const char *path);
/* Disks and the installer: they get the disks ticket whoever starts them */
bool level_disk_program(const char *path);
bool level_driver_manager(const char *path);
/* /GUI/Apps/Accounts.bin: the accounts ticket for administrators */
bool level_accounts_program(const char *path);
/* /GUI/Apps/Store.bin, SYStore: it gets the store ticket whoever starts it, so users without
   administrator rights install programs, but only through it and only from /Store. */
bool level_store_program(const char *path);
/* What the store ticket allows: copying /Store/ID/NAME.BIN to /GUI/Apps/NAME.BIN, and removing
   /GUI/Apps/NAME.BIN when a folder of /Store has NAME.BIN. The caller checks the rest. */
bool level_store_install(const char *source, const char *target);
bool level_store_remove(const char *target);
/* /GUI/Apps/STORE.CFG, SYStore's record of the programs it installed (lines ID=NAME.BIN
   VERSION): the store ticket may write it, and may overwrite (update) a program it names. */
bool level_store_record_file(const char *path);
bool level_store_recorded(const char *target);
/* A program /GUI/Apps/NAME.BIN of SYStore (a folder of /Store has NAME.BIN) whose APP.CFG
   does not name network in Permissions=: it gets no network */
bool level_store_no_network(const char *path);
/* /Store/Net and what is in it: apps SYStore downloaded from the repositories of
   /Store/REPOS.CFG; only the store's ticket (and administrators) change it */
bool level_store_download(const char *path);
/* A program /Store/Net/ID/NAME.BIN */
bool level_store_from_net(const char *source);
/* Its SHA-256 is the one Sha256= of /Store/Net/ID/APP.CFG gives (from the repository's index) */
bool level_store_verified(const char *source);

#endif
