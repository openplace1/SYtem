/* Host test of the Wi-Fi layer (apps/wifi/wpa.c) and SHA-1 / AES decryption (src/crypto): the
   PBKDF2 vectors of IEEE 802.11 annex J, the PRF vector, RFC 3394 key unwrap and CCMP against
   vectors made by an independent implementation (Python hashlib and cryptography), a whole
   4-way and group key handshake against an access point played by the test (with replays,
   bad MICs and the KRACK resend), and frames: beacons, joining, data to and from Ethernet. */
#include "crypto.h"
#include "wpa.h"
#include <stdio.h>
#include <string.h>

static int failures, checks;

static void check(int condition, const char *what)
{
    ++checks;
    if (!condition)
    {
        ++failures;
        printf("FAIL %s\n", what);
    }
}

static const uint8_t pmk_ieee[32] = {0xF4, 0x2C, 0x6F, 0xC5, 0x2D, 0xF0, 0xEB, 0xEF, 0x9E, 0xBB, 0x4B, 0x90, 0xB3, 0x8A, 0x5F, 0x90, 0x2E, 0x83, 0xFE, 0x1B, 0x13, 0x5A, 0x70, 0xE2, 0x3A, 0xED, 0x76, 0x2E, 0x97, 0x10, 0xA1, 0x2E};
static const uint8_t pmk_long[32] = {0x0D, 0xC0, 0xD6, 0xEB, 0x90, 0x55, 0x5E, 0xD6, 0x41, 0x97, 0x56, 0xB9, 0xA1, 0x5E, 0xC3, 0xE3, 0x20, 0x9B, 0x63, 0xDF, 0x70, 0x7D, 0xD5, 0x08, 0xD1, 0x45, 0x81, 0xF8, 0x98, 0x27, 0x21, 0xAF};
static const uint8_t prf_out[64] = {0xBC, 0xD4, 0xC6, 0x50, 0xB3, 0x0B, 0x96, 0x84, 0x95, 0x18, 0x29, 0xE0, 0xD7, 0x5F, 0x9D, 0x54, 0xB8, 0x62, 0x17, 0x5E, 0xD9, 0xF0, 0x06, 0x06, 0xE1, 0x7D, 0x8D, 0xA3, 0x54, 0x02, 0xFF, 0xEE, 0x75, 0xDF, 0x78, 0xC3, 0xD3, 0x1E, 0x0F, 0x88, 0x9F, 0x01, 0x21, 0x20, 0xC0, 0x86, 0x2B, 0xEB, 0x67, 0x75, 0x3E, 0x74, 0x39, 0xAE, 0x24, 0x2E, 0xDB, 0x83, 0x73, 0x69, 0x83, 0x56, 0xCF, 0x5A};
static const uint8_t wrap_kek[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};
static const uint8_t wrap_plain[24] = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07};
static const uint8_t wrap_out[32] = {0x88, 0x96, 0x71, 0x10, 0x65, 0x35, 0xA9, 0xF8, 0x6D, 0x9F, 0x9A, 0x26, 0x2F, 0x67, 0x45, 0x69, 0xEF, 0xA3, 0x8D, 0x75, 0x35, 0xAA, 0xC7, 0x75, 0x27, 0xCA, 0xB9, 0x28, 0x55, 0xBD, 0xDD, 0x6E};
static const uint8_t ccmp_tk[16] = {0xC9, 0x7C, 0x1F, 0x67, 0xCE, 0x37, 0x11, 0x85, 0x51, 0x4A, 0x8A, 0x19, 0xF2, 0xBD, 0xD5, 0x2F};
static const uint8_t ccmp_header[26] = {0x88, 0x41, 0x2C, 0x00, 0x0F, 0xD2, 0xE1, 0x28, 0xA5, 0x7C, 0x50, 0x30, 0xF1, 0x84, 0x44, 0x08, 0xAB, 0xAE, 0xA5, 0xB8, 0xFC, 0xBA, 0x80, 0x33, 0x03, 0x00};
static const uint8_t ccmp_body[20] = {0xF8, 0xBA, 0x1A, 0x55, 0xD0, 0x2F, 0x85, 0xAE, 0x96, 0x7B, 0xB6, 0x2F, 0xB6, 0xCD, 0xA8, 0xEB, 0x7E, 0x78, 0xA0, 0x50};
static const uint8_t ccmp_out[62] = {0x88, 0x41, 0x2C, 0x00, 0x0F, 0xD2, 0xE1, 0x28, 0xA5, 0x7C, 0x50, 0x30, 0xF1, 0x84, 0x44, 0x08, 0xAB, 0xAE, 0xA5, 0xB8, 0xFC, 0xBA, 0x80, 0x33, 0x03, 0x00, 0x0C, 0xE7, 0x00, 0x20, 0x76, 0x97, 0x03, 0xB5, 0x80, 0x55, 0x58, 0xA8, 0xD5, 0x72, 0x6A, 0x51, 0xA0, 0x56, 0x10, 0x20, 0x4E, 0x0A, 0x61, 0xA6, 0x6E, 0x7E, 0x38, 0x27, 0x95, 0xEE, 0xEC, 0xB3, 0xFE, 0xD9, 0xCF, 0x86};
static const uint8_t sha1_abc[20] = {0xA9, 0x99, 0x3E, 0x36, 0x47, 0x06, 0x81, 0x6A, 0xBA, 0x3E, 0x25, 0x71, 0x78, 0x50, 0xC2, 0x6C, 0x9C, 0xD0, 0xD8, 0x9D};
static const uint8_t sha1_long[20] = {0x29, 0x1E, 0x9A, 0x6C, 0x66, 0x99, 0x49, 0x49, 0xB5, 0x7B, 0xA5, 0xE6, 0x50, 0x36, 0x1E, 0x98, 0xFC, 0x36, 0xB1, 0xBA};

