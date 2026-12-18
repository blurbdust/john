/*
 * ConfigMgr (SCCM, MECM) task sequence media variables file.  CryptDeriveKey
 * derives an AES-128, AES-256 or 3DES key from the SHA-1 of the UTF-16LE media
 * password, and the file is encrypted with it in CBC mode under a zero IV.
 *
 * The hash is what PXEThief prints for a media variables file: $sccm$, the
 * cipher (aes128$, aes256$ or 3des..$) and the first 40 bytes of the file in
 * hex.  Bytes 16 to 19 hold the ALG_ID and the ciphertext starts at byte 24.
 * The plaintext is UTF-16LE XML, so its first 16 bytes are "<?xml ve".
 *
 * This software is Copyright (c) 2026 blurbdust, and it is hereby released to
 * the general public under the following terms:
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted.
 */

#if AC_BUILT
#include "autoconfig.h"
#endif

#if HAVE_LIBCRYPTO

#if FMT_EXTERNS_H
extern struct fmt_main fmt_sccm;
#elif FMT_REGISTERS_H
john_register_one(&fmt_sccm);
#else

#include <string.h>
#include <openssl/des.h>

#ifdef _OPENMP
#include <omp.h>
#endif

#include "arch.h"
#include "misc.h"
#include "memory.h"
#include "common.h"
#include "formats.h"
#include "params.h"
#include "options.h"
#include "unicode.h"
#include "sha.h"
#include "aes.h"
#include "simd-intrinsics.h"

#define FORMAT_LABEL            "sccm"
#define FORMAT_NAME             "ConfigMgr media variables file"
#define FORMAT_TAG              "$sccm$"
#define FORMAT_TAG_LEN          (sizeof(FORMAT_TAG) - 1)
#define ALGORITHM_NAME          "SHA1 " SHA1_ALGORITHM_NAME " AES/3DES"
#define BENCHMARK_COMMENT       ""
#define BENCHMARK_LENGTH        0x507
#define PLAINTEXT_LENGTH        125
#define BINARY_SIZE             8
#define BINARY_ALIGN            sizeof(uint32_t)
#define SALT_SIZE               sizeof(struct custom_salt)
#define SALT_ALIGN              sizeof(uint32_t)

/* The cipher name is padded to 7 characters, then 40 bytes of the file */
#define CIPHER_NAME_LEN         7
#define HEX_LEN                 80
#define ALG_ID_POS              32
#define CT_POS                  48
#define CIPHERTEXT_LENGTH       (FORMAT_TAG_LEN + CIPHER_NAME_LEN + HEX_LEN)

#define CALG_3DES               0x6603
#define CALG_AES_128            0x660e
#define CALG_AES_256            0x6610

/* The longest UTF-16 password whose SHA-1 fits in one block */
#define SINGLE_BLOCK_LEN        27

#ifdef SIMD_COEF_32
#define NBKEYS                  (SIMD_COEF_32 * SIMD_PARA_SHA1)
#define MIN_KEYS_PER_CRYPT      NBKEYS
#define MAX_KEYS_PER_CRYPT      (NBKEYS * 64)
/* Word w of key i in an input block buffer, and in a SHA-1 state buffer */
#define INPOS(w, i)             (((i) & (SIMD_COEF_32 - 1)) + (w) * SIMD_COEF_32 + \
                                 (unsigned int)(i) / SIMD_COEF_32 * SHA_BUF_SIZ * SIMD_COEF_32)
#define OUTPOS(w, i)            (((i) & (SIMD_COEF_32 - 1)) + (w) * SIMD_COEF_32 + \
                                 (unsigned int)(i) / SIMD_COEF_32 * 5 * SIMD_COEF_32)
#else
#define MIN_KEYS_PER_CRYPT      1
#define MAX_KEYS_PER_CRYPT      64
#endif

#ifndef OMP_SCALE
#define OMP_SCALE               2
#endif

