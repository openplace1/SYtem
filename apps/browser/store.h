#ifndef BROWSER_STORE_H
#define BROWSER_STORE_H

/* What the browser keeps for sites: cookies (RFC 6265) in /GUI/COOKIES.TXT, and the web storage
   of scripts, localStorage in /GUI/STORAGE and sessionStorage while the window is open. Times
   are seconds of the system clock since 1970. */

#include <stdbool.h>
#include <stdint.h>

#define COOKIES_FILE "/GUI/COOKIES.TXT"
#define STORAGE_FOLDER "/GUI/STORAGE"
#define SUFFIXES_FILE "/GUI/Web/SUFFIXES.TXT"
#define STORAGE_QUOTA (1024u * 1024u) /* bytes of keys and values of one origin */

void cookies_load(void);
/* Writes the cookies that outlive the window when they changed */
void cookies_save(void);
void cookies_clear(void);
uint32_t cookies_count(void);
/* A Set-Cookie value that host sent for path; http false for document.cookie, which may not set
   HttpOnly ones. secure: the address was https. */
void cookie_set(const char *host, const char *path, bool secure, const char *line, bool http,
                int64_t now);
/* The cookies for an address as "a=1; b=2"; http false leaves HttpOnly ones out. */
void cookie_header(const char *host, const char *path, bool secure, bool http, int64_t now,
                   char *out, uint32_t capacity);
/* Whether two hosts belong to one site: the same registrable domain, such as example.co.uk */
bool same_site(const char *a, const char *b);

/* The storage of an origin ("https://example.com:8443"); kind 0 session, 1 local. Each call may
   load it from its file. */
typedef struct storage_area storage_area_t;
storage_area_t *storage_area(const char *origin, int kind);
uint32_t storage_count(storage_area_t *area);
const char *storage_key(storage_area_t *area, uint32_t index);
const char *storage_get(storage_area_t *area, const char *key);
bool storage_set(storage_area_t *area, const char *key, const char *value); /* false: quota */
void storage_remove(storage_area_t *area, const char *key);
void storage_clear(storage_area_t *area);
/* Writes the local storage that changed */
void storage_save(void);
/* Forgets local storage of every site, files too */
void storage_forget_all(void);

#endif
