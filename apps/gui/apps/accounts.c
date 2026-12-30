#include "ui.h"
#include "accounts.h"

/* /GUI/Apps/Accounts.bin: user accounts (accounts.h). Lists them; administrators add and
   remove accounts, set passwords and roles (the kernel gives this file the accounts ticket
   only when an administrator starts it); everyone changes their own password. */

#define TOP 8
#define BOTTOM_ROW (-(UI_STATUS_HEIGHT + 8 + UI_ROW))

APP_INFO = {
    .magic = APP_INFO_MAGIC,
    .flags = APP_INFO_WINDOW | APP_INFO_MENU,
    .name = "Accounts",
    .keys = "bfsw",
    .colors = {0x57606Au, 0xF2CC8Fu, 0x3D5A80u, 0xFFFFFFu},
    .pixels =
        {
            "                                ", "                                ",
            "                                ", "                                ",
            "           bbbbbbbbbb           ", "          bffffffffffb          ",
            "         bffffffffffffb         ", "         bffffffffffffb         ",
            "         bffffffffffffb         ", "         bffffffffffffb         ",
            "         bffffffffffffb         ", "         bffffffffffffb         ",
            "          bffffffffffb          ", "           bffffffffb           ",
            "            bbbbbbbb            ", "                                ",
            "       bbbbbbbbbbbbbbbbbb       ", "     bbssssssssssssssssssbb     ",
            "    bssssssssssssssssssssssb    ", "   bssssssssssssssssssssssssb   ",
            "   bssssssssssssssssssssssssb   ", "   bssssssssssssssssssssssssb   ",
            "   bssssssssssssssssssssssssb   ", "   bbbbbbbbbbbbbbbbbbbbbbbbbb   ",
            "                                ", "                                ",
            "                                ", "                                ",
            "                                ", "                                ",
            "                                ", "                                ",
        },
};

static account_info_t self;
static bool have_accounts;
static account_info_t accounts[ACCOUNT_LIMIT];
static int account_count;

static ui_widget_t widgets[12];
static ui_widget_t *list, *add_button, *remove_button, *password_button, *role_button;
static char status_text[160];
static ui_widget_t *status;

static int32_t call(uint32_t op, const void *a, uint32_t b, const void *c)
{
    return app_api->account(op, (uint32_t)(uintptr_t)a, b, (uint32_t)(uintptr_t)c);
}

static void set_status(const char *text)
{
    text_copy(status_text, text, sizeof(status_text));
    ui_refresh(status);
}

static const account_info_t *chosen(void)
{
    return list->value >= 0 && list->value < account_count ? &accounts[list->value] : 0;
}

static void update_controls(void)
{
    const account_info_t *a = chosen();
    bool admin = self.admin;
    ui_enable(add_button, admin);
    ui_enable(remove_button, admin && a && a->id != self.id);
    ui_enable(password_button, a && (admin || a->id == self.id));
    ui_set_text(role_button, a && a->admin ? "Make user" : "Make admin");
    ui_enable(role_button, admin && a);
}

static void refresh(void)
{
    have_accounts = call(ACCOUNT_SELF, &self, 0, 0) == 1;
    account_count = 0;
    while (account_count < (int)ACCOUNT_LIMIT &&
           call(ACCOUNT_LIST, (const void *)(uintptr_t)account_count, (uint32_t)(uintptr_t)&accounts[account_count], 0) == 1)
        ++account_count;
    ui_set_items(list, 0, account_count);
    if (list->value >= account_count)
        list->value = account_count - 1;
    if (list->value < 0 && account_count)
        list->value = 0;
    update_controls();
    if (!have_accounts)
        set_status("No accounts yet: every program may do everything.");
}

static void draw_row(ui_widget_t *widget, int index, const rect_t *area, uint32_t color)
{
    (void)widget;
    const account_info_t *a = &accounts[index];
    int y = area->y + (area->h - FONT_HEIGHT) / 2;
    char text[96];
    char *out = text_append(text, a->name);
    if (a->id == self.id)
        out = text_append(out, " (you)");
    gfx_text_fit(area->x + 8, y, text, 22 * FONT_WIDTH, color);
    gfx_text(area->x + 8 + 24 * FONT_WIDTH, y, a->admin ? "Administrator" : "User", color);
    gfx_text_fit(area->x + 8 + 40 * FONT_WIDTH, y, a->home, area->w - 48 - 40 * FONT_WIDTH,
                 index == widget->value ? color : theme->muted);
}

static const char *row_text(ui_widget_t *widget, int index)
{
    (void)widget;
    return accounts[index].name;
}

static void row_chosen(ui_widget_t *widget)
{
    (void)widget;
    update_controls();
}

