#include "wpa.h"
#include "crypto.h"

/* WPA2-Personal and 802.11 frames (wpa.h). References: IEEE 802.11-2016 12.7 (keys and the
   handshakes), 12.5.3 (CCMP), 9.3 (frame formats); RFC 3394 (key wrap). */

static void copy(void *target, const void *source, uint32_t size)
{
    uint8_t *t = target;
    const uint8_t *s = source;
    while (size--)
        *t++ = *s++;
}

static void zero(void *target, uint32_t size)
{
    volatile uint8_t *t = target;
    while (size--)
        *t++ = 0;
}

static bool equal(const void *a, const void *b, uint32_t size)
{
    const uint8_t *x = a, *y = b;
    uint8_t difference = 0;
    while (size--)
        difference |= *x++ ^ *y++;
    return difference == 0;
}

static int compare(const uint8_t *a, const uint8_t *b, uint32_t size)
{
    for (uint32_t i = 0; i < size; ++i)
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    return 0;
}

static uint16_t be16(const uint8_t *p)
{
    return (uint16_t)(p[0] << 8 | p[1]);
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static uint64_t be64(const uint8_t *p)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < 8; ++i)
        value = value << 8 | p[i];
    return value;
}

static void put16(uint8_t *p, uint16_t value)
{
    p[0] = (uint8_t)(value >> 8);
    p[1] = (uint8_t)value;
}

/* Keys */

bool wpa_pmk(const char *passphrase, const uint8_t *ssid, uint32_t ssid_size, uint8_t pmk[WPA_PMK_SIZE])
{
    uint32_t length = 0;
    while (passphrase[length])
    {
        if ((uint8_t)passphrase[length] < 32u || (uint8_t)passphrase[length] > 126u)
            return false;
        ++length;
    }
    if (length < 8u || length > 63u || ssid_size > WPA_SSID_LIMIT)
        return false;
    hmac_t keyed;
    hmac_start(&keyed, HASH_SHA1, (const uint8_t *)passphrase, length);
    for (uint32_t block = 1; block <= 2; ++block)
    {
        uint8_t counter[4] = {0, 0, 0, (uint8_t)block};
        uint8_t u[SHA1_SIZE], sum[SHA1_SIZE];
        hmac_t mac = keyed;
        hmac_add(&mac, ssid, ssid_size);
        hmac_add(&mac, counter, 4);
        hmac_finish(&mac, u);
        copy(sum, u, SHA1_SIZE);
        for (unsigned round = 1; round < 4096u; ++round)
        {
            mac = keyed;
            hmac_add(&mac, u, SHA1_SIZE);
            hmac_finish(&mac, u);
            for (unsigned i = 0; i < SHA1_SIZE; ++i)
                sum[i] ^= u[i];
        }
        copy(pmk + (block - 1u) * SHA1_SIZE, sum, block == 1 ? SHA1_SIZE : WPA_PMK_SIZE - SHA1_SIZE);
        zero(u, sizeof(u));
        zero(sum, sizeof(sum));
    }
    zero(&keyed, sizeof(keyed));
    return true;
}

void wpa_prf(const uint8_t *key, uint32_t key_size, const char *label, const uint8_t *data, uint32_t data_size,
             uint8_t *output, uint32_t size)
{
    uint32_t label_size = 0;
    while (label[label_size])
        ++label_size;
    static const uint8_t nothing = 0;
    for (uint8_t counter = 0; size; ++counter)
    {
        uint8_t digest[SHA1_SIZE];
        hmac_t mac;
        hmac_start(&mac, HASH_SHA1, key, key_size);
        hmac_add(&mac, label, label_size);
        hmac_add(&mac, &nothing, 1);
        hmac_add(&mac, data, data_size);
        hmac_add(&mac, &counter, 1);
        hmac_finish(&mac, digest);
        uint32_t part = size < SHA1_SIZE ? size : SHA1_SIZE;
        copy(output, digest, part);
        output += part;
        size -= part;
        zero(digest, sizeof(digest));
    }
}