static void test_crypto(void)
{
    uint8_t digest[20];
    hash_data(HASH_SHA1, "abc", 3, digest);
    check(memcmp(digest, sha1_abc, 20) == 0, "SHA-1 of abc");
    static char many[1000];
    memset(many, 'a', sizeof(many));
    hash_data(HASH_SHA1, many, sizeof(many), digest);
    check(memcmp(digest, sha1_long, 20) == 0, "SHA-1 over many blocks");
    /* RFC 2202 test case 2 */
    static const uint8_t rfc2202[20] = {0xEF, 0xFC, 0xDF, 0x6A, 0xE5, 0xEB, 0x2F, 0xA2, 0xD2, 0x74,
                                        0x16, 0xD5, 0xF1, 0x84, 0xDF, 0x9C, 0x25, 0x9A, 0x7C, 0x79};
    hmac(HASH_SHA1, (const uint8_t *)"Jefe", 4, "what do ya want for nothing?", 28, digest);
    check(memcmp(digest, rfc2202, 20) == 0, "HMAC-SHA1 (RFC 2202)");
    aes_t aes;
    static const uint8_t key[16] = {0x2B, 0x7E, 0x15, 0x16, 0x28, 0xAE, 0xD2, 0xA6, 0xAB, 0xF7, 0x15, 0x88, 0x09, 0xCF, 0x4F, 0x3C};
    uint8_t block[16] = "SYtem AES block", back[16], other[16];
    aes_start(&aes, key, 16);
    aes_encrypt(&aes, block, other);
    aes_decrypt(&aes, other, back);
    check(memcmp(back, block, 16) == 0 && memcmp(other, block, 16) != 0, "AES-128 decryption undoes encryption");
    static const uint8_t key256[32] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32};
    aes_start(&aes, key256, 32);
    aes_encrypt(&aes, block, other);
    aes_decrypt(&aes, other, back);
    check(memcmp(back, block, 16) == 0, "AES-256 decryption too");

    uint8_t pmk[32];
    check(wpa_pmk("password", (const uint8_t *)"IEEE", 4, pmk) && memcmp(pmk, pmk_ieee, 32) == 0, "PMK: password / IEEE");
    check(wpa_pmk("ThisIsAPassword", (const uint8_t *)"ThisIsASSID", 11, pmk) && memcmp(pmk, pmk_long, 32) == 0,
          "PMK: ThisIsAPassword / ThisIsASSID");
    check(!wpa_pmk("short", (const uint8_t *)"x", 1, pmk) &&
              !wpa_pmk("0123456789012345678901234567890123456789012345678901234567890123", (const uint8_t *)"x", 1, pmk) &&
              !wpa_pmk("tab\there!", (const uint8_t *)"x", 1, pmk),
          "passphrases of 8 to 63 printable characters only");
    uint8_t out[64];
    wpa_prf((const uint8_t *)"\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b\x0b", 20, "prefix",
            (const uint8_t *)"Hi There", 8, out, 64);
    check(memcmp(out, prf_out, 64) == 0, "PRF-512");
    uint8_t unwrapped[24];
    check(wpa_unwrap(wrap_kek, wrap_out, sizeof(wrap_out), unwrapped) && memcmp(unwrapped, wrap_plain, 24) == 0,
          "AES key unwrap");
    uint8_t broken[32];
    memcpy(broken, wrap_out, 32);
    broken[20] ^= 1;
    check(!wpa_unwrap(wrap_kek, broken, 32, unwrapped) && !wpa_unwrap(wrap_kek, wrap_out, 31, unwrapped) &&
              !wpa_unwrap(wrap_kek, wrap_out, 16, unwrapped),
          "a changed or cut wrapped key is refused");

    uint8_t frame[128], sealed[128], opened[128];
    memcpy(frame, ccmp_header, sizeof(ccmp_header));
    memcpy(frame + sizeof(ccmp_header), ccmp_body, sizeof(ccmp_body));
    ccmp_encrypt(ccmp_tk, 0xB5039776E70CULL, 0, frame, sizeof(ccmp_header), sizeof(ccmp_body), sealed);
    check(memcmp(sealed, ccmp_out, sizeof(ccmp_out)) == 0, "CCMP encryption of a QoS data frame");
    uint32_t size = 0;
    uint64_t pn = 0;
    check(ccmp_decrypt(ccmp_tk, ccmp_out, sizeof(ccmp_header), sizeof(ccmp_out), opened, &size, &pn) &&
              size == sizeof(ccmp_header) + sizeof(ccmp_body) && opened[0] == frame[0] && opened[1] == (frame[1] & ~0x40) &&
              memcmp(opened + 2, frame + 2, size - 2) == 0 && pn == 0xB5039776E70CULL,
          "CCMP decryption and the packet number");
    memcpy(broken, ccmp_out, 32);
    uint8_t changed[62];
    memcpy(changed, ccmp_out, 62);
    changed[40] ^= 0x80;
    check(!ccmp_decrypt(ccmp_tk, changed, sizeof(ccmp_header), 62, opened, &size, &pn), "a changed byte fails the MIC");
    memcpy(changed, ccmp_out, 62);
    changed[16] ^= 1; /* A3 is in the AAD */
    check(!ccmp_decrypt(ccmp_tk, changed, sizeof(ccmp_header), 62, opened, &size, &pn), "so does a changed address");
    check(!ccmp_decrypt(ccmp_tk, ccmp_out, sizeof(ccmp_header), 40, opened, &size, &pn), "a short frame is refused");
    /* a plain (non-QoS) data frame both ways */
    static const uint8_t plain_header[24] = {0x08, 0x01, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 0x30, 0x01};
    uint8_t body[300];
    for (unsigned i = 0; i < sizeof(body); ++i)
        body[i] = (uint8_t)(i * 13u);
    memcpy(frame, plain_header, 24);
    static uint8_t big[400], big_out[400], big_back[400];
    memcpy(big, plain_header, 24);
    memcpy(big + 24, body, sizeof(body));
    ccmp_encrypt(ccmp_tk, 77, 1, big, 24, sizeof(body), big_out);
    check(ccmp_decrypt(ccmp_tk, big_out, 24, 24 + 8 + sizeof(body) + 8, big_back, &size, &pn) && pn == 77 &&
              memcmp(big_back + 24, body, sizeof(body)) == 0 && (big_out[27 + 0] >> 6) == 1,
          "a 300-byte frame round trip with key 1");
}

