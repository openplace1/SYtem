#ifndef SYTEM_LOG_API_H
#define SYTEM_LOG_API_H

/* app_api->log (version 18): the system log, which /SYSTEM/LOG.TXT keeps across starts.
   log(LOG_ADD, text, 0) adds a line "YYYY-MM-DD HH:MM:SS PROGRAM: text" (the kernel gives the
   time and the program's name; control characters become spaces, up to LOG_LINE_LIMIT
   characters) unless the same text is there since the start; log(LOG_READ, buffer, capacity)
   copies the newest lines that fit and returns how many bytes. */
enum
{
    LOG_ADD,
    LOG_READ
};

#define LOG_LINE_LIMIT 200u
#define LOG_CAPACITY 16384u

#endif