bool wpa_unwrap(const uint8_t kek[WPA_KEY_SIZE], const uint8_t *input, uint32_t size, uint8_t *output)
{
    if (size % 8u || size < 24u || size > 8u * 64u)
        return false;
    uint32_t n = size / 8u - 1u;
    uint8_t a[8], r[64][8];
    copy(a, input, 8);
    for (uint32_t i = 0; i < n; ++i)
        copy(r[i], input + 8u * (i + 1u), 8);
    aes_t aes;
    aes_start(&aes, kek, WPA_KEY_SIZE);
    for (int j = 5; j >= 0; --j)
        for (uint32_t i = n; i >= 1u; --i)
        {
            uint64_t t = (uint64_t)n * (uint64_t)j + i;
            uint8_t block[16];
            copy(block, a, 8);
            for (unsigned k = 0; k < 8; ++k)
                block[7 - k] ^= (uint8_t)(t >> (8u * k));
            copy(block + 8, r[i - 1u], 8);
            aes_decrypt(&aes, block, block);
            copy(a, block, 8);
            copy(r[i - 1u], block + 8, 8);
        }
    zero(&aes, sizeof(aes));
    for (unsigned k = 0; k < 8; ++k)
        if (a[k] != 0xA6u)
        {
            zero(r, sizeof(r));
            return false;
        }
    for (uint32_t i = 0; i < n; ++i)
        copy(output + 8u * i, r[i], 8);
    zero(r, sizeof(r));
    return true;
}

/* CCMP */

static bool has_four_addresses(const uint8_t *header)
{
    return (header[1] & 3u) == 3u;
}

static bool is_qos(const uint8_t *header)
{
    return (header[0] & 0x0Cu) == 0x08u && (header[0] & 0x80u);
}

/* The nonce and the additional authenticated data of 12.5.3.3 */
static uint32_t ccmp_setup(const uint8_t *header, uint32_t header_size, uint64_t pn, uint8_t nonce[13],
                           uint8_t aad[32])
{
    bool qos = is_qos(header), four = has_four_addresses(header);
    uint8_t priority = 0;
    if (qos)
        priority = header[four ? 30 : 24] & 0x0Fu;
    /* management frames (MFP) would set bit 4; data frames only here */
    nonce[0] = priority;
    copy(nonce + 1, header + 10, 6);
    for (unsigned i = 0; i < 6; ++i)
        nonce[7 + i] = (uint8_t)(pn >> (8u * (5u - i)));
    uint32_t size = 0;
    aad[size++] = header[0] & (uint8_t)((header[0] & 0x0Cu) == 0x08u ? 0x8Fu : 0xFFu);
    aad[size++] = (uint8_t)((header[1] & 0x47u) | 0x40u);
    copy(aad + size, header + 4, 18); /* A1, A2, A3 */
    size += 18;
    aad[size++] = header[22] & 0x0Fu;
    aad[size++] = 0;
    if (four && header_size >= 30u)
    {
        copy(aad + size, header + 24, 6);
        size += 6;
    }
    if (qos)
    {
        aad[size++] = header[four ? 30 : 24] & 0x0Fu;
        aad[size++] = 0;
    }
    return size;
}

