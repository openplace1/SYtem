#ifndef SYTEM_WPA_H
#define SYTEM_WPA_H
#include <stdbool.h>
#include <stdint.h>

/* The parts of Wi-Fi that do not depend on the card (docs/WIFI.TXT): WPA2-Personal keys, the
   4-way and group key handshakes (the supplicant), CCMP, and 802.11 frames: scans, joining
   and data frames to and from Ethernet. Nothing here touches hardware or allocates memory;
   tools/tests/test_wpa.c runs it on the host. Every parser takes frames from the air, which anyone
   nearby can send: lengths are checked before each read. */

#define WPA_PMK_SIZE 32u
#define WPA_NONCE_SIZE 32u
#define WPA_KEY_SIZE 16u
#define WPA_SSID_LIMIT 32u
#define WPA_EAPOL_LIMIT 512u
#define CCMP_HEADER_SIZE 8u
#define CCMP_MIC_SIZE 8u

/* PMK = PBKDF2-HMAC-SHA1(passphrase, SSID, 4096, 32); false for a passphrase that is not 8 to
   63 printable ASCII characters */
bool wpa_pmk(const char *passphrase, const uint8_t *ssid, uint32_t ssid_size, uint8_t pmk[WPA_PMK_SIZE]);
/* PRF of 802.11 (12.7.1.2): HMAC-SHA1(key, label 0 data counter) blocks */
void wpa_prf(const uint8_t *key, uint32_t key_size, const char *label, const uint8_t *data, uint32_t data_size,
             uint8_t *output, uint32_t size);
/* AES key unwrap (RFC 3394) of size bytes (a multiple of 8, at least 24) into size - 8 bytes;
   false when the check value does not match */
bool wpa_unwrap(const uint8_t kek[WPA_KEY_SIZE], const uint8_t *input, uint32_t size, uint8_t *output);

/* CCMP (AES-CCM, 8-byte MIC). frame holds an 802.11 header of header_size bytes and then the
   body; the output is the header (Protected bit set), the CCMP header, the encrypted body and
   the MIC: header_size + CCMP_HEADER_SIZE + body + CCMP_MIC_SIZE bytes. */
void ccmp_encrypt(const uint8_t tk[WPA_KEY_SIZE], uint64_t pn, uint8_t key_id, const uint8_t *frame,
                  uint32_t header_size, uint32_t body_size, uint8_t *output);
/* The other way: size bytes of a protected frame; the plain frame (header, body) into output
   and its packet number into pn. false when it is too short or the MIC is wrong. */
bool ccmp_decrypt(const uint8_t tk[WPA_KEY_SIZE], const uint8_t *frame, uint32_t header_size, uint32_t size,
                  uint8_t *output, uint32_t *output_size, uint64_t *pn);

/* The supplicant of one network */
typedef struct
{
    uint8_t pmk[WPA_PMK_SIZE];
    uint8_t own[6], ap[6];
    uint8_t snonce[WPA_NONCE_SIZE], anonce[WPA_NONCE_SIZE];
    uint8_t kck[WPA_KEY_SIZE], kek[WPA_KEY_SIZE], tk[WPA_KEY_SIZE];
    uint8_t gtk[32];
    uint8_t gtk_size, gtk_id;
    uint8_t rsn[24]; /* the RSN element sent in the association request and message 2 */
    uint8_t rsn_size;
    uint64_t replay;
    bool replay_seen, have_anonce, ptk_ready, installed, gtk_ready;
    uint64_t gtk_rsc;
} wpa_t;

enum
{
    WPA_NOTHING = 0,  /* the frame was dropped (bad MIC, replay, out of order): no answer */
    WPA_REPLY = 1,    /* send the reply */
    WPA_KEYS = 2,     /* send the reply, then use the pairwise and group keys */
    WPA_GROUP = 3     /* send the reply; a new group key */
};

/* pmk and snonce (from the system's random numbers) are the caller's */
void wpa_start(wpa_t *wpa, const uint8_t pmk[WPA_PMK_SIZE], const uint8_t own[6], const uint8_t ap[6],
               const uint8_t snonce[WPA_NONCE_SIZE]);
/* An EAPOL frame (from the EtherType 888E payload) from the access point; a reply of up to
   WPA_EAPOL_LIMIT bytes goes into reply */
int wpa_eapol(wpa_t *wpa, const uint8_t *frame, uint32_t size, uint8_t *reply, uint32_t *reply_size);
void wpa_forget(wpa_t *wpa);

/* 802.11 management and data frames */

enum
{
    WIFI_OPEN = 0,
    WIFI_WPA2 = 1,       /* RSN with PSK and CCMP for both ciphers */
    WIFI_UNSUPPORTED = 2 /* WEP, TKIP, enterprise, SAE only */
};

typedef struct
{
    uint8_t bssid[6];
    char ssid[WPA_SSID_LIMIT + 1];
    uint8_t ssid_size;
    uint8_t channel;
    uint8_t security;
    uint16_t interval; /* beacon interval in TU */
    uint16_t capability;
} wifi_network_t;

/* A beacon or probe response (the 802.11 frame without the radio header); false otherwise */
bool wifi_parse_beacon(const uint8_t *frame, uint32_t size, wifi_network_t *network);
/* Frames of the station own: their size, written into out (room for 256 bytes) */
uint32_t wifi_probe_request(const uint8_t own[6], const char *ssid, uint8_t *out);
uint32_t wifi_authentication(const uint8_t own[6], const uint8_t bssid[6], uint16_t sequence, uint8_t *out);
uint32_t wifi_association(const uint8_t own[6], const wifi_network_t *network, const uint8_t *rsn, uint32_t rsn_size,
                          uint8_t *out);
/* The status of an authentication or association response, or -1 when the frame is not
   one from bssid; *aid gets the association ID */
int wifi_response_status(const uint8_t *frame, uint32_t size, const uint8_t bssid[6], uint16_t *aid);
/* Deauthentication or disassociation from bssid */
bool wifi_is_disconnect(const uint8_t *frame, uint32_t size, const uint8_t bssid[6]);

/* An Ethernet frame to the access point as an 802.11 data frame (to the DS, LLC/SNAP): its
   header size into header_size, the whole size returned. out needs size + 24 bytes. */
uint32_t wifi_from_ethernet(const uint8_t bssid[6], uint16_t sequence, const uint8_t *ethernet, uint32_t size,
                            uint8_t *out, uint32_t *header_size);
/* An 802.11 data frame from the access point (plain, after CCMP) as an Ethernet frame; 0 when
   it is not one. out needs size bytes. */
uint32_t wifi_to_ethernet(const uint8_t bssid[6], const uint8_t *frame, uint32_t size, uint8_t *out);
/* The header size of an 802.11 data frame (24, 26 with QoS, 30/32 with four addresses), 0 if
   it is not a data frame or too short */
uint32_t wifi_data_header(const uint8_t *frame, uint32_t size);

#endif
