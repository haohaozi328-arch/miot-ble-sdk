/**
 * @file host_replay.c
 * @brief Host 抓包回放执行器（纯 C11，零外部依赖，内置 AES-128-CCM）
 *
 * 用法：
 *   host_replay                  # 运行内置黄金样本自检（供 ctest 直接调用）
 *   host_replay <fixture.cap>    # 逐行回放抓包用例文件并校验结果
 */
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "miot_ble/miot_beacon.h"
#include "miot_ble/miot_crypto.h"
#include "miot_ble/miot_spec.h"

/* ================= 最小 AES-128 + RFC 3610 AES-CCM (L=3, M=4) ================= */

static const uint8_t AES_SBOX[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static uint8_t xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x >> 7) * 0x1b)); }

static void aes128_encrypt_block(const uint8_t key[16], const uint8_t in[16], uint8_t out[16])
{
    static const uint8_t rcon[11] = {0x00,0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36};
    uint8_t rk[176];
    memcpy(rk, key, 16);
    for (int i = 4; i < 44; i++) {
        uint8_t t[4];
        memcpy(t, rk + (i - 1) * 4, 4);
        if (i % 4 == 0) {
            uint8_t u = t[0];
            t[0] = AES_SBOX[t[1]] ^ rcon[i / 4];
            t[1] = AES_SBOX[t[2]];
            t[2] = AES_SBOX[t[3]];
            t[3] = AES_SBOX[u];
        }
        for (int j = 0; j < 4; j++) rk[i * 4 + j] = rk[(i - 4) * 4 + j] ^ t[j];
    }

    uint8_t s[16];
    for (int i = 0; i < 16; i++) s[i] = in[i] ^ rk[i];

    for (int round = 1; round <= 10; round++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) s[i] = AES_SBOX[s[i]];
        /* ShiftRows */
        t[0]=s[0]; t[1]=s[5]; t[2]=s[10]; t[3]=s[15];
        t[4]=s[4]; t[5]=s[9]; t[6]=s[14]; t[7]=s[3];
        t[8]=s[8]; t[9]=s[13]; t[10]=s[2]; t[11]=s[7];
        t[12]=s[12]; t[13]=s[1]; t[14]=s[6]; t[15]=s[11];
        if (round < 10) {
            for (int c = 0; c < 4; c++) {
                uint8_t *col = t + c * 4;
                uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                uint8_t xr = a0 ^ a1 ^ a2 ^ a3;
                col[0] ^= xr ^ xtime(a0 ^ a1);
                col[1] ^= xr ^ xtime(a1 ^ a2);
                col[2] ^= xr ^ xtime(a2 ^ a3);
                col[3] ^= xr ^ xtime(a3 ^ a0);
            }
        }
        for (int i = 0; i < 16; i++) s[i] = t[i] ^ rk[round * 16 + i];
    }
    memcpy(out, s, 16);
}

static void xor_block(uint8_t dst[16], const uint8_t *src, size_t n)
{
    for (size_t i = 0; i < n; i++) dst[i] ^= src[i];
}