/* CBC-MAC over B0, the AAD and the body, and the counter blocks: CCM with M = 8, L = 2 */
static void ccm(const aes_t *aes, const uint8_t nonce[13], const uint8_t *aad, uint32_t aad_size,
                const uint8_t *input, uint32_t size, uint8_t *output, bool encrypt, uint8_t mic[8])
{
    uint8_t x[16], block[16], counter[16], stream[16];
    block[0] = 0x59u;
    copy(block + 1, nonce, 13);
    put16(block + 14, (uint16_t)size);
    aes_encrypt(aes, block, x);
    /* the AAD with its 2-byte length, padded */
    uint8_t first[16] = {0};
    put16(first, (uint16_t)aad_size);
    uint32_t taken = aad_size < 14u ? aad_size : 14u;
    copy(first + 2, aad, taken);
    for (unsigned i = 0; i < 16; ++i)
        x[i] ^= first[i];
    aes_encrypt(aes, x, x);
    for (uint32_t at = taken; at < aad_size; at += 16u)
    {
        for (unsigned i = 0; i < 16 && at + i < aad_size; ++i)
            x[i] ^= aad[at + i];
        aes_encrypt(aes, x, x);
    }
    counter[0] = 0x01u;
    copy(counter + 1, nonce, 13);
    for (uint32_t at = 0, index = 1; at < size; at += 16u, ++index)
    {
        put16(counter + 14, (uint16_t)index);
        aes_encrypt(aes, counter, stream);
        uint32_t part = size - at < 16u ? size - at : 16u;
        for (uint32_t i = 0; i < part; ++i)
        {
            uint8_t plain = encrypt ? input[at + i] : (uint8_t)(input[at + i] ^ stream[i]);
            output[at + i] = (uint8_t)(input[at + i] ^ stream[i]);
            x[i] ^= plain;
        }
        aes_encrypt(aes, x, x);
    }
    put16(counter + 14, 0);
    aes_encrypt(aes, counter, stream);
    for (unsigned i = 0; i < 8; ++i)
        mic[i] = x[i] ^ stream[i];
    zero(x, sizeof(x));
    zero(stream, sizeof(stream));
}

void ccmp_encrypt(const uint8_t tk[WPA_KEY_SIZE], uint64_t pn, uint8_t key_id, const uint8_t *frame,
                  uint32_t header_size, uint32_t body_size, uint8_t *output)
{
    uint8_t nonce[13], aad[32];
    copy(output, frame, header_size);
    output[1] |= 0x40u; /* Protected */
    uint32_t aad_size = ccmp_setup(output, header_size, pn, nonce, aad);
    uint8_t *ccmp = output + header_size;
    ccmp[0] = (uint8_t)pn;
    ccmp[1] = (uint8_t)(pn >> 8);
    ccmp[2] = 0;
    ccmp[3] = (uint8_t)(0x20u | (key_id & 3u) << 6);
    for (unsigned i = 0; i < 4; ++i)
        ccmp[4 + i] = (uint8_t)(pn >> (16u + 8u * i));
    aes_t aes;
    aes_start(&aes, tk, WPA_KEY_SIZE);
    ccm(&aes, nonce, aad, aad_size, frame + header_size, body_size, ccmp + CCMP_HEADER_SIZE, true,
        ccmp + CCMP_HEADER_SIZE + body_size);
    zero(&aes, sizeof(aes));
}

bool ccmp_decrypt(const uint8_t tk[WPA_KEY_SIZE], const uint8_t *frame, uint32_t header_size, uint32_t size,
                  uint8_t *output, uint32_t *output_size, uint64_t *pn)
{
    if (size < header_size + CCMP_HEADER_SIZE + CCMP_MIC_SIZE || !(frame[1] & 0x40u))
        return false;
    const uint8_t *ccmp = frame + header_size;
    if (!(ccmp[3] & 0x20u))
        return false; /* no extended IV: WEP or TKIP */
    uint64_t number = (uint64_t)ccmp[0] | (uint64_t)ccmp[1] << 8;
    for (unsigned i = 0; i < 4; ++i)
        number |= (uint64_t)ccmp[4 + i] << (16u + 8u * i);
    uint8_t nonce[13], aad[32], mic[8];
    uint32_t aad_size = ccmp_setup(frame, header_size, number, nonce, aad);
    uint32_t body = size - header_size - CCMP_HEADER_SIZE - CCMP_MIC_SIZE;
    aes_t aes;
    aes_start(&aes, tk, WPA_KEY_SIZE);
    ccm(&aes, nonce, aad, aad_size, ccmp + CCMP_HEADER_SIZE, body, output + header_size, false, mic);
    zero(&aes, sizeof(aes));
    if (!equal(mic, ccmp + CCMP_HEADER_SIZE + body, CCMP_MIC_SIZE))
    {
        zero(output + header_size, body);
        return false;
    }
    copy(output, frame, header_size);
    output[1] &= (uint8_t)~0x40u;
    *output_size = header_size + body;
    *pn = number;
    return true;
}