static struct fmt_tests tests[] = {
	/* The hashcat self-test hashes for modes 19850, 19851 and 19852 */
	{"$sccm$aes128$0000edec14000000b2320000c03200000e6600000000000011cb54aa3b699f61f86ab312e6fb97ec", "Password1"},
	{"$sccm$aes256$0000edec14000000ca320000d032000010660000000000003dd6b8bc6cc41f718b07522266e188ce", "Password1"},
	{"$sccm$3des..$0000edec14000000ac020000b00200000366000000000000c34dc725520865e350a26194a15622ad", "Password1"},
	{"$sccm$aes128$0000edec14000000b2320000c03200000e6600000000000081bad3d37ff80c4bddd306bf716c54c0", ""},
	{"$sccm$aes128$0000edec14000000b2320000c03200000e660000000000005a05df1a50ff0fd4589760697394b145", "hashcat"},
	{"$sccm$aes128$0000edec14000000b2320000c03200000e66000000000000bace7fccd64931610e662b9363b2ece4", "abcdefghijklmnopqrstuvwxyz0"},
	{"$sccm$aes128$0000edec14000000b2320000c03200000e66000000000000cf3b6ee2c847a0b6018c5842e2b76925", "abcdefghijklmnopqrstuvwxyz01"},
	{"$sccm$aes128$0000edec14000000b2320000c03200000e66000000000000f1f0eb36222b14a9fc75ba7c79725d08", "correct horse battery staple, but much longer than one block"},
	{"$sccm$aes256$0000edec14000000b2320000c03200001066000000000000c8d0dabd6997b293d001f33bd3c674d6", "openwall"},
	{"$sccm$aes256$0000edec14000000b2320000c03200001066000000000000ffefd0eecbd58090d7c2341acd77ccd6", "abcdefghijklmnopqrstuvwxyz0"},
	{"$sccm$aes256$0000edec14000000b2320000c03200001066000000000000dcc72c888bf84f30d0eab38c2a06946b", "abcdefghijklmnopqrstuvwxyz01"},
	{"$sccm$3des..$0000edec14000000b2320000c032000003660000000000006119e1a72bd87505ca369a1abbb1f128", ""},
	{"$sccm$3des..$0000edec14000000b2320000c03200000366000000000000a6179041211b0ee092d693ebe8860537", "john"},
	{"$sccm$3des..$0000edec14000000b2320000c032000003660000000000003b38f86b635aa4cf684ecf1e5ab815bc", "abcdefghijklmnopqrstuvwxyz01"},
	{"$sccm$3des..$0000edec14000000b2320000c0320000036600000000000089efa7f59da4e93dac7c561048d5ecbc", "correct horse battery staple, but much longer than one block"},
	{NULL}
};

/* UTF-16LE "<?xml ve", the first block of every media variables file */
static const unsigned char xml_head[16] = {
	0x3c, 0x00, 0x3f, 0x00, 0x78, 0x00, 0x6d, 0x00,
	0x6c, 0x00, 0x20, 0x00, 0x76, 0x00, 0x65, 0x00
};

static struct custom_salt {
	uint32_t alg;
} *cur_salt;

static char (*saved_key)[PLAINTEXT_LENGTH + 1];
static uint32_t (*crypt_out)[BINARY_SIZE / sizeof(uint32_t)];
static int new_keys, have_opad;

#ifdef SIMD_COEF_32
/*
 * Per key: the password block, its SHA-1, the ipad and opad blocks, a SHA-1
 * state after their first compression, and the two derived halves of the key.
 * The final block of an ipad or opad hash is the same for every key.
 */
static uint32_t *pw_block, *pw_hash;
static uint32_t *ipad_block, *opad_block, *pad_state;
static uint32_t *ipad_hash, *opad_hash;
static uint32_t *final_block;
#else
static unsigned char (*derived)[40];
#endif

static void init(struct fmt_main *self)
{
#ifdef SIMD_COEF_32
	unsigned int i, w, keys;
#endif

	omp_autotune(self, OMP_SCALE);

#ifdef SIMD_COEF_32
	keys = self->params.max_keys_per_crypt;
#endif

	saved_key = mem_calloc(self->params.max_keys_per_crypt, sizeof(*saved_key));
	crypt_out = mem_calloc(self->params.max_keys_per_crypt, sizeof(*crypt_out));

#ifdef SIMD_COEF_32
	pw_block = mem_calloc_align(keys * SHA_BUF_SIZ, sizeof(uint32_t), MEM_ALIGN_SIMD);
	pw_hash = mem_calloc_align(keys * 5, sizeof(uint32_t), MEM_ALIGN_SIMD);
	ipad_block = mem_calloc_align(keys * SHA_BUF_SIZ, sizeof(uint32_t), MEM_ALIGN_SIMD);
	opad_block = mem_calloc_align(keys * SHA_BUF_SIZ, sizeof(uint32_t), MEM_ALIGN_SIMD);
	pad_state = mem_calloc_align(keys * 5, sizeof(uint32_t), MEM_ALIGN_SIMD);
	ipad_hash = mem_calloc_align(keys * 5, sizeof(uint32_t), MEM_ALIGN_SIMD);
	opad_hash = mem_calloc_align(keys * 5, sizeof(uint32_t), MEM_ALIGN_SIMD);
	final_block = mem_calloc_align(NBKEYS * SHA_BUF_SIZ, sizeof(uint32_t), MEM_ALIGN_SIMD);

	/* Words 5 to 15 of the ipad and opad blocks never change */
	for (i = 0; i < keys; i++)
		for (w = 5; w < 16; w++) {
			ipad_block[INPOS(w, i)] = 0x36363636;
			opad_block[INPOS(w, i)] = 0x5c5c5c5c;
		}

	/* The block after 64 bytes of ipad or opad: padding and a length of 512 bits */
	for (i = 0; i < NBKEYS; i++) {
		final_block[INPOS(0, i)] = 0x80000000;
		final_block[INPOS(15, i)] = 64 << 3;
	}
#else
	derived = mem_calloc(self->params.max_keys_per_crypt, sizeof(*derived));
#endif
}

