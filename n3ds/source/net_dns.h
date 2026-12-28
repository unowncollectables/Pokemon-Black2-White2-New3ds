/* SPDX-License-Identifier: GPL-3.0-or-later */
/* IPv4 DNS for the WFC worker. Keep wire parsing independent of soc:U. */
#ifndef PBW2_NET_DNS_H
#define PBW2_NET_DNS_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum {
    DNS_PACKET = 512,
    DNS_NAME = 255,
    DNS_BAD_NAME = -10,
    DNS_SOCKET = -11,
    DNS_SEND = -12,
    DNS_INVALID = -13,
    DNS_NO_ADDRESS = -14,
    DNS_EMPTY = -15,
    DNS_TIMEOUT = -16,
    DNS_RECEIVE = -17,
    DNS_SERVER_ERROR = -18,
    DNS_TRUNCATED = -19
};

static inline uint8_t dns_lower(uint8_t c) {
    return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
}

/* Only WFC hosts use the override. Require a whole label boundary. */
static inline bool dns_wfc_host(const char *name) {
    static const char suffix[] = ".nintendowifi.net";
    size_t len = strlen(name);
    if (len && name[len - 1] == '.')
        --len;
    if (len < sizeof suffix)
        return false;
    name += len - (sizeof suffix - 1);
    for (size_t i = 0; i < sizeof suffix - 1; ++i)
        if (dns_lower(name[i]) != suffix[i])
            return false;
    return true;
}

/* No EDNS. Keep the question intact to compare with the reply. */
static inline int dns_question(uint8_t out[DNS_PACKET], const char *name, uint16_t id) {
    size_t p = 12;
    if (!name || !*name)
        return DNS_BAD_NAME;
    memset(out, 0, p);
    out[0] = id >> 8;
    out[1] = (uint8_t)id;
    out[2] = 1;
    out[5] = 1;
    while (*name) {
        size_t label = p++;
        while (*name && *name != '.') {
            if (p - label > 63 || p >= 12 + DNS_NAME - 1)
                return DNS_BAD_NAME;
            out[p++] = dns_lower(*name++);
        }
        if (p == label + 1)
            return DNS_BAD_NAME;
        out[label] = (uint8_t)(p - label - 1);
        if (*name)
            ++name;
    }
    out[p++] = 0;
    out[p++] = 0;
    out[p++] = 1; /* A */
    out[p++] = 0;
    out[p++] = 1; /* IN */
    return (int)p;
}

static inline unsigned dns_u16(const uint8_t *p) {
    return ((unsigned)p[0] << 8) | p[1];
}

/* Expand to lower-case, length-prefixed labels. A pointer must refer
 * entirely to earlier bytes, so every hop shrinks the readable range.
 * Return bytes consumed at the caller's position, excluding the target. */
static inline size_t dns_name(const uint8_t *buf, size_t end, size_t start, uint8_t out[DNS_NAME]) {
    size_t pos = start, used = 0, written = 0;
    while (pos < end) {
        uint8_t len = buf[pos++];
        if ((len & 0xc0) == 0xc0) {
            if (pos == end)
                return 0;
            size_t target = ((len & 63u) << 8) | buf[pos];
            if (!used)
                used = pos + 1 - start;
            end = pos - 1;
            if (target < 12 || target >= end)
                return 0;
            pos = target;
            continue;
        }
        if (len > 63 || len > end - pos || written + 1 + len > DNS_NAME)
            return 0;
        out[written++] = len;
        if (!len)
            return used ? used : pos - start;
        while (len--) {
            if (!buf[pos])
                return 0;
            out[written++] = dns_lower(buf[pos++]);
        }
    }
    return 0;
}

/* Only follow aliases answered in this datagram. Rescan the small
 * answer section so order doesn't matter. Never issue a follow-up
 * query or overwrite the caller's address on failure. */
static inline int dns_answer(const uint8_t *query, const uint8_t *buf, size_t size, uint32_t *ip) {
    uint8_t wanted[DNS_NAME], owner[DNS_NAME], alias[DNS_NAME];
    if (size < 12 || size > DNS_PACKET || dns_u16(buf) != dns_u16(query) ||
        (buf[2] & 0xf8) != 0x80 || dns_u16(buf + 4) != 1)
        return DNS_INVALID;
    if (buf[2] & 2)
        return DNS_TRUNCATED;
    size_t question = dns_name(buf, size, 12, wanted);
    if (!question || 12 + question + 4 > size ||
        strcmp((const char *)wanted, (const char *)query + 12) ||
        dns_u16(buf + 12 + question) != 1 || dns_u16(buf + 14 + question) != 1)
        return DNS_INVALID;
    if (buf[3] & 15)
        return DNS_SERVER_ERROR;
    unsigned count = dns_u16(buf + 6);
    if (!count)
        return DNS_EMPTY;
    for (unsigned hop = 0; hop <= 8; ++hop) {
        size_t p = 12 + question + 4;
        const uint8_t *address = NULL;
        alias[0] = 0;
        for (unsigned i = 0; i < count; ++i) {
            size_t consumed = dns_name(buf, size, p, owner);
            if (!consumed || p + consumed + 10 > size)
                return DNS_INVALID;
            p += consumed;
            unsigned type = dns_u16(buf + p), klass = dns_u16(buf + p + 2);
            size_t len = dns_u16(buf + p + 8);
            p += 10;
            if (len > size - p)
                return DNS_INVALID;
            if (klass == 1 && !strcmp((const char *)owner, (const char *)wanted)) {
                if (type == 1) {
                    if (len != 4 || alias[0])
                        return DNS_INVALID;
                    if (!address)
                        address = buf + p;
                } else if (type == 5) {
                    if (address || alias[0] || !len || dns_name(buf, p + len, p, alias) != len || !alias[0])
                        return DNS_INVALID;
                }
            }
            p += len;
        }
        if (address) {
            memcpy(ip, address, 4);
            return 0;
        }
        if (!alias[0])
            return DNS_NO_ADDRESS;
        memcpy(wanted, alias, strlen((const char *)alias) + 1);
    }
    return DNS_INVALID;
}

#endif
