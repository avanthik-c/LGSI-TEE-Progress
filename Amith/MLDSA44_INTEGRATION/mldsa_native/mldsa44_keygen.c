// SPDX-License-Identifier: BSD-2-Clause
#include <crypto/crypto.h>
#include <kernel/thread.h>
#include <stdlib.h>
#include <string.h>
#include <string_ext.h>
#include <tee_api_types.h>
#include <trace.h>

#include "mldsa_native.h"

#define MLDSA44_PK_SIZE       UL(1312)
#define MLDSA44_SK_SIZE       UL(2560)
#define MLDSA44_SEED_SIZE     UL(32)
#define MLDSA44_KEY_SIZE_BITS (MLDSA44_PK_SIZE * 8)

TEE_Result crypto_acipher_alloc_mldsa44_keypair(struct mldsa44_keypair *s,
						size_t key_size_bits)
{
	if (!s || key_size_bits != MLDSA44_KEY_SIZE_BITS)
		return TEE_ERROR_BAD_PARAMETERS;

	memset(s, 0, sizeof(*s));

	s->pub = calloc(1, MLDSA44_PK_SIZE);
	s->priv = calloc(1, MLDSA44_SK_SIZE);

	if (!s->pub || !s->priv) {
		free(s->pub);
		free(s->priv);
		return TEE_ERROR_OUT_OF_MEMORY;
	}

	return TEE_SUCCESS;
}

TEE_Result crypto_acipher_gen_mldsa44_key(struct mldsa44_keypair *key,
					  size_t key_size_bits)
{
	uint8_t seed[MLDSA44_SEED_SIZE] __attribute__((aligned(16)));
	int mld_rc;
	uint32_t vfp_state;

	if (key_size_bits != MLDSA44_KEY_SIZE_BITS)
		return TEE_ERROR_BAD_PARAMETERS;

	if (crypto_rng_read(seed, sizeof(seed)) != TEE_SUCCESS)
		return TEE_ERROR_BAD_STATE;

	vfp_state = thread_kernel_enable_vfp();
	mld_rc = mldsa44_keypair_internal(key->pub, key->priv, seed);
	thread_kernel_disable_vfp(vfp_state);

	memzero_explicit(seed, sizeof(seed));

	if (mld_rc != 0) {
		EMSG("mldsa44_keypair_internal failed: %d", mld_rc);
		return TEE_ERROR_BAD_STATE;
	}

	return TEE_SUCCESS;
}