/* The supplicant */

#define KEY_INFO_VERSION 0x0007u
#define KEY_INFO_PAIRWISE 0x0008u
#define KEY_INFO_INSTALL 0x0040u
#define KEY_INFO_ACK 0x0080u
#define KEY_INFO_MIC 0x0100u
#define KEY_INFO_SECURE 0x0200u
#define KEY_INFO_ERROR 0x0400u
#define KEY_INFO_REQUEST 0x0800u
#define KEY_INFO_ENCRYPTED 0x1000u
#define EAPOL_KEY_HEADER 99u
#define MIC_AT 81u

static const uint8_t own_rsn[] = {0x30, 0x14, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04, 0x01, 0x00, 0x00, 0x0F,
                                  0xAC, 0x04, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02, 0x00, 0x00};

void wpa_start(wpa_t *wpa, const uint8_t pmk[WPA_PMK_SIZE], const uint8_t own[6], const uint8_t ap[6],
               const uint8_t snonce[WPA_NONCE_SIZE])
{
    zero(wpa, sizeof(*wpa));
    copy(wpa->pmk, pmk, WPA_PMK_SIZE);
    copy(wpa->own, own, 6);
    copy(wpa->ap, ap, 6);
    copy(wpa->snonce, snonce, WPA_NONCE_SIZE);
    copy(wpa->rsn, own_rsn, sizeof(own_rsn));
    wpa->rsn_size = sizeof(own_rsn);
}

void wpa_forget(wpa_t *wpa)
{
    zero(wpa, sizeof(*wpa));
}

static void mic(const uint8_t kck[WPA_KEY_SIZE], const uint8_t *frame, uint32_t size, uint8_t out[16])
{
    uint8_t digest[SHA1_SIZE];
    hmac(HASH_SHA1, kck, WPA_KEY_SIZE, frame, size, digest);
    copy(out, digest, 16);
    zero(digest, sizeof(digest));
}

static bool mic_matches(const uint8_t kck[WPA_KEY_SIZE], const uint8_t *frame, uint32_t size)
{
    static uint8_t copy_of[WPA_EAPOL_LIMIT];
    copy(copy_of, frame, size);
    zero(copy_of + MIC_AT, 16);
    uint8_t expected[16];
    mic(kck, copy_of, size, expected);
    bool same = equal(expected, frame + MIC_AT, 16);
    zero(expected, sizeof(expected));
    return same;
}

static void derive_ptk(wpa_t *wpa)
{
    uint8_t data[2 * 6 + 2 * WPA_NONCE_SIZE], ptk[48];
    bool own_first = compare(wpa->own, wpa->ap, 6) < 0;
    copy(data, own_first ? wpa->own : wpa->ap, 6);
    copy(data + 6, own_first ? wpa->ap : wpa->own, 6);
    bool snonce_first = compare(wpa->snonce, wpa->anonce, WPA_NONCE_SIZE) < 0;
    copy(data + 12, snonce_first ? wpa->snonce : wpa->anonce, WPA_NONCE_SIZE);
    copy(data + 12 + WPA_NONCE_SIZE, snonce_first ? wpa->anonce : wpa->snonce, WPA_NONCE_SIZE);
    wpa_prf(wpa->pmk, WPA_PMK_SIZE, "Pairwise key expansion", data, sizeof(data), ptk, sizeof(ptk));
    copy(wpa->kck, ptk, 16);
    copy(wpa->kek, ptk + 16, 16);
    copy(wpa->tk, ptk + 32, 16);
    zero(ptk, sizeof(ptk));
    wpa->ptk_ready = true;
}