static void done(void)
{
#ifdef SIMD_COEF_32
	MEM_FREE(final_block);
	MEM_FREE(opad_hash);
	MEM_FREE(ipad_hash);
	MEM_FREE(pad_state);
	MEM_FREE(opad_block);
	MEM_FREE(ipad_block);
	MEM_FREE(pw_hash);
	MEM_FREE(pw_block);
#else
	MEM_FREE(derived);
#endif
	MEM_FREE(crypt_out);
	MEM_FREE(saved_key);
}

static uint32_t cipher_alg(const char *name)
{
	if (!strncmp(name, "aes128$", CIPHER_NAME_LEN))
		return CALG_AES_128;
	if (!strncmp(name, "aes256$", CIPHER_NAME_LEN))
		return CALG_AES_256;
	if (!strncmp(name, "3des..$", CIPHER_NAME_LEN))
		return CALG_3DES;
	return 0;
}

/* A little endian 32-bit value from 8 hex digits */
static uint32_t hex_le32(const char *p)
{
	uint32_t v = 0;
	int i;

	for (i = 3; i >= 0; i--)
		v = (v << 8) | (atoi16[ARCH_INDEX(p[2 * i])] << 4) | atoi16[ARCH_INDEX(p[2 * i + 1])];

	return v;
}

static int valid(char *ciphertext, struct fmt_main *self)
{
	char *p = ciphertext;
	uint32_t alg;
	int extra;

	if (strncmp(p, FORMAT_TAG, FORMAT_TAG_LEN))
		return 0;
	p += FORMAT_TAG_LEN;

	alg = cipher_alg(p);
	if (!alg)
		return 0;
	p += CIPHER_NAME_LEN;

	if (hexlen(p, &extra) != HEX_LEN || extra)
		return 0;

	/* The ALG_ID in the file has to be the cipher the tag names */
	if (hex_le32(p + ALG_ID_POS) != alg)
		return 0;

	return 1;
}

static char *split(char *ciphertext, int index, struct fmt_main *self)
{
	static char out[CIPHERTEXT_LENGTH + 1];

	strnzcpy(out, ciphertext, sizeof(out));
	strlwr(out + FORMAT_TAG_LEN + CIPHER_NAME_LEN);

	return out;
}

static void *get_salt(char *ciphertext)
{
	static struct custom_salt cs;

	memset(&cs, 0, sizeof(cs));
	cs.alg = cipher_alg(ciphertext + FORMAT_TAG_LEN);

	return &cs;
}

static void get_ciphertext(const char *ciphertext, unsigned char *out, int len)
{
	const char *p = ciphertext + FORMAT_TAG_LEN + CIPHER_NAME_LEN + CT_POS;
	int i;

	for (i = 0; i < len; i++)
		out[i] = (atoi16[ARCH_INDEX(p[2 * i])] << 4) | atoi16[ARCH_INDEX(p[2 * i + 1])];
}

static void *get_binary(char *ciphertext)
{
	static union {
		unsigned char c[BINARY_SIZE];
		uint32_t dummy;
	} buf;

	get_ciphertext(ciphertext, buf.c, BINARY_SIZE);

	return buf.c;
}

static void set_salt(void *salt)
{
	cur_salt = (struct custom_salt *)salt;
}

static void set_key(char *key, int index)
{
	strnzcpy(saved_key[index], key, sizeof(*saved_key));
	new_keys = 1;
}

static char *get_key(int index)
{
	return saved_key[index];
}

