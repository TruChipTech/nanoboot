// SPDX-License-Identifier: MIT
/* Signature policy and the NanoBoot image container (shared by both stages). */
#include <nanoboot.h>

#ifndef CONFIG_OTP
int otp_read_key_hash(u8 hash[32]) { return 1; }
u32 otp_read_rollback(void) { return 0; }
bool otp_secure_enabled(void) { return false; }
int otp_burn_key_hash(const u8 hash[32]) { return -1; }
int otp_burn_rollback(u32 version) { return -1; }
int otp_burn_secure(void) { return -1; }
#endif

#ifdef CONFIG_SIGNATURE
static bool key_trusted;

/* The root of trust is the hash of the public key held in the OTP fuses. */
void secure_init(void)
{
	u8 mine[32], fused[32];
	struct sha256_ctx c;
	u8 e[4] = { 0x01, 0x00, 0x01, 0x00 }; /* 65537 LE */
	int rc = otp_read_key_hash(fused);

	sha256_init(&c);
	sha256_update(&c, nb_pubkey.n, nb_pubkey.nwords * 4);
	sha256_update(&c, e, 4);
	sha256_final(&c, mine);

	if (rc == 0)
		key_trusted = !memcmp(mine, fused, 32);
	else /* unfused device: accept the built-in key unless secure boot is fused on */
		key_trusted = !otp_secure_enabled();
	if (rc == 0 && !key_trusted)
		err("built-in public key does not match OTP fuses\n");
	if (IS_ENABLED(SPL_BUILD))
		return; /* the main stage reports the details */
	if (rc == 0) {
		info("Secure: key '%s' rsa%u, OTP hash %s\n", nb_pubkey.name, nb_pubkey.nwords * 32,
		     key_trusted ? "match" : "MISMATCH - key rejected");
	} else {
		info("Secure: key '%s' rsa%u, OTP key hash not programmed\n", nb_pubkey.name,
		     nb_pubkey.nwords * 32);
	}
	info("Secure: signatures %s, rollback floor %u\n",
	     secure_enforced() ? "ENFORCED" : "checked (warn only)", otp_read_rollback());
}

int secure_verify(const u8 hash[32], const u8 *sig, u32 sig_len)
{
	if (!key_trusted)
		return -1;
	return rsa_verify(&nb_pubkey, sig, sig_len, hash);
}
#else
void secure_init(void) { }
int secure_verify(const u8 hash[32], const u8 *sig, u32 sig_len) { return -1; }
#endif

bool secure_enforced(void)
{
	if (!IS_ENABLED(CONFIG_SIGNATURE))
		return false;
	return IS_ENABLED(CONFIG_VERIFY_ENFORCE) || otp_secure_enabled();
}

int secure_policy(int verify_rc, const char *what)
{
	if (!IS_ENABLED(CONFIG_SIGNATURE))
		return 0;
	if (verify_rc == 0) {
		info("Secure: %s signature OK\n", what);
		return 0;
	}
	if (secure_enforced()) {
		err("%s: missing or invalid signature - refused\n", what);
		return -1;
	}
	printf("WARNING: %s: missing or invalid signature (not enforced)\n", what);
	return 0;
}

int nbimg_check(const struct nbimg_hdr *h, u32 type, u32 max_size)
{
	if (h->magic != NBIMG_MAGIC || h->type != type || h->hdr_size != NBIMG_HDR_SIZE)
		return -1;
	if (h->size > max_size || h->size2 > max_size || h->hdr_size + h->size + h->size2 > max_size)
		return -1;
	if (h->sig_len > sizeof(h->sig))
		return -1;
	return 0;
}

int nbimg_verify(const struct nbimg_hdr *h, const void *payload)
{
	u8 hash[32];
	int rc = -1;

	sha256(payload, h->size + h->size2, hash);
	if (memcmp(hash, h->sha256, 32)) {
		err("image hash mismatch (corrupt)\n");
		return -1;
	}
	if ((h->flags & NBIMG_F_SIGNED) && h->sig_len) {
		sha256(h, offsetof(struct nbimg_hdr, sig), hash);
		rc = secure_verify(hash, h->sig, h->sig_len);
	}
	return secure_policy(rc, h->type == NBIMG_T_MAIN ? "main stage" :
			     h->type == NBIMG_T_FALCON ? "falcon image" : "firmware");
}