/* The access point of the handshake */
static const uint8_t ap[6] = {0x02, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE}, sta[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55};
static uint8_t ap_kck[16], ap_kek[16], ap_tk[16];

static void wrap(const uint8_t kek[16], const uint8_t *plain, uint32_t size, uint8_t *out)
{
    uint32_t n = size / 8u;
    uint8_t a[8], r[8][8], block[16];
    memset(a, 0xA6, 8);
    memcpy(r, plain, size);
    aes_t aes;
    aes_start(&aes, kek, 16);
    for (unsigned j = 0; j < 6; ++j)
        for (unsigned i = 1; i <= n; ++i)
        {
            memcpy(block, a, 8);
            memcpy(block + 8, r[i - 1], 8);
            aes_encrypt(&aes, block, block);
            uint64_t t = (uint64_t)n * j + i;
            memcpy(a, block, 8);
            for (unsigned k = 0; k < 8; ++k)
                a[7 - k] ^= (uint8_t)(t >> (8 * k));
            memcpy(r[i - 1], block + 8, 8);
        }
    memcpy(out, a, 8);
    memcpy(out + 8, r, size);
}

static uint32_t key_frame(uint16_t info, uint64_t replay, const uint8_t *nonce, const uint8_t *data, uint32_t data_size,
                          const uint8_t *kck, uint8_t *out)
{
    uint32_t size = 99 + data_size;
    memset(out, 0, size + 8);
    out[0] = 2, out[1] = 3, out[2] = (uint8_t)((size - 4) >> 8), out[3] = (uint8_t)(size - 4), out[4] = 2;
    out[5] = (uint8_t)(info >> 8), out[6] = (uint8_t)info;
    out[8] = 16;
    for (unsigned i = 0; i < 8; ++i)
        out[9 + i] = (uint8_t)(replay >> (56 - 8 * i));
    if (nonce)
        memcpy(out + 17, nonce, 32);
    out[97] = (uint8_t)(data_size >> 8), out[98] = (uint8_t)data_size;
    if (data_size)
        memcpy(out + 99, data, data_size);
    if (kck)
    {
        uint8_t digest[20];
        hmac(HASH_SHA1, kck, 16, out, size, digest);
        memcpy(out + 81, digest, 16);
    }
    return size;
}