static int host_aes_ccm(void *ctx, int enc, const uint8_t key[16], const uint8_t nonce[12],
                        const uint8_t *aad, size_t aad_len,
                        const uint8_t *in, size_t len, uint8_t *out, uint8_t tag[4])
{
    (void)ctx;
    uint8_t b0[16], cbc[16], a[16], s[16];
    /* L=3 (nonce=12B), M=4 -> M'=(4-2)/2=1, L'=3-1=2 */
    b0[0] = (uint8_t)((aad_len ? 0x40 : 0x00) | (1u << 3) | 2u);
    memcpy(b0 + 1, nonce, 12);
    b0[13] = (uint8_t)((len >> 16) & 0xFF);
    b0[14] = (uint8_t)((len >> 8) & 0xFF);
    b0[15] = (uint8_t)(len & 0xFF);

    aes128_encrypt_block(key, b0, cbc);

    if (aad_len > 0) {
        uint8_t blk[16];
        memset(blk, 0, sizeof(blk));
        blk[0] = (uint8_t)(aad_len >> 8);
        blk[1] = (uint8_t)(aad_len & 0xFF);
        size_t first = aad_len < 14 ? aad_len : 14;
        memcpy(blk + 2, aad, first);
        xor_block(cbc, blk, 16);
        aes128_encrypt_block(key, cbc, cbc);
        size_t off = first;
        while (off < aad_len) {
            memset(blk, 0, sizeof(blk));
            size_t chunk = (aad_len - off < 16) ? (aad_len - off) : 16;
            memcpy(blk, aad + off, chunk);
            xor_block(cbc, blk, 16);
            aes128_encrypt_block(key, cbc, cbc);
            off += chunk;
        }
    }

    /* CTR encrypt/decrypt */
    memset(a, 0, sizeof(a));
    a[0] = 2u; /* L' = 2 */
    memcpy(a + 1, nonce, 12);
    aes128_encrypt_block(key, a, s); /* S0 for tag */

    if (enc) {
        for (size_t off = 0; off < len; off += 16) {
            size_t chunk = (len - off < 16) ? (len - off) : 16;
            xor_block(cbc, in + off, chunk);
            aes128_encrypt_block(key, cbc, cbc);

            uint32_t ctr = (uint32_t)(off / 16 + 1);
            a[13] = (uint8_t)((ctr >> 16) & 0xFF);
            a[14] = (uint8_t)((ctr >> 8) & 0xFF);
            a[15] = (uint8_t)(ctr & 0xFF);
            uint8_t ks[16];
            aes128_encrypt_block(key, a, ks);
            for (size_t i = 0; i < chunk; i++) out[off + i] = in[off + i] ^ ks[i];
        }
        for (int i = 0; i < 4; i++) tag[i] = cbc[i] ^ s[i];
        return 0;
    } else {
        for (size_t off = 0; off < len; off += 16) {
            size_t chunk = (len - off < 16) ? (len - off) : 16;
            uint32_t ctr = (uint32_t)(off / 16 + 1);
            a[13] = (uint8_t)((ctr >> 16) & 0xFF);
            a[14] = (uint8_t)((ctr >> 8) & 0xFF);
            a[15] = (uint8_t)(ctr & 0xFF);
            uint8_t ks[16];
            aes128_encrypt_block(key, a, ks);
            for (size_t i = 0; i < chunk; i++) out[off + i] = in[off + i] ^ ks[i];

            xor_block(cbc, out + off, chunk);
            aes128_encrypt_block(key, cbc, cbc);
        }
        uint8_t calc[4];
        for (int i = 0; i < 4; i++) calc[i] = cbc[i] ^ s[i];
        return memcmp(calc, tag, 4) == 0 ? 0 : -1;
    }
}

static const miot_crypto_ops_t HOST_CRYPTO = {
    .ctx = NULL,
    .hmac_sha256 = NULL,
    .aes_ccm = host_aes_ccm,
    .ecdh_keygen = NULL,
    .ecdh_shared = NULL,
    .ecdsa_sign = NULL,
};

/* ================= 辅助解析 ================= */

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_hex(const char *s, uint8_t *out, size_t max_len)
{
    size_t n = 0;
    while (*s) {
        if (*s == ':' || *s == ' ' || *s == '-') { s++; continue; }
        int hi = hex_val(s[0]);
        int lo = s[1] ? hex_val(s[1]) : -1;
        if (hi < 0 || lo < 0 || n >= max_len) return -1;
        out[n++] = (uint8_t)((hi << 4) | lo);
        s += 2;
    }
    return (int)n;
}

static const char *find_kv(char *line, const char *key)
{
    size_t klen = strlen(key);
    char *p = line;
    while ((p = strstr(p, key)) != NULL) {
        if ((p == line || p[-1] == ' ' || p[-1] == '\t') && p[klen] == '=') {
            return p + klen + 1;
        }
        p += klen;
    }
    return NULL;
}

