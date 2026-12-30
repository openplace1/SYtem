#include "runtime.h"
#include "accounts.h"

/* user: the accounts (accounts.h).
     user                         lists them
     user add NAME [admin]        adds one; the first account is an administrator
     user remove NAME             removes one (its home folder stays)
     user password [NAME]         changes a password (own: asks the old one first)
     user admin NAME yes|no       makes an account an administrator or not
   Passwords are typed twice and shown as stars. Adding, removing and the passwords of others
   need an administrator who typed user at the system shell prompt. */

static void out(const char *text)
{
    app_api->print(text);
}

static void out_number(uint32_t value)
{
    char digits[12];
    unsigned n = 0;
    do
        digits[n++] = (char)('0' + value % 10);
    while (value /= 10);
    while (n)
        app_api->putc(digits[--n]);
}

static bool same(const char *a, const char *b)
{
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

static void wipe(char *text, unsigned size)
{
    volatile char *bytes = text;
    while (size--)
        *bytes++ = 0;
}

static int32_t call(uint32_t op, const void *a, uint32_t b, const void *c)
{
    return app_api->account(op, (uint32_t)(uintptr_t)a, b, (uint32_t)(uintptr_t)c);
}

static void ask(const char *prompt, char *line, unsigned capacity)
{
    (void)call(ACCOUNT_READ_SECRET, prompt, (uint32_t)(uintptr_t)line, (const void *)(uintptr_t)capacity);
}

/* Asks for a new password twice */
static bool new_password(char *password, unsigned capacity)
{
    static char again[ACCOUNT_PASSWORD_CAPACITY];
    ask("New password: ", password, capacity);
    ask("Again: ", again, sizeof(again));
    bool equal = same(password, again);
    wipe(again, sizeof(again));
    if (!password[0])
        out("user: the password is empty.\n");
    else if (!equal)
        out("user: the passwords are not the same.\n");
    return equal && password[0];
}

static int report(int32_t result, const char *done)
{
    static const char *const errors[] = {
        "",
        "only an administrator may do this (typing user at the system shell prompt)",
        "that account already exists",
        "there is no such account",
        "a name has 1 to 8 letters a-z and digits, starting with a letter",
        "wrong password",
        "one administrator must stay",
        "there are too many accounts",
        "the accounts file could not be written",
        "the password must have 1 to 63 characters",
        "an account cannot remove itself"};
    if (result == ACCOUNT_OK)
    {
        out(done);
        return 0;
    }
    out("user: ");
    unsigned index = (unsigned)-result;
    out(index < sizeof(errors) / sizeof(errors[0]) ? errors[index] : "failed");
    out(".\n");
    return 1;
}

static int list(void)
{
    account_info_t self;
    bool accounts = call(ACCOUNT_SELF, &self, 0, 0) == 1;
    if (!accounts)
    {
        out("There are no accounts: every program may do everything. Add the first, an\n"
            "administrator, with: user add NAME\n");
        return 0;
    }
    out("Name      ID    Role           Home\n");
    account_info_t info;
    for (uint32_t i = 0; call(ACCOUNT_LIST, (const void *)(uintptr_t)i, (uint32_t)(uintptr_t)&info, 0) == 1; ++i)
    {
        out(info.name);
        unsigned length = 0;
        while (info.name[length])
            ++length;
        for (; length < 10; ++length)
            app_api->putc(' ');
        out_number(info.id);
        out("  ");
        out(info.admin ? "administrator  " : "user           ");
        out(info.home);
        if (info.id == self.id)
            out("  (you)");
        out("\n");
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (app_api->version < 14)
    {
        out("user: this system has no accounts.\n");
        return 1;
    }
    if (argc < 2)
        return list();
    const char *what = argv[1];
    static char password[ACCOUNT_PASSWORD_CAPACITY];
    static char old[ACCOUNT_PASSWORD_CAPACITY];
    int code = 2;
    if (same(what, "add") && (argc == 3 || (argc == 4 && same(argv[3], "admin"))))
    {
        if (new_password(password, sizeof(password)))
            code = report(call(ACCOUNT_ADD, argv[2], (uint32_t)(uintptr_t)password, (const void *)(uintptr_t)(argc == 4)),
                          "The account was added.\n");
        else
            code = 1;
    }
    else if (same(what, "remove") && argc == 3)
        code = report(call(ACCOUNT_REMOVE, argv[2], 0, 0), "The account was removed; its home folder stays.\n");
    else if (same(what, "admin") && argc == 4 && (same(argv[3], "yes") || same(argv[3], "no")))
        code = report(call(ACCOUNT_SET_ADMIN, argv[2], same(argv[3], "yes"), 0), "Done.\n");
    else if (same(what, "password") && argc <= 3)
    {
        account_info_t self;
        bool accounts = call(ACCOUNT_SELF, &self, 0, 0) == 1;
        bool own = argc == 2 || same(argv[2], self.name);
        if (!accounts)
        {
            out("user: there are no accounts.\n");
            return 1;
        }
        if (own)
            ask("Old password: ", old, sizeof(old));
        if (new_password(password, sizeof(password)))
            code = report(call(ACCOUNT_PASSWORD, own ? 0 : argv[2], own ? (uint32_t)(uintptr_t)old : 0, password),
                          "The password was changed.\n");
        else
            code = 1;
    }
    else
        out("Usage: user | user add NAME [admin] | user remove NAME | user password [NAME] |\n"
            "       user admin NAME yes|no\n");
    wipe(password, sizeof(password));
    wipe(old, sizeof(old));
    return code;
}