static bool mic_ok(const uint8_t *frame, uint32_t size, const uint8_t *kck)
{
    uint8_t copy[600], digest[20];
    memcpy(copy, frame, size);
    memset(copy + 81, 0, 16);
    hmac(HASH_SHA1, kck, 16, copy, size, digest);
    return memcmp(digest, frame + 81, 16) == 0;
}

static uint32_t gtk_data(const uint8_t gtk[16], uint8_t id, uint8_t *out)
{
    uint8_t plain[48] = {0x30, 0x14, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02, 0x00, 0x00,
                         0xDD, 22, 0x00, 0x0F, 0xAC, 0x01, id, 0};
    memcpy(plain + 30, gtk, 16);
    plain[46] = 0xDD; /* padding to a multiple of 8 */
    wrap(ap_kek, plain, 48, out);
    return 56;
}

static void test_handshake(void)
{
    uint8_t pmk[32], snonce[32], anonce[32], gtk[16], reply[WPA_EAPOL_LIMIT], frame[600];
    wpa_pmk("correct horse battery", (const uint8_t *)"Home", 4, pmk);
    for (unsigned i = 0; i < 32; ++i)
        snonce[i] = (uint8_t)(i * 5 + 1), anonce[i] = (uint8_t)(200 - i);
    for (unsigned i = 0; i < 16; ++i)
        gtk[i] = (uint8_t)(0x40 + i);
    static wpa_t wpa;
    wpa_start(&wpa, pmk, sta, ap, snonce);
    uint32_t reply_size = 0;
    /* message 1 */
    uint32_t size = key_frame(0x008A, 1, anonce, 0, 0, 0, frame);
    check(wpa_eapol(&wpa, frame, size + 4, reply, &reply_size) == WPA_REPLY && reply_size >= 99 + 22, "message 1 answers");
    /* the access point derives the same keys from message 2 */
    uint8_t data[76], ptk[48];
    memcpy(data, sta[0] < ap[0] || memcmp(sta, ap, 6) < 0 ? sta : ap, 6);
    memcpy(data + 6, memcmp(sta, ap, 6) < 0 ? ap : sta, 6);
    memcpy(data + 12, memcmp(snonce, anonce, 32) < 0 ? snonce : anonce, 32);
    memcpy(data + 44, memcmp(snonce, anonce, 32) < 0 ? anonce : snonce, 32);
    wpa_prf(pmk, 32, "Pairwise key expansion", data, sizeof(data), ptk, 48);
    memcpy(ap_kck, ptk, 16), memcpy(ap_kek, ptk + 16, 16), memcpy(ap_tk, ptk + 32, 16);
    check(mic_ok(reply, reply_size, ap_kck), "message 2 has a MIC the access point accepts");
    check(memcmp(reply + 17, snonce, 32) == 0 && reply[99] == 0x30 && ((reply[5] << 8 | reply[6]) & 0x0108) == 0x0108,
          "message 2: SNonce, the RSN element, pairwise with MIC");
    /* message 3 with a wrong MIC, then a good one */
    uint8_t wrapped[64];
    uint32_t wrapped_size = gtk_data(gtk, 1, wrapped);
    size = key_frame(0x13CA, 2, anonce, wrapped, wrapped_size, ap_kck, frame);
    frame[90] ^= 1;
    check(wpa_eapol(&wpa, frame, size, reply, &reply_size) == WPA_NOTHING && !wpa.installed, "a bad MIC is not answered");
    frame[90] ^= 1;
    uint8_t other_anonce[32];
    memcpy(other_anonce, anonce, 32);
    other_anonce[0] ^= 1;
    uint32_t other_size = key_frame(0x13CA, 2, other_anonce, wrapped, wrapped_size, ap_kck, reply);
    uint8_t scratch[WPA_EAPOL_LIMIT];
    uint32_t scratch_size;
    check(wpa_eapol(&wpa, reply, other_size, scratch, &scratch_size) == WPA_NOTHING, "message 3 with another ANonce is dropped");
    check(wpa_eapol(&wpa, frame, size, reply, &reply_size) == WPA_KEYS, "message 3 installs the keys");
    check(memcmp(wpa.tk, ap_tk, 16) == 0 && wpa.gtk_size == 16 && memcmp(wpa.gtk, gtk, 16) == 0 && wpa.gtk_id == 1,
          "the pairwise key and the group key 1");
    check(mic_ok(reply, reply_size, ap_kck) && ((reply[5] << 8 | reply[6]) & 0x0308) == 0x0308 && reply_size == 99,
          "message 4: pairwise, secure, MIC, no data");
    check(wpa_eapol(&wpa, frame, size, reply, &reply_size) == WPA_NOTHING, "message 3 again (a replay) is dropped");
    size = key_frame(0x13CA, 3, anonce, wrapped, wrapped_size, ap_kck, frame);
    check(wpa_eapol(&wpa, frame, size, reply, &reply_size) == WPA_REPLY && memcmp(wpa.tk, ap_tk, 16) == 0,
          "a resent message 3 is answered, the keys not reinstalled");
    size = key_frame(0x008A, 4, other_anonce, 0, 0, 0, frame);
    check(wpa_eapol(&wpa, frame, size, reply, &reply_size) == WPA_NOTHING && memcmp(wpa.tk, ap_tk, 16) == 0,
          "a new message 1 after joining does not change the keys (KRACK)");
    /* the group key handshake */
    uint8_t new_gtk[16];
    for (unsigned i = 0; i < 16; ++i)
        new_gtk[i] = (uint8_t)(0x90 + i);
    wrapped_size = gtk_data(new_gtk, 2, wrapped);
    size = key_frame(0x1382, 5, 0, wrapped, wrapped_size, ap_kck, frame);
    check(wpa_eapol(&wpa, frame, size, reply, &reply_size) == WPA_GROUP && memcmp(wpa.gtk, new_gtk, 16) == 0 &&
              wpa.gtk_id == 2 && mic_ok(reply, reply_size, ap_kck),
          "a new group key, answered");
    check(wpa_eapol(&wpa, frame, size, reply, &reply_size) == WPA_NOTHING, "its replay is dropped");
    /* hostile frames */
    unsigned survived = 0;
    for (uint32_t cut = 0; cut < size; ++cut)
        survived += wpa_eapol(&wpa, frame, cut, reply, &reply_size) == WPA_NOTHING;
    check(survived == size, "every cut frame is dropped");
    frame[97] = 0xFF;
    check(wpa_eapol(&wpa, frame, size, reply, &reply_size) == WPA_NOTHING, "a key data length past the frame");
    wpa_forget(&wpa);
    check(!wpa.installed && wpa.tk[0] == 0 && wpa.pmk[0] == 0, "forgetting wipes the keys");
}