/* An EAPOL-Key frame of the supplicant: info, the replay counter, nonce and key data */
static uint32_t build_reply(const wpa_t *wpa, uint16_t info, const uint8_t replay[8], const uint8_t *nonce,
                            const uint8_t *data, uint32_t data_size, uint8_t *out)
{
    uint32_t size = EAPOL_KEY_HEADER + data_size;
    zero(out, size);
    out[0] = 0x01; /* 802.1X-2001: what every access point accepts */
    out[1] = 0x03; /* EAPOL-Key */
    put16(out + 2, (uint16_t)(size - 4u));
    out[4] = 0x02; /* RSN */
    put16(out + 5, info);
    copy(out + 9, replay, 8);
    if (nonce)
        copy(out + 17, nonce, WPA_NONCE_SIZE);
    put16(out + 97, (uint16_t)data_size);
    copy(out + EAPOL_KEY_HEADER, data, data_size);
    mic(wpa->kck, out, size, out + MIC_AT);
    return size;
}

/* The GTK key data element (KDE) of decrypted key data */
static bool take_gtk(wpa_t *wpa, const uint8_t *data, uint32_t size, const uint8_t rsc[8])
{
    for (uint32_t at = 0; at + 2u <= size;)
    {
        uint8_t type = data[at], length = data[at + 1];
        if (type == 0xDDu && length == 0 && at + 2u <= size)
            break; /* padding */
        if (at + 2u + length > size)
            return false;
        const uint8_t *element = data + at + 2u;
        if (type == 0xDDu && length >= 6u + 16u && element[0] == 0x00 && element[1] == 0x0F && element[2] == 0xAC &&
            element[3] == 0x01)
        {
            uint32_t key_size = length - 6u;
            if (key_size > sizeof(wpa->gtk))
                return false;
            wpa->gtk_id = element[4] & 3u;
            copy(wpa->gtk, element + 6, key_size);
            wpa->gtk_size = (uint8_t)key_size;
            uint64_t counter = 0;
            for (unsigned i = 0; i < 6; ++i)
                counter |= (uint64_t)rsc[i] << (8u * i);
            wpa->gtk_rsc = counter;
            wpa->gtk_ready = true;
            return true;
        }
        at += 2u + length;
    }
    return false;
}