static int utf16_key(UTF16 *out, int index)
{
	int len = enc_to_utf16(out, PLAINTEXT_LENGTH, (UTF8 *)saved_key[index], strlen(saved_key[index]));

	if (len < 0)
		len = strlen16(out);

	return len;
}

/* CryptDeriveKey with SHA-1: the SHA-1 of the ipad block, then of the opad block */
static void derive_key(const UTF16 *pw, int len, unsigned char *key)
{
	SHA_CTX ctx;
	unsigned char hash[20], pad[64];
	int i;

	SHA1_Init(&ctx);
	SHA1_Update(&ctx, pw, 2 * len);
	SHA1_Final(hash, &ctx);

	memset(pad, 0x36, sizeof(pad));
	for (i = 0; i < 20; i++)
		pad[i] ^= hash[i];
	SHA1_Init(&ctx);
	SHA1_Update(&ctx, pad, sizeof(pad));
	SHA1_Final(key, &ctx);

	memset(pad, 0x5c, sizeof(pad));
	for (i = 0; i < 20; i++)
		pad[i] ^= hash[i];
	SHA1_Init(&ctx);
	SHA1_Update(&ctx, pad, sizeof(pad));
	SHA1_Final(key + 20, &ctx);
}

/* The first len bytes of the file under the derived key, CBC with a zero IV */
static void encrypt_head(uint32_t alg, const unsigned char *key, unsigned char *out, int len)
{
	if (alg == CALG_3DES) {
		DES_key_schedule ks1, ks2, ks3;
		DES_cblock iv;

		DES_set_key_unchecked((DES_cblock *)key, &ks1);
		DES_set_key_unchecked((DES_cblock *)(key + 8), &ks2);
		DES_set_key_unchecked((DES_cblock *)(key + 16), &ks3);
		memset(iv, 0, sizeof(iv));
		DES_ede3_cbc_encrypt(xml_head, out, len, &ks1, &ks2, &ks3, &iv, DES_ENCRYPT);
	} else {
		AES_KEY aes;
		unsigned char block[16];

		AES_set_encrypt_key(key, alg == CALG_AES_128 ? 128 : 256, &aes);
		AES_encrypt(xml_head, block, &aes);
		memcpy(out, block, len);
	}
}

