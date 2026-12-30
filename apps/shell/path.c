#include "shell_internal.h"

static char upper(char c)
{
    return c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

static size_t length(const char *text)
{
    size_t result = 0;
    while (text[result])
        ++result;
    return result;
}

bool path_resolve(const char *input, char output[SHELL_PATH_MAX])
{
    size_t used = 1;
    output[0] = '/';
    output[1] = '\0';
    if (!input)
        input = "";
    if (*input != '/')
    {
        used = length(shell_cwd);
        if (used >= SHELL_PATH_MAX)
            return false;
        for (size_t i = 0; i <= used; ++i)
            output[i] = shell_cwd[i];
    }
    while (*input)
    {
        while (*input == '/')
            ++input;
        if (!*input)
            break;
        char component[SHELL_PATH_MAX];
        size_t count = 0;
        while (*input && *input != '/')
        {
            if (count == sizeof(component) - 1)
                return false;
            component[count++] = *input++;
        }
        component[count] = '\0';
        if (count == 1 && component[0] == '.')
            continue;
        if (count == 2 && component[0] == '.' && component[1] == '.')
        {
            if (used > 1)
            {
                while (used > 1 && output[used - 1] != '/')
                    --used;
                if (used > 1)
                    --used;
                output[used] = '\0';
            }
            continue;
        }
        if (used + count + (used > 1 ? 1 : 0) >= SHELL_PATH_MAX)
            return false;
        if (used > 1)
            output[used++] = '/';
        for (size_t i = 0; i < count; ++i)
            output[used++] = component[i];
        output[used] = '\0';
    }
    return true;
}

bool path_join(const char *directory, const char *name, char output[SHELL_PATH_MAX])
{
    size_t used = length(directory);
    size_t count = length(name);
    if (!used || directory[0] != '/' || !count ||
        used + count + (used > 1 ? 1 : 0) >= SHELL_PATH_MAX)
        return false;
    for (size_t i = 0; i < used; ++i)
        output[i] = directory[i];
    if (used > 1)
        output[used++] = '/';
    for (size_t i = 0; i < count; ++i)
        output[used++] = name[i];
    output[used] = '\0';
    return true;
}

const char *path_basename(const char *path)
{
    const char *name = path;
    for (; *path; ++path)
        if (*path == '/')
            name = path + 1;
    return name;
}

bool path_split_pattern(const char *path, char directory[SHELL_PATH_MAX],
                        char pattern[SHELL_PATH_MAX])
{
    const char *name = path_basename(path);
    size_t prefix = (size_t)(name - path);
    size_t name_length = length(name);
    if (!name_length || name_length >= SHELL_PATH_MAX)
        return false;
    size_t directory_length = prefix > 1 ? prefix - 1 : 1;
    for (size_t i = 0; i < directory_length; ++i)
        directory[i] = path[i];
    directory[directory_length] = '\0';
    for (size_t i = 0; i <= name_length; ++i)
        pattern[i] = name[i];
    return true;
}

bool path_has_glob(const char *path)
{
    while (*path)
    {
        if (*path == '*' || *path == '?')
            return true;
        ++path;
    }
    return false;
}

bool path_glob_match(const char *pattern, const char *name)
{
    const char *star = 0;
    const char *retry = 0;
    while (*name)
    {
        if (*pattern == '?' || (*pattern && upper(*pattern) == upper(*name)))
        {
            ++pattern;
            ++name;
        }
        else if (*pattern == '*')
        {
            star = pattern++;
            retry = name;
        }
        else if (star)
        {
            pattern = star + 1;
            name = ++retry;
        }
        else
            return false;
    }
    while (*pattern == '*')
        ++pattern;
    return *pattern == '\0';
}