static void test_frames(void)
{
    uint8_t beacon[200] = {0x80, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x02, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE,
                           0x02, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0, 0};
    uint32_t size = 24;
    memset(beacon + size, 0, 8), size += 8;
    beacon[size++] = 100, beacon[size++] = 0;   /* interval */
    beacon[size++] = 0x11, beacon[size++] = 0x04; /* ESS, privacy, short slot */
    static const uint8_t elements[] = {0, 4, 'H', 'o', 'm', 'e', 3, 1, 6, 48, 20, 1, 0, 0, 0x0F, 0xAC, 4, 1, 0, 0, 0x0F, 0xAC, 4,
                                       1, 0, 0, 0x0F, 0xAC, 2, 0x0C, 0};
    memcpy(beacon + size, elements, sizeof(elements));
    size += sizeof(elements);
    wifi_network_t network;
    check(wifi_parse_beacon(beacon, size, &network) && strcmp(network.ssid, "Home") == 0 && network.channel == 6 &&
              network.security == WIFI_WPA2 && network.interval == 100 && memcmp(network.bssid, ap, 6) == 0,
          "a WPA2 beacon");
    beacon[size - 2] = 0x40 | 0x0C; /* management frame protection required */
    check(wifi_parse_beacon(beacon, size, &network) && network.security == WIFI_UNSUPPORTED, "required MFP is not yet");
    beacon[34] = 0x01;
    check(wifi_parse_beacon(beacon, 34 + 2 + 6, &network) && network.security == WIFI_OPEN, "an open network");
    beacon[34] = 0x11;
    beacon[size - 13] = 2; /* TKIP pairwise only */
    beacon[size - 2] = 0x0C;
    check(wifi_parse_beacon(beacon, size, &network) && network.security == WIFI_UNSUPPORTED, "TKIP is not");
    unsigned survived = 0;
    for (uint32_t cut = 0; cut < size; ++cut)
        survived += !wifi_parse_beacon(beacon, cut, &network) || network.ssid_size <= 4;
    check(survived == size, "cut beacons are safe");
    beacon[36 + 1] = 200;
    check(!wifi_parse_beacon(beacon, size, &network), "an SSID element longer than the frame");

    uint8_t out[300];
    check(wifi_probe_request(sta, "Home", out) > 30 && out[0] == 0x40 && out[24] == 0 && out[25] == 4, "a probe request");
    size = wifi_authentication(sta, ap, 5, out);
    check(size == 30 && out[0] == 0xB0 && memcmp(out + 4, ap, 6) == 0 && out[26] == 1, "open authentication");
    beacon[36 + 1] = 4;
    wifi_parse_beacon(beacon, sizeof(beacon) < 80 ? 0 : 36 + 6 + 3, &network);
    strcpy(network.ssid, "Home"), network.ssid_size = 4, memcpy(network.bssid, ap, 6), network.capability = 0x0411;
    static const uint8_t rsn[] = {0x30, 0x14, 1, 0, 0, 0x0F, 0xAC, 4, 1, 0, 0, 0x0F, 0xAC, 4, 1, 0, 0, 0x0F, 0xAC, 2, 0, 0};
    size = wifi_association(sta, &network, rsn, sizeof(rsn), out);
    check(out[0] == 0x00 && out[24] == 0x11 && out[28] == 0 && out[29] == 4 && memcmp(out + size - sizeof(rsn), rsn, sizeof(rsn)) == 0,
          "the association request carries the SSID and the RSN element");
    uint8_t response[40] = {0x10, 0, 0, 0};
    memcpy(response + 10, ap, 6);
    response[26] = 0, response[28] = 3, response[29] = 0xC0;
    uint16_t aid = 0;
    check(wifi_response_status(response, 36, ap, &aid) == 0 && aid == 3, "an association response with AID 3");
    response[26] = 17;
    check(wifi_response_status(response, 36, ap, &aid) == 17, "a refusal has its status");
    check(wifi_response_status(response, 36, sta, &aid) == -1, "a response from another access point");
    response[0] = 0xC0;
    check(wifi_is_disconnect(response, 26, ap), "a deauthentication");

    uint8_t ethernet[100] = {1, 2, 3, 4, 5, 6, 0x02, 0x11, 0x22, 0x33, 0x44, 0x55, 0x08, 0x00};
    for (unsigned i = 14; i < 100; ++i)
        ethernet[i] = (uint8_t)i;
    uint32_t header = 0;
    size = wifi_from_ethernet(ap, 9, ethernet, 100, out, &header);
    check(size == 24 + 8 + 86 && header == 24 && out[1] == 0x01 && memcmp(out + 4, ap, 6) == 0 && memcmp(out + 16, ethernet, 6) == 0 &&
              out[30] == 0x08 && out[31] == 0x00,
          "Ethernet to an 802.11 data frame to the access point");
    /* and back, as the access point sends it */
    out[1] = 0x02;
    memcpy(out + 4, sta, 6), memcpy(out + 10, ap, 6), memcpy(out + 16, ethernet, 6);
    uint8_t back[200];
    uint32_t got = wifi_to_ethernet(ap, out, size, back);
    check(got == 100 && memcmp(back, sta, 6) == 0 && memcmp(back + 6, ethernet, 6) == 0 && memcmp(back + 12, ethernet + 12, 88) == 0,
          "an 802.11 data frame from the access point to Ethernet");
    out[1] = 0x01;
    check(wifi_to_ethernet(ap, out, size, back) == 0, "a frame to the DS is not ours");
    out[1] = 0x02, out[10] ^= 1;
    check(wifi_to_ethernet(ap, out, size, back) == 0, "nor one from another access point");
    out[10] ^= 1, out[0] = 0x48;
    check(wifi_to_ethernet(ap, out, size, back) == 0, "nor a null data frame");
    out[0] = 0x88; /* QoS: the header has two more bytes */
    check(wifi_data_header(out, size) == 26, "a QoS data header is 26 bytes");
}

int main(void)
{
    test_crypto();
    test_handshake();
    test_frames();
    printf("test_wpa: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