#ifdef SIMD_COEF_32
static uint32_t be32(const unsigned char *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void hash_passwords(int base)
{
	int i, w, long_keys = 0;

	for (i = base; i < base + NBKEYS; i++) {
		UTF16 pw[PLAINTEXT_LENGTH + 1];
		unsigned char b[64];
		int len = utf16_key(pw, i);

		/* Longer passwords take the scalar path below; hash an empty one here */
		if (len > SINGLE_BLOCK_LEN) {
			long_keys = 1;
			len = 0;
		}

		memset(b, 0, sizeof(b));
		memcpy(b, pw, 2 * len);
		b[2 * len] = 0x80;

		for (w = 0; w < 14; w++)
			pw_block[INPOS(w, i)] = be32(&b[4 * w]);
		pw_block[INPOS(14, i)] = 0;
		pw_block[INPOS(15, i)] = (2 * len) << 3;
	}

	SIMDSHA1body(&pw_block[base * SHA_BUF_SIZ], &pw_hash[base * 5], NULL, SSEi_MIXED_IN);

	if (!long_keys)
		return;

	for (i = base; i < base + NBKEYS; i++) {
		UTF16 pw[PLAINTEXT_LENGTH + 1];
		int len = utf16_key(pw, i);

		if (len > SINGLE_BLOCK_LEN) {
			SHA_CTX ctx;
			unsigned char hash[20];

			SHA1_Init(&ctx);
			SHA1_Update(&ctx, pw, 2 * len);
			SHA1_Final(hash, &ctx);

			for (w = 0; w < 5; w++)
				pw_hash[OUTPOS(w, i)] = be32(&hash[4 * w]);
		}
	}
}

static void hash_pad(int base, uint32_t *block, uint32_t x, uint32_t *out)
{
	int i, w;

	for (i = base; i < base + NBKEYS; i++)
		for (w = 0; w < 5; w++)
			block[INPOS(w, i)] = pw_hash[OUTPOS(w, i)] ^ x;

	SIMDSHA1body(&block[base * SHA_BUF_SIZ], &pad_state[base * 5], NULL, SSEi_MIXED_IN);
	SIMDSHA1body(final_block, &out[base * 5], &pad_state[base * 5], SSEi_MIXED_IN | SSEi_RELOAD);
}

static void get_derived(int i, unsigned char *key)
{
	int w;

	for (w = 0; w < 10; w++) {
		uint32_t v = w < 5 ? ipad_hash[OUTPOS(w, i)] : opad_hash[OUTPOS(w - 5, i)];

		key[4 * w] = v >> 24;
		key[4 * w + 1] = v >> 16;
		key[4 * w + 2] = v >> 8;
		key[4 * w + 3] = v;
	}
}
#endif

static int crypt_all(int *pcount, struct db_salt *salt)
{
	const int count = *pcount;
	const uint32_t alg = cur_salt->alg;
	const int do_keys = new_keys;
	const int do_opad = alg != CALG_AES_128 && (new_keys || !have_opad);
	int index;

#ifdef _OPENMP
#pragma omp parallel for
#endif
	for (index = 0; index < count; index += MIN_KEYS_PER_CRYPT) {
		int i;
#ifdef SIMD_COEF_32
		if (do_keys) {
			hash_passwords(index);
			hash_pad(index, ipad_block, 0x36363636, ipad_hash);
		}
		if (do_opad)
			hash_pad(index, opad_block, 0x5c5c5c5c, opad_hash);

		for (i = index; i < index + MIN_KEYS_PER_CRYPT && i < count; i++) {
			unsigned char key[40];

			get_derived(i, key);
			encrypt_head(alg, key, (unsigned char *)crypt_out[i], BINARY_SIZE);
		}
#else
		for (i = index; i < index + MIN_KEYS_PER_CRYPT && i < count; i++) {
			if (do_keys) {
				UTF16 pw[PLAINTEXT_LENGTH + 1];
				int len = utf16_key(pw, i);

				derive_key(pw, len, derived[i]);
			}
			encrypt_head(alg, derived[i], (unsigned char *)crypt_out[i], BINARY_SIZE);
		}
#endif
	}

	if (do_opad)
		have_opad = 1;
	else if (do_keys)
		have_opad = 0;
	new_keys = 0;

	return count;
}

static int cmp_all(void *binary, int count)
{
	int index;

	for (index = 0; index < count; index++)
		if (((uint32_t *)binary)[0] == crypt_out[index][0])
			return 1;

	return 0;
}

static int cmp_one(void *binary, int index)
{
	return !memcmp(binary, crypt_out[index], BINARY_SIZE);
}

/* Derive the key again on the scalar path and check both 8 byte blocks */
static int cmp_exact(char *source, int index)
{
	UTF16 pw[PLAINTEXT_LENGTH + 1];
	unsigned char key[40], ct[16], out[16];
	int len = utf16_key(pw, index);

	derive_key(pw, len, key);
	encrypt_head(cipher_alg(source + FORMAT_TAG_LEN), key, out, sizeof(out));
	get_ciphertext(source, ct, sizeof(ct));

	return !memcmp(out, ct, sizeof(ct));
}

#define COMMON_GET_HASH_VAR crypt_out
#include "common-get-hash.h"

struct fmt_main fmt_sccm = {
	{
		FORMAT_LABEL,
		FORMAT_NAME,
		ALGORITHM_NAME,
		BENCHMARK_COMMENT,
		BENCHMARK_LENGTH,
		0,
		PLAINTEXT_LENGTH,
		BINARY_SIZE,
		BINARY_ALIGN,
		SALT_SIZE,
		SALT_ALIGN,
		MIN_KEYS_PER_CRYPT,
		MAX_KEYS_PER_CRYPT,
		FMT_CASE | FMT_8_BIT | FMT_OMP | FMT_OMP_BAD | FMT_UNICODE | FMT_ENC | FMT_SPLIT_UNIFIES_CASE,
		{ NULL },
		{ FORMAT_TAG },
		tests
	}, {
		init,
		done,
		fmt_default_reset,
		fmt_default_prepare,
		valid,
		split,
		get_binary,
		get_salt,
		{ NULL },
		fmt_default_source,
		{
			fmt_default_binary_hash_0,
			fmt_default_binary_hash_1,
			fmt_default_binary_hash_2,
			fmt_default_binary_hash_3,
			fmt_default_binary_hash_4,
			fmt_default_binary_hash_5,
			fmt_default_binary_hash_6
		},
		fmt_default_salt_hash,
		NULL,
		set_salt,
		set_key,
		get_key,
		fmt_default_clear_keys,
		crypt_all,
		{
#define COMMON_GET_HASH_LINK
#include "common-get-hash.h"
		},
		cmp_all,
		cmp_one,
		cmp_exact
	}
};

#endif /* plugin stanza */
#endif /* HAVE_LIBCRYPTO */