static void copy_tok(const char *src, char *dst, size_t cap)
{
    size_t i = 0;
    while (src && src[i] && !isspace((unsigned char)src[i]) && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static uint32_t parse_u32_tok(const char *s)
{
    char buf[32];
    copy_tok(s, buf, sizeof(buf));
    return (uint32_t)strtoul(buf, NULL, 0);
}

static int parse_typed_val(const char *type_str, const char *val_str, miot_spec_value_t *v)
{
    if (strcmp(type_str, "bool") == 0) {
        v->type = MIOT_TYPE_BOOL;
        v->val.u8 = (uint8_t)(strtoul(val_str, NULL, 0) ? 1 : 0);
    } else if (strcmp(type_str, "u8") == 0) {
        v->type = MIOT_TYPE_U8;
        v->val.u8 = (uint8_t)strtoul(val_str, NULL, 0);
    } else if (strcmp(type_str, "i8") == 0) {
        v->type = MIOT_TYPE_I8;
        v->val.i32 = (int8_t)strtol(val_str, NULL, 0);
    } else if (strcmp(type_str, "u16") == 0) {
        v->type = MIOT_TYPE_U16;
        v->val.u16 = (uint16_t)strtoul(val_str, NULL, 0);
    } else if (strcmp(type_str, "i16") == 0) {
        v->type = MIOT_TYPE_I16;
        v->val.i32 = (int16_t)strtol(val_str, NULL, 0);
    } else if (strcmp(type_str, "u32") == 0) {
        v->type = MIOT_TYPE_U32;
        v->val.u32 = (uint32_t)strtoul(val_str, NULL, 0);
    } else if (strcmp(type_str, "i32") == 0) {
        v->type = MIOT_TYPE_I32;
        v->val.i32 = (int32_t)strtol(val_str, NULL, 0);
    } else if (strcmp(type_str, "f32") == 0) {
        v->type = MIOT_TYPE_FLOAT;
        v->val.f = (float)strtod(val_str, NULL);
    } else if (strcmp(type_str, "str") == 0) {
        v->type = MIOT_TYPE_STRING;
        snprintf(v->val.str, sizeof(v->val.str), "%s", val_str);
    } else {
        return -1;
    }
    return 0;
}

/* ================= 指令处理器 ================= */

static int run_line(char *line)
{
    while (*line == ' ' || *line == '\t') line++;
    size_t L = strlen(line);
    while (L > 0 && (line[L - 1] == '\r' || line[L - 1] == '\n' || line[L - 1] == ' '))
        line[--L] = '\0';
    if (L == 0 || line[0] == '#') return 0;

    if (strncmp(line, "SPEC_EVENT_BUILD ", 17) == 0) {
        uint16_t tid = (uint16_t)parse_u32_tok(find_kv(line, "tid"));
        uint8_t siid = (uint8_t)parse_u32_tok(find_kv(line, "siid"));
        uint16_t eiid = (uint16_t)parse_u32_tok(find_kv(line, "eiid"));
        uint16_t piid = (uint16_t)parse_u32_tok(find_kv(line, "piid"));
        char tbuf[16], vbuf[128], ebuf[512];
        copy_tok(find_kv(line, "type"), tbuf, sizeof(tbuf));
        copy_tok(find_kv(line, "val"), vbuf, sizeof(vbuf));
        copy_tok(find_kv(line, "expect"), ebuf, sizeof(ebuf));

        miot_spec_value_t a;
        memset(&a, 0, sizeof(a));
        a.piid = piid;
        if (parse_typed_val(tbuf, vbuf, &a) != 0) return -1;

        uint8_t out[256], exp[256];
        int n = miot_spec_build_event(tid, siid, eiid, &a, 1, out, sizeof(out));
        int en = parse_hex(ebuf, exp, sizeof(exp));
        if (n < 0 || n != en || memcmp(out, exp, (size_t)n) != 0) {
            fprintf(stderr, "FAIL SPEC_EVENT_BUILD: n=%d exp=%d\n", n, en);
            return -1;
        }
        return 1;
    }

    if (strncmp(line, "SPEC_PROP_BUILD ", 16) == 0) {
        uint16_t tid = (uint16_t)parse_u32_tok(find_kv(line, "tid"));
        uint8_t siid = (uint8_t)parse_u32_tok(find_kv(line, "siid"));
        uint16_t piid = (uint16_t)parse_u32_tok(find_kv(line, "piid"));
        char tbuf[16], vbuf[128];
        copy_tok(find_kv(line, "type"), tbuf, sizeof(tbuf));
        copy_tok(find_kv(line, "val"), vbuf, sizeof(vbuf));

        miot_spec_value_t a;
        memset(&a, 0, sizeof(a));
        a.siid = siid;
        a.piid = piid;
        if (parse_typed_val(tbuf, vbuf, &a) != 0) return -1;

        uint8_t out[256];
        int n = miot_spec_build_props_changed(tid, &a, 1, out, sizeof(out));
        if (n < 12 || out[4] != MIOT_OP_PROP_CHANGED || out[5] != 1 || out[6] != siid) {
            fprintf(stderr, "FAIL SPEC_PROP_BUILD: n=%d\n", n);
            return -1;
        }
        const char *exp_s = find_kv(line, "expect");
        if (exp_s) {
            char ebuf[512];
            uint8_t exp[256];
            copy_tok(exp_s, ebuf, sizeof(ebuf));
            int en = parse_hex(ebuf, exp, sizeof(exp));
            if (n != en || memcmp(out, exp, (size_t)n) != 0) {
                fprintf(stderr, "FAIL SPEC_PROP_BUILD expect mismatch\n");
                return -1;
            }
        }
        return 1;
    }

    if (strncmp(line, "SPEC_SET_PARSE ", 15) == 0) {
        uint16_t tid = (uint16_t)parse_u32_tok(find_kv(line, "tid"));
        uint8_t siid = (uint8_t)parse_u32_tok(find_kv(line, "siid"));
        uint16_t piid = (uint16_t)parse_u32_tok(find_kv(line, "piid"));
        char tbuf[16], vbuf[128];
        copy_tok(find_kv(line, "type"), tbuf, sizeof(tbuf));
        copy_tok(find_kv(line, "val"), vbuf, sizeof(vbuf));

        miot_spec_value_t a;
        memset(&a, 0, sizeof(a));
        a.siid = siid;
        a.piid = piid;
        if (parse_typed_val(tbuf, vbuf, &a) != 0) return -1;

        uint8_t enc[140];
        size_t elen = miot_spec_encode_value(&a, enc, sizeof(enc));
        if (elen < 2) return -1;
        /* App→设备 SET 新格式：[siid 1B][piid16 LE][type16=(type<<12)|len][value] */
        uint8_t frame[256];
        size_t n = 6 + 3 + elen;
        uint16_t hdr = (uint16_t)((MIOT_SPEC_VER << 12) | (n & 0x0FFF));
        frame[0] = (uint8_t)hdr; frame[1] = (uint8_t)(hdr >> 8);
        frame[2] = (uint8_t)tid; frame[3] = (uint8_t)(tid >> 8);
        frame[4] = MIOT_OP_SET;
        frame[5] = 1;
        frame[6] = siid;
        frame[7] = (uint8_t)piid; frame[8] = (uint8_t)(piid >> 8);
        memcpy(frame + 9, enc, elen);

        miot_spec_packet_t pkt;
        if (miot_spec_parse(frame, n, &pkt) != 0 || pkt.op != MIOT_OP_SET ||
            pkt.argc != 1 || pkt.args[0].siid != siid ||
            pkt.args[0].piid != piid || pkt.args[0].type != a.type) {
            fprintf(stderr, "FAIL SPEC_SET_PARSE\n");
            return -1;
        }
        return 1;
    }

    if (strncmp(line, "SPEC_K61_ROUNDTRIP ", 19) == 0) {
        char kbuf[64], ivbuf[32], pbuf[512];
        copy_tok(find_kv(line, "key"), kbuf, sizeof(kbuf));
        copy_tok(find_kv(line, "iv"), ivbuf, sizeof(ivbuf));
        uint16_t seq = (uint16_t)parse_u32_tok(find_kv(line, "seq"));
        copy_tok(find_kv(line, "plain"), pbuf, sizeof(pbuf));

        uint8_t key[16], iv[4], pt[256], enc[264], dec[256];
        if (parse_hex(kbuf, key, 16) != 16 || parse_hex(ivbuf, iv, 4) != 4) return -1;
        int plen = parse_hex(pbuf, pt, sizeof(pt));
        if (plen <= 0) return -1;
        if (miot_spec_frame_encrypt(key, iv, seq, pt, (size_t)plen, enc) != 0) return -1;
        if (miot_spec_frame_decrypt(key, iv, seq, enc, (size_t)plen, dec) != 0) return -1;
        if (memcmp(pt, dec, (size_t)plen) != 0) return -1;
        return 1;
    }

    if (strncmp(line, "ADV_V5_BUILD ", 13) == 0) {
        uint16_t pid = (uint16_t)parse_u32_tok(find_kv(line, "pid"));
        uint32_t fcnt = parse_u32_tok(find_kv(line, "fcnt"));
        uint16_t obj_id = (uint16_t)parse_u32_tok(find_kv(line, "obj"));
        char mbuf[32], kbuf[64], tbuf[16], vbuf[64];
        copy_tok(find_kv(line, "mac"), mbuf, sizeof(mbuf));
        copy_tok(find_kv(line, "key"), kbuf, sizeof(kbuf));
        copy_tok(find_kv(line, "type"), tbuf, sizeof(tbuf));
        copy_tok(find_kv(line, "val"), vbuf, sizeof(vbuf));

        miot_beacon_cfg_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.pid = pid;
        if (parse_hex(mbuf, cfg.mac_air, 6) != 6 || parse_hex(kbuf, cfg.beacon_key, 16) != 16)
            return -1;

        uint8_t obj[32];
        size_t olen = 0;
        if (strcmp(tbuf, "u8") == 0)
            olen = miot_beacon_obj_u8(obj, obj_id, (uint8_t)strtoul(vbuf, NULL, 0));
        else if (strcmp(tbuf, "u16") == 0)
            olen = miot_beacon_obj_u16(obj, obj_id, (uint16_t)strtoul(vbuf, NULL, 0));
        else if (strcmp(tbuf, "u24") == 0)
            olen = miot_beacon_obj_u24(obj, obj_id, (uint32_t)strtoul(vbuf, NULL, 0));
        else if (strcmp(tbuf, "i16") == 0)
            olen = miot_beacon_obj_i16(obj, obj_id, (int16_t)strtol(vbuf, NULL, 0));
        else if (strcmp(tbuf, "u32") == 0)
            olen = miot_beacon_obj_u32(obj, obj_id, (uint32_t)strtoul(vbuf, NULL, 0));
        else if (strcmp(tbuf, "f32") == 0)
            olen = miot_beacon_obj_f32(obj, obj_id, (float)strtod(vbuf, NULL));
        else if (strcmp(tbuf, "bytes") == 0) {
            uint8_t raw[16];
            int rlen = parse_hex(vbuf, raw, sizeof(raw));
            if (rlen <= 0) return -1;
            olen = miot_beacon_obj_bytes(obj, obj_id, raw, (size_t)rlen);
        } else return -1;

        uint8_t frame[64];
        int flen = miot_beacon_frame_v5(&cfg, fcnt, obj, olen, frame, sizeof(frame));
        if (flen < 18) return -1;

        /* 反向解密验签：FC(2)|PID(2)|cnt(1)|MAC(6) | ct(N) | ext(3) | MIC(4) */
        uint16_t got_pid = (uint16_t)(frame[2] | (frame[3] << 8));
        if (got_pid != pid || frame[4] != (uint8_t)(fcnt & 0xFF)) return -1;
        size_t ct_len = (size_t)flen - 11 - 7;
        uint8_t nonce[12], aad = 0x11, pt[32], tag[4];
        memcpy(nonce, frame + 5, 6);
        nonce[6] = frame[2]; nonce[7] = frame[3];
        nonce[8] = frame[4];
        nonce[9] = frame[flen - 7]; nonce[10] = frame[flen - 6]; nonce[11] = frame[flen - 5];
        memcpy(tag, frame + flen - 4, 4);

        if (host_aes_ccm(NULL, 0, cfg.beacon_key, nonce, &aad, 1,
                         frame + 11, ct_len, pt, tag) != 0) {
            fprintf(stderr, "FAIL ADV_V5_BUILD: CCM tag mismatch\n");
            return -1;
        }
        uint16_t dec_obj = (uint16_t)(pt[0] | (pt[1] << 8));
        if (dec_obj != obj_id || ct_len != olen || memcmp(pt, obj, olen) != 0) {
            fprintf(stderr, "FAIL ADV_V5_BUILD: decrypted object mismatch\n");
            return -1;
        }
        return 1;
    }

    if (strncmp(line, "ADV_V5_DECRYPT ", 15) == 0) {
        char rbuf[128], kbuf[64];
        copy_tok(find_kv(line, "raw"), rbuf, sizeof(rbuf));
        copy_tok(find_kv(line, "key"), kbuf, sizeof(kbuf));
        uint16_t exp_pid = (uint16_t)parse_u32_tok(find_kv(line, "expect_pid"));
        uint16_t exp_obj = (uint16_t)parse_u32_tok(find_kv(line, "expect_obj"));

        uint8_t frame[64], key[16];
        int flen = parse_hex(rbuf, frame, sizeof(frame));
        if (flen < 18 || parse_hex(kbuf, key, 16) != 16) return -1;
        uint16_t got_pid = (uint16_t)(frame[2] | (frame[3] << 8));
        if (got_pid != exp_pid) return -1;
        size_t ct_len = (size_t)flen - 11 - 7;
        uint8_t nonce[12], aad = 0x11, pt[32], tag[4];
        memcpy(nonce, frame + 5, 6);
        nonce[6] = frame[2]; nonce[7] = frame[3];
        nonce[8] = frame[4];
        nonce[9] = frame[flen - 7]; nonce[10] = frame[flen - 6]; nonce[11] = frame[flen - 5];
        memcpy(tag, frame + flen - 4, 4);
        if (host_aes_ccm(NULL, 0, key, nonce, &aad, 1, frame + 11, ct_len, pt, tag) != 0)
            return -1;
        uint16_t dec_obj = (uint16_t)(pt[0] | (pt[1] << 8));
        if (dec_obj != exp_obj) return -1;
        return 1;
    }

    /* 其余协议行（NUS/PSK/A320/EBE0/SPP）由上层 replay_matrix.py 处理 */
    return 0;
}

static int run_builtin_smoke(void)
{
    const char *cases[] = {
        "SPEC_EVENT_BUILD tid=0x00b6 siid=8 eiid=1 piid=1 type=str val=0,0 expect=1020b6000708010001010003a0302c30",
        "SPEC_SET_PARSE tid=0x0010 siid=4 piid=1 type=bool val=1",
        "SPEC_PROP_BUILD tid=0x0011 siid=2 piid=1 type=f32 val=25.5",
        "SPEC_K61_ROUNDTRIP key=00112233445566778899aabbccddeeff iv=11223344 seq=1 plain=1020b6000708010001010003a0302c30",
        "ADV_V5_BUILD pid=0x098B mac=10003bce7009 fcnt=1 key=00112233445566778899aabbccddeeff obj=0x1019 type=u8 val=0",
    };
    int ran = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char buf[512];
        snprintf(buf, sizeof(buf), "%s", cases[i]);
        int rc = run_line(buf);
        if (rc < 0) {
            printf("BUILTIN FAILED [%zu]: %s\n", i, cases[i]);
            return 1;
        }
        ran += rc;
    }
    printf("host_replay: %d/%zu built-in checks PASSED\n", ran, sizeof(cases) / sizeof(cases[0]));
    return 0;
}

int main(int argc, char **argv)
{
    miot_crypto_set_ops(&HOST_CRYPTO);
    if (argc < 2) return run_builtin_smoke();

    FILE *fp = fopen(argv[1], "r");
    if (!fp) {
        fprintf(stderr, "cannot open %s\n", argv[1]);
        return 2;
    }
    char line[1024];
    int lineno = 0, ran = 0, fail = 0;
    while (fgets(line, sizeof(line), fp)) {
        lineno++;
        int rc = run_line(line);
        if (rc < 0) {
            fprintf(stderr, "%s:%d FAILED\n", argv[1], lineno);
            fail++;
        } else if (rc > 0) {
            ran++;
        }
    }
    fclose(fp);
    printf("host_replay %s: %d C-SDK checks, %d failed\n", argv[1], ran, fail);
    return fail ? 1 : 0;
}
