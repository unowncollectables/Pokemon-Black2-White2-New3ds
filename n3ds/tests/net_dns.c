/* SPDX-License-Identifier: GPL-3.0-or-later */
/* cc -std=c11 -Wall -Wextra -I source tests/net_dns.c -o net_dns */
#include "net_dns.h"
#include <assert.h>

static uint8_t query[DNS_PACKET], buf[DNS_PACKET + 1];
static const uint8_t addr[] = {192, 0, 2, 9};
static const uint8_t record[] = {
    0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 30, 0, 4, 192, 0, 2, 9
};

static void expect(size_t n, int result) {
    uint32_t ip = 123;
    assert(dns_answer(query, buf, n, &ip) == result);
    if (result)
        assert(ip == 123);
    else
        assert(!memcmp(&ip, addr, sizeof addr));
}

int main(void) {
    assert(dns_wfc_host("NAS.NintendoWifi.NET."));
    assert(dns_wfc_host("gpcm.gs.nintendowifi.net"));
    assert(!dns_wfc_host("notnintendowifi.net"));
    assert(!dns_wfc_host("nas.nintendowifi.net.example"));
    assert(!dns_wfc_host(""));
    assert(dns_question(query, "", 0) == DNS_BAD_NAME);
    assert(dns_question(query, ".host", 0) == DNS_BAD_NAME);
    assert(dns_question(query, "host..name", 0) == DNS_BAD_NAME);
    char name[256];
    memset(name, 'a', sizeof name);
    name[64] = 0;
    assert(dns_question(query, name, 0) == DNS_BAD_NAME);
    name[64] = 'a';
    name[63] = name[127] = name[191] = '.';
    name[254] = 0;
    assert(dns_question(query, name, 0) == DNS_BAD_NAME);
    name[253] = 0;
    assert(dns_question(query, name, 0) == 12 + 255 + 4);

    size_t q = dns_question(query, "NAS.nintendowifi.net.", 0x1234);
    assert(q == 38 && query[0] == 0x12 && query[1] == 0x34 && query[13] == 'n');
    memcpy(buf, query, q);
    buf[2] = 0x81;
    buf[7] = 1;
    buf[13] = 'N';
    memcpy(buf + q, record, sizeof record);
    size_t n = q + sizeof record;
    expect(n, 0);
    for (size_t cut = 0; cut < n; ++cut)
        expect(cut, DNS_INVALID);
    expect(sizeof buf, DNS_INVALID);
    const size_t fields[] = {0, 1, 4, 5, 6, 13, q - 1, q - 3, q + 11};
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; ++i) {
        buf[fields[i]] ^= 1;
        expect(n, DNS_INVALID);
        buf[fields[i]] ^= 1;
    }
    buf[2] = 1;
    expect(n, DNS_INVALID);
    buf[2] = 0x83;
    expect(n, DNS_TRUNCATED);
    buf[2] = 0x81;
    buf[3] = 3;
    expect(n, DNS_SERVER_ERROR);
    buf[3] = 0;
    buf[7] = 0;
    expect(q, DNS_EMPTY);
    buf[7] = 1;
    buf[q + 5] = 3;
    expect(n, DNS_NO_ADDRESS);
    buf[q + 5] = 1;
    buf[q + 1] = q;
    expect(n, DNS_INVALID);
    buf[q + 1] = 16; /* unrelated owner, nintendowifi.net */
    expect(n, DNS_NO_ADDRESS);

    /* Reply in reverse order. Ignore the unrelated first address,
     * follow the compressed CNAME to its exact matching record. */
    buf[q + 15] = 99;
    buf[7] = 3;
    const uint8_t alias[] = {3, 'w', 'f', 'c', 0xc0, 16};
    memcpy(buf + n, alias, sizeof alias);
    memcpy(buf + n + sizeof alias, record + 2, sizeof record - 2);
    size_t last = n + sizeof alias + sizeof record - 2;
    const uint8_t cname[] = {0xc0, 12, 0, 5, 0, 1, 0, 0, 0, 1, 0, 2, 0xc0, (uint8_t)n};
    memcpy(buf + last, cname, sizeof cname);
    size_t end = last + sizeof cname;
    expect(end, 0);
    buf[end - 1] = 12; /* alias cycle */
    expect(end, DNS_INVALID);
    buf[end - 1] = end - 2; /* compression cycle */
    expect(end, DNS_INVALID);
    buf[end - 1] = n;
    buf[end - 3] = 1;
    expect(end, DNS_INVALID);
    return 0;
}