int wpa_eapol(wpa_t *wpa, const uint8_t *frame, uint32_t size, uint8_t *reply, uint32_t *reply_size)
{
    *reply_size = 0;
    if (size < EAPOL_KEY_HEADER || size > WPA_EAPOL_LIMIT || frame[1] != 0x03 || frame[4] != 0x02)
        return WPA_NOTHING;
    uint32_t body = be16(frame + 2);
    if (body + 4u > size || body + 4u < EAPOL_KEY_HEADER)
        return WPA_NOTHING;
    size = body + 4u; /* padding of the Ethernet frame is not the MIC's */
    uint16_t info = be16(frame + 5);
    uint32_t data_size = be16(frame + 97);
    if ((info & KEY_INFO_VERSION) != 2u || data_size > size - EAPOL_KEY_HEADER ||
        (info & (KEY_INFO_REQUEST | KEY_INFO_ERROR)) || !(info & KEY_INFO_ACK))
        return WPA_NOTHING;
    uint64_t replay = be64(frame + 9);
    if (wpa->replay_seen && replay <= wpa->replay)
        return WPA_NOTHING;
    const uint8_t *data = frame + EAPOL_KEY_HEADER;
    if ((info & KEY_INFO_PAIRWISE) && !(info & KEY_INFO_MIC))
    {
        /* message 1: a new ANonce (a resend with the same one keeps the keys: KRACK) */
        if (!wpa->have_anonce || !equal(wpa->anonce, frame + 17, WPA_NONCE_SIZE))
        {
            if (wpa->installed)
                return WPA_NOTHING; /* a new handshake on a joined network: reassociate instead */
            copy(wpa->anonce, frame + 17, WPA_NONCE_SIZE);
            wpa->have_anonce = true;
            derive_ptk(wpa);
        }
        /* message 1 has no MIC: its replay counter is not taken as seen */
        *reply_size = build_reply(wpa, KEY_INFO_PAIRWISE | KEY_INFO_MIC | 2u, frame + 9, wpa->snonce, wpa->rsn,
                                  wpa->rsn_size, reply);
        return WPA_REPLY;
    }
    if (!wpa->ptk_ready || !(info & KEY_INFO_MIC) || !mic_matches(wpa->kck, frame, size))
        return WPA_NOTHING;
    uint8_t plain[WPA_EAPOL_LIMIT];
    uint32_t plain_size = 0;
    if (info & KEY_INFO_ENCRYPTED)
    {
        if (!wpa_unwrap(wpa->kek, data, data_size, plain))
            return WPA_NOTHING;
        plain_size = data_size - 8u;
    }
    if (info & KEY_INFO_PAIRWISE)
    {
        /* message 3: the same ANonce, Install, the group key */
        if (!(info & KEY_INFO_INSTALL) || !(info & KEY_INFO_ENCRYPTED) || !equal(wpa->anonce, frame + 17, WPA_NONCE_SIZE) ||
            !take_gtk(wpa, plain, plain_size, frame + 65))
        {
            zero(plain, sizeof(plain));
            return WPA_NOTHING;
        }
        zero(plain, sizeof(plain));
        wpa->replay = replay;
        wpa->replay_seen = true;
        *reply_size = build_reply(wpa, KEY_INFO_PAIRWISE | KEY_INFO_MIC | KEY_INFO_SECURE | 2u, frame + 9, 0, 0, 0, reply);
        bool first = !wpa->installed;
        wpa->installed = true;
        return first ? WPA_KEYS : WPA_REPLY;
    }
    /* the group key handshake, once the pairwise keys are in */
    if (!wpa->installed || !(info & KEY_INFO_ENCRYPTED) || !(info & KEY_INFO_SECURE))
    {
        zero(plain, sizeof(plain));
        return WPA_NOTHING;
    }
    uint8_t old[32];
    uint8_t old_size = wpa->gtk_size;
    copy(old, wpa->gtk, sizeof(old));
    bool taken = take_gtk(wpa, plain, plain_size, frame + 65);
    zero(plain, sizeof(plain));
    if (!taken)
        return WPA_NOTHING;
    wpa->replay = replay;
    wpa->replay_seen = true;
    *reply_size = build_reply(wpa, KEY_INFO_MIC | KEY_INFO_SECURE | 2u, frame + 9, 0, 0, 0, reply);
    bool same = old_size == wpa->gtk_size && equal(old, wpa->gtk, old_size);
    zero(old, sizeof(old));
    return same ? WPA_REPLY : WPA_GROUP;
}

/* 802.11 frames */

static const uint8_t broadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