static void report(int32_t result, const char *done)
{
    static const char *const errors[] = {"",
                                         "Only an administrator may do this.",
                                         "That account already exists.",
                                         "There is no such account.",
                                         "A name has 1 to 8 letters a-z and digits, starting with a letter.",
                                         "Wrong password.",
                                         "One administrator must stay.",
                                         "There are too many accounts.",
                                         "The accounts file could not be written.",
                                         "A password has 1 to 63 characters.",
                                         "An account cannot remove itself."};
    unsigned index = result < 0 ? (unsigned)-result : 0;
    set_status(result == ACCOUNT_OK ? done
               : index < sizeof(errors) / sizeof(errors[0]) ? errors[index]
                                                             : "It did not work.");
    refresh();
}

static void wipe(char *text, unsigned size)
{
    volatile char *bytes = text;
    while (size--)
        *bytes++ = 0;
}

/* A new password, typed twice */
static bool new_password(const char *title, char password[ACCOUNT_PASSWORD_CAPACITY])
{
    static char again[ACCOUNT_PASSWORD_CAPACITY];
    password[0] = again[0] = '\0';
    bool ok = gui_prompt_secret(title, "New password:", password, ACCOUNT_PASSWORD_CAPACITY) &&
              gui_prompt_secret(title, "The same password again:", again, sizeof(again));
    if (ok && !text_same(password, again))
    {
        set_status("The passwords are not the same.");
        ok = false;
    }
    wipe(again, sizeof(again));
    return ok;
}

static void add_pressed(ui_widget_t *widget)
{
    (void)widget;
    char name[ACCOUNT_NAME_CAPACITY + 8] = "";
    if (!gui_prompt("New account", "Name (1 to 8 letters a-z and digits):", name, sizeof(name)) || !name[0])
        return;
    static char password[ACCOUNT_PASSWORD_CAPACITY];
    if (!new_password("New account", password))
        return;
    bool admin = !have_accounts || gui_confirm("New account", "Make it an administrator?");
    int32_t result = call(ACCOUNT_ADD, name, (uint32_t)(uintptr_t)password, (const void *)(uintptr_t)admin);
    wipe(password, sizeof(password));
    report(result, have_accounts ? "The account was added."
                                 : "The account was added. The next start asks for a login.");
}

static void remove_pressed(ui_widget_t *widget)
{
    (void)widget;
    const account_info_t *a = chosen();
    if (!a)
        return;
    char text[96];
    text_append(text_append(text_append(text, "Remove the account "), a->name), "? Its home folder stays.");
    if (gui_confirm("Remove account", text))
        report(call(ACCOUNT_REMOVE, a->name, 0, 0), "The account was removed.");
}

static void password_pressed(ui_widget_t *widget)
{
    (void)widget;
    const account_info_t *a = chosen();
    if (!a)
        return;
    static char old[ACCOUNT_PASSWORD_CAPACITY];
    static char password[ACCOUNT_PASSWORD_CAPACITY];
    bool own = a->id == self.id;
    old[0] = '\0';
    if (own && !gui_prompt_secret("Change password", "Old password:", old, sizeof(old)))
        return;
    if (new_password("Change password", password))
        report(call(ACCOUNT_PASSWORD, own ? 0 : a->name, own ? (uint32_t)(uintptr_t)old : 0, password),
               "The password was changed.");
    wipe(old, sizeof(old));
    wipe(password, sizeof(password));
}

static void role_pressed(ui_widget_t *widget)
{
    (void)widget;
    const account_info_t *a = chosen();
    if (a)
        report(call(ACCOUNT_SET_ADMIN, a->name, a->admin ? 0 : 1, 0), "The role was changed.");
}

static void key(uint8_t key, uint8_t mods)
{
    (void)mods;
    if (key == KEY_F5)
        refresh();
    else if (key == 27)
        gui_quit();
}

int app_entry(const app_api_t *api)
{
    if (!api || api->version < 14)
        return -1;
    app_bind(api);
    gui_spec_t spec = {.title = app_info.name,
                       .width = 600,
                       .height = 320,
                       .min_width = 520,
                       .min_height = 220,
                       .x = GUI_PLACE,
                       .y = GUI_PLACE};
    if (!gui_open(&spec))
        return 1;
    ui_begin(widgets, (int)(sizeof(widgets) / sizeof(widgets[0])));
    list = ui_list(8, TOP, -8, BOTTOM_ROW - 8, 0, 0, row_chosen);
    list->item = row_text;
    list->draw = draw_row;
    add_button = ui_button(8, BOTTOM_ROW, 100, "Add...", add_pressed);
    remove_button = ui_button(114, BOTTOM_ROW, 100, "Remove", remove_pressed);
    password_button = ui_button(220, BOTTOM_ROW, 120, "Password...", password_pressed);
    role_button = ui_button(346, BOTTOM_ROW, 120, "Make admin", role_pressed);
    status = ui_status(status_text);
    refresh();
    ui_focus(list);
    ui_run(&(gui_handlers_t){.key = key});
    return 0;
}