/* The RSN element: PSK with CCMP for the pairwise and group ciphers */
static uint8_t rsn_security(const uint8_t *element, uint32_t length)
{
    if (length < 2u || le16(element) != 1u)
        return WIFI_UNSUPPORTED;
    static const uint8_t ccmp[4] = {0x00, 0x0F, 0xAC, 0x04};
    static const uint8_t psk[4] = {0x00, 0x0F, 0xAC, 0x02};
    static const uint8_t psk256[4] = {0x00, 0x0F, 0xAC, 0x06};
    uint32_t at = 2;
    if (at + 4u > length || !equal(element + at, ccmp, 4))
        return WIFI_UNSUPPORTED;
    at += 4;
    if (at + 2u > length)
        return WIFI_UNSUPPORTED;
    uint32_t count = le16(element + at);
    at += 2;
    bool pairwise = false;
    for (uint32_t i = 0; i < count; ++i, at += 4)
    {
        if (at + 4u > length)
            return WIFI_UNSUPPORTED;
        pairwise = pairwise || equal(element + at, ccmp, 4);
    }
    if (!pairwise || at + 2u > length)
        return WIFI_UNSUPPORTED;
    count = le16(element + at);
    at += 2;
    bool key = false;
    for (uint32_t i = 0; i < count; ++i, at += 4)
    {
        if (at + 4u > length)
            return WIFI_UNSUPPORTED;
        key = key || equal(element + at, psk, 4) || equal(element + at, psk256, 4);
    }
    if (!key)
        return WIFI_UNSUPPORTED;
    /* management frame protection required (bit 6): not yet */
    if (at + 2u <= length && (le16(element + at) & 0x0040u))
        return WIFI_UNSUPPORTED;
    return WIFI_WPA2;
}

bool wifi_parse_beacon(const uint8_t *frame, uint32_t size, wifi_network_t *network)
{
    /* management, subtype 8 (beacon) or 5 (probe response) */
    if (size < 36u || (frame[0] != 0x80u && frame[0] != 0x50u))
        return false;
    zero(network, sizeof(*network));
    copy(network->bssid, frame + 16, 6);
    network->interval = le16(frame + 32);
    network->capability = le16(frame + 34);
    bool privacy = (network->capability & 0x0010u) != 0, rsn = false, ssid = false;
    network->security = privacy ? WIFI_UNSUPPORTED : WIFI_OPEN;
    for (uint32_t at = 36; at + 2u <= size;)
    {
        uint8_t id = frame[at], length = frame[at + 1];
        if (at + 2u + length > size)
            break;
        const uint8_t *element = frame + at + 2u;
        if (id == 0 && !ssid && length <= WPA_SSID_LIMIT)
        {
            copy(network->ssid, element, length);
            network->ssid[length] = '\0';
            network->ssid_size = length;
            ssid = true;
        }
        else if (id == 3 && length == 1)
            network->channel = element[0];
        else if (id == 48 && !rsn)
        {
            rsn = true;
            network->security = privacy ? rsn_security(element, length) : WIFI_UNSUPPORTED;
        }
        at += 2u + length;
    }
    return ssid;
}

static uint32_t management(uint8_t subtype, const uint8_t own[6], const uint8_t to[6], const uint8_t bssid[6],
                           uint8_t *out)
{
    zero(out, 24);
    out[0] = (uint8_t)(subtype << 4);
    copy(out + 4, to, 6);
    copy(out + 10, own, 6);
    copy(out + 16, bssid, 6);
    return 24;
}

static const uint8_t rates[] = {0x01, 0x08, 0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24,
                                0x32, 0x04, 0x30, 0x48, 0x60, 0x6C};

uint32_t wifi_probe_request(const uint8_t own[6], const char *ssid, uint8_t *out)
{
    uint32_t size = management(4, own, broadcast, broadcast, out);
    uint32_t length = 0;
    while (ssid && ssid[length] && length < WPA_SSID_LIMIT)
        ++length;
    out[size++] = 0;
    out[size++] = (uint8_t)length;
    copy(out + size, ssid, length);
    size += length;
    copy(out + size, rates, sizeof(rates));
    return size + sizeof(rates);
}

uint32_t wifi_authentication(const uint8_t own[6], const uint8_t bssid[6], uint16_t sequence, uint8_t *out)
{
    uint32_t size = management(11, own, bssid, bssid, out);
    out[22] = (uint8_t)(sequence << 4);
    out[23] = (uint8_t)(sequence >> 4);
    zero(out + size, 6); /* open system, transaction 1, status 0 */
    out[size + 2] = 1;
    return size + 6;
}

uint32_t wifi_association(const uint8_t own[6], const wifi_network_t *network, const uint8_t *rsn, uint32_t rsn_size,
                          uint8_t *out)
{
    uint32_t size = management(0, own, network->bssid, network->bssid, out);
    uint16_t capability = (uint16_t)(0x0001u | (network->capability & 0x0430u)); /* ESS, privacy, short slot/preamble */
    out[size++] = (uint8_t)capability;
    out[size++] = (uint8_t)(capability >> 8);
    out[size++] = 10; /* listen interval in beacons */
    out[size++] = 0;
    out[size++] = 0;
    out[size++] = network->ssid_size;
    copy(out + size, network->ssid, network->ssid_size);
    size += network->ssid_size;
    copy(out + size, rates, sizeof(rates));
    size += sizeof(rates);
    if (rsn && rsn_size && rsn_size <= 64u)
    {
        copy(out + size, rsn, rsn_size);
        size += rsn_size;
    }
    return size;
}

int wifi_response_status(const uint8_t *frame, uint32_t size, const uint8_t bssid[6], uint16_t *aid)
{
    if (size < 30u || !equal(frame + 10, bssid, 6))
        return -1;
    if (frame[0] == 0xB0u) /* authentication: algorithm, transaction, status */
        return le16(frame + 26) == 2u ? le16(frame + 28) : -1;
    if (frame[0] == 0x10u || frame[0] == 0x30u) /* (re)association response */
    {
        *aid = le16(frame + 28) & 0x3FFFu;
        return le16(frame + 26);
    }
    return -1;
}

bool wifi_is_disconnect(const uint8_t *frame, uint32_t size, const uint8_t bssid[6])
{
    return size >= 26u && (frame[0] == 0xC0u || frame[0] == 0xA0u) && equal(frame + 10, bssid, 6);
}

uint32_t wifi_data_header(const uint8_t *frame, uint32_t size)
{
    if (size < 24u || (frame[0] & 0x0Cu) != 0x08u)
        return 0;
    uint32_t header = has_four_addresses(frame) ? 30u : 24u;
    if (is_qos(frame))
        header += 2u;
    return size >= header ? header : 0;
}

static const uint8_t snap[6] = {0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00};

uint32_t wifi_from_ethernet(const uint8_t bssid[6], uint16_t sequence, const uint8_t *ethernet, uint32_t size,
                            uint8_t *out, uint32_t *header_size)
{
    if (size < 14u)
        return 0;
    zero(out, 24);
    out[0] = 0x08; /* data */
    out[1] = 0x01; /* to the DS */
    copy(out + 4, bssid, 6);
    copy(out + 10, ethernet + 6, 6);
    copy(out + 16, ethernet, 6);
    out[22] = (uint8_t)(sequence << 4);
    out[23] = (uint8_t)(sequence >> 4);
    copy(out + 24, snap, 6);
    copy(out + 30, ethernet + 12, size - 12u);
    *header_size = 24;
    return 24u + 6u + (size - 12u);
}

uint32_t wifi_to_ethernet(const uint8_t bssid[6], const uint8_t *frame, uint32_t size, uint8_t *out)
{
    uint32_t header = wifi_data_header(frame, size);
    /* from the DS only, from our access point, data with a body (subtype bit 2 set: no data) */
    if (!header || (frame[1] & 3u) != 2u || (frame[0] & 0x40u) || !equal(frame + 10, bssid, 6) ||
        size < header + 8u || !equal(frame + header, snap, 6))
        return 0;
    copy(out, frame + 4, 6);      /* destination */
    copy(out + 6, frame + 16, 6); /* source */
    uint32_t payload = size - header - 6u;
    copy(out + 12, frame + header + 6u, payload);
    return 12u + payload;
}
