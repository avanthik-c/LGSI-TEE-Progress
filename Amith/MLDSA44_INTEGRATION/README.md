# ML-DSA-44 Integration into OP-TEE OS — Complete Implementation & Verification Guide

This document is a complete, end-to-end guide to integrating `mldsa-native`'s **ML-DSA-44 (FIPS 204)** key generation into OP-TEE OS as a genuine GlobalPlatform (GP) object type (`TEE_TYPE_MLDSA44_KEYPAIR`), callable via `TEE_AllocateTransientObject()` + `TEE_GenerateKey()` using the real AArch64 NEON assembly backend.

It is structured so that anyone with no prior context can follow it step-by-step, avoid the real build/runtime gotchas encountered during bring-up, and cryptographically verify their output.

## Overview: What You Will Build (and How It Differs from ML-KEM)

By the end of this guide, any Trusted Application (TA) will be able to generate standards-compliant FIPS 204 ML-DSA-44 keypairs inside OP-TEE OS core.

If you have already integrated ML-KEM-512/768 (`mlkem-native`), ~85% of the OP-TEE plumbing is identical. However, **four architectural differences** in ML-DSA require explicit attention:

| Property | ML-KEM-512 (FIPS 203) | ML-DSA-44 (FIPS 204) |
| :--- | :--- | :--- |
| **Public Key (`pk`)** | 800 bytes | **1312 bytes** (`10496` bits) |
| **Secret Key (`sk`)** | 1632 bytes | **2560 bytes** |
| **Keygen Seed** | 64 bytes (`d \|\| z`) | **32 bytes** ($\xi$) |
| **Polynomial Coefficients** | `int16_t` (512 B/poly) | **`int32_t` (1024 B/poly)** |
| **Matrix $\mathbf{A}$ Size** | $2 \times 2$ (2 KB) | **$4 \times 4$ (16 KB)** |
| **Stack Optimization** | `CFG_STACK_THREAD_EXTRA` only | **`MLD_CONFIG_REDUCE_RAM`** + `CFG_STACK_THREAD_EXTRA` |
| **Level 1 `sk` Invariant** | `sk[1568..1599] == SHA3-256(pk)` | **`sk[0..31] == pk[0..31]`** and **`sk[64..127] == SHAKE256(pk, 64)`** |

## Vendoring `mldsa-native` into OP-TEE Core

### Source & Directory Placement

Clone `https://github.com/pq-code-package/mldsa-native`. Like `mlkem-native`, its `mldsa/` directory is a **single-compilation-unit (SCU) bundle**: `mldsa_native.c` `#include`s all required C sources, and `mldsa_native_asm.S` `#include`s the architecture-gated assembly backends.

Copy the bundle directly into `optee_os/core/mldsa_native/` (not `core/lib/`, which is reserved for standalone static libraries):

```bash
cd optee_os
mkdir -p core/mldsa_native
cp /path/to/mldsa-native/mldsa/mldsa_native.c core/mldsa_native/
cp /path/to/mldsa-native/mldsa/mldsa_native_asm.S core/mldsa_native/
cp /path/to/mldsa-native/mldsa/mldsa_native.h core/mldsa_native/
cp -r /path/to/mldsa-native/mldsa/src core/mldsa_native/
```

Your directory layout will look like this:

```text
core/mldsa_native/
├── mldsa_native.c          (vendored, unmodified)
├── mldsa_native_asm.S      (vendored, unmodified)
├── mldsa_native.h          (vendored, unmodified)
├── mldsa_native_config.h   (custom)
├── src/                    (vendored, unmodified)
├── sub.mk                  (custom)
└── mldsa44_keygen.c        (custom)
```

### `core/mldsa_native/mldsa_native_config.h`

Create `core/mldsa_native/mldsa_native_config.h`. Pre-enabling `MLD_CONFIG_MULTILEVEL_BUILD` and `MLD_CONFIG_MULTILEVEL_WITH_SHARED` from day one ensures that adding ML-DSA-65 or ML-DSA-87 later will not require renaming ML-DSA-44's symbols.

```c
#ifndef MLD_CONFIG_H
#define MLD_CONFIG_H

#define MLD_CONFIG_PARAMETER_SET 44
#define MLD_CONFIG_USE_NATIVE_BACKEND_ARITH
#define MLD_CONFIG_USE_NATIVE_BACKEND_FIPS202

/* Required when the two native backend flags above are enabled */
#define MLD_CONFIG_ARITH_BACKEND_FILE "native/meta.h"
#define MLD_CONFIG_FIPS202_BACKEND_FILE "fips202/native/auto.h"

#define MLD_CONFIG_NO_RANDOMIZED_API
#define MLD_CONFIG_NAMESPACE_PREFIX mldsa

/* Pre-enable multilevel naming (mldsa44_*) so 65/87 drop in cleanly later */
#define MLD_CONFIG_MULTILEVEL_BUILD
#define MLD_CONFIG_MULTILEVEL_WITH_SHARED

/* Streams matrix A on the fly to keep kernel stack usage low */
#define MLD_CONFIG_REDUCE_RAM

#endif
```

### `core/mldsa_native/sub.mk`

```makefile
global-incdirs-y += .
srcs-y += mldsa_native.c
srcs-y += mldsa_native_asm.S
srcs-y += mldsa44_keygen.c

cflags-mldsa_native.c-y += -Wno-unused-parameter
cflags-mldsa_native.c-y += -Wno-sign-conversion
```

### Registering the Subdirectory in `core/sub.mk`

Add `subdirs-y += mldsa_native` to `optee_os/core/sub.mk`:

```makefile
subdirs-y += crypto
subdirs-y += mlkem_native
subdirs-y += mldsa_native
subdirs-y += drivers
```

## GP Object Type & Attribute ID Constants

First, verify from the `optee_os/` root that family byte `0x4E` is unused:

```bash
grep -rn "00004E\|00014E\|00024E" lib/ core/
```

Add the four constants to `optee_os/lib/libutee/include/tee_api_defines.h`:

```c
#define TEE_TYPE_MLDSA44_PUBLIC_KEY          0xA000004E
#define TEE_TYPE_MLDSA44_KEYPAIR             0xA100004E

#define TEE_ATTR_MLDSA44_PUBLIC_VALUE        0xD000014E
#define TEE_ATTR_MLDSA44_PRIVATE_VALUE       0xC000024E
```

## Keypair Struct & Keygen Wrapper

### `core/include/crypto/crypto.h`

Declare the persistent keypair structure and the two core crypto functions:

```c
struct mldsa44_keypair {
	uint8_t *pub;   /* 1312 bytes */
	uint8_t *priv;  /* 2560 bytes */
};

TEE_Result crypto_acipher_alloc_mldsa44_keypair(struct mldsa44_keypair *s,
						size_t key_size_bits);
TEE_Result crypto_acipher_gen_mldsa44_key(struct mldsa44_keypair *key,
					  size_t key_size_bits);
```

### `core/mldsa_native/mldsa44_keygen.c`

OP-TEE core code does not have FPU/NEON access enabled by default. You **must** wrap the `mldsa44_keypair_internal()` call with `thread_kernel_enable_vfp()` and `thread_kernel_disable_vfp()`.

```c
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
```

## Attribute Ops, Object Properties & Syscall Dispatch

All changes in this section go into `optee_os/core/tee/tee_svc_cryp.c`. Always check `git diff core/tee/tee_svc_cryp.c` after editing this file to ensure no adjacent `case` blocks were accidentally modified.

### Ops Indices & Key-Size Constants

Add near the existing `ATTR_OPS_INDEX_*` definitions (adjust indices if your tree has fewer or more custom types):

```c
#define ATTR_OPS_INDEX_MLDSA44_PUB    9
#define ATTR_OPS_INDEX_MLDSA44_PRIV   10

#define KEY_SIZE_BYTES_MLDSA44_PUB    UL(1312)
#define KEY_SIZE_BYTES_MLDSA44_PRIV   UL(2560)
```

### The 14 Attribute-Ops Functions

Because the public key (1312 B) and private key (2560 B) have different sizes, ML-DSA-44 needs two separate sets of attribute-ops functions. **These must be placed above `static const struct attr_ops attr_ops[] = {`**.

```c
/* --- ML-DSA-44 Public value (1312 bytes) --- */

static TEE_Result op_attr_mldsa44_pub_from_user(void *attr,
						const void *buffer,
						size_t size)
{
	uint8_t **key = attr;

	if (size != KEY_SIZE_BYTES_MLDSA44_PUB || !*key)
		return TEE_ERROR_SECURITY;

	return copy_from_user(*key, buffer, size);
}

static TEE_Result op_attr_mldsa44_pub_to_user(void *attr,
					      struct ts_session *sess __unused,
					      void *buffer, uint64_t *size)
{
	TEE_Result res = TEE_ERROR_GENERIC;
	uint8_t **key = attr;
	uint64_t s = 0;
	uint64_t key_size = (uint64_t)KEY_SIZE_BYTES_MLDSA44_PUB;

	res = copy_from_user(&s, size, sizeof(s));
	if (res != TEE_SUCCESS)
		return res;

	res = copy_to_user(size, &key_size, sizeof(key_size));
	if (res != TEE_SUCCESS)
		return res;

	if (s < key_size || !buffer)
		return TEE_ERROR_SHORT_BUFFER;

	return copy_to_user(buffer, *key, key_size);
}

static TEE_Result op_attr_mldsa44_pub_to_binary(void *attr, void *data,
						size_t data_len, size_t *offs)
{
	TEE_Result res;
	uint8_t **key = attr;
	size_t next_offs = 0;
	uint64_t key_size = (uint64_t)KEY_SIZE_BYTES_MLDSA44_PUB;

	res = op_u32_to_binary_helper(key_size, data, data_len, offs);
	if (res != TEE_SUCCESS)
		return res;

	if (ADD_OVERFLOW(*offs, key_size, &next_offs))
		return TEE_ERROR_OVERFLOW;

	if (data && next_offs <= data_len)
		memcpy((uint8_t *)data + *offs, *key, key_size);
	*offs = next_offs;

	return TEE_SUCCESS;
}

static bool op_attr_mldsa44_pub_from_binary(void *attr, const void *data,
					    size_t data_len, size_t *offs)
{
	uint8_t **key = attr;
	uint32_t s = 0;

	if (!op_u32_from_binary_helper(&s, data, data_len, offs))
		return false;
	if (*offs + s > data_len)
		return false;
	if (s > (uint32_t)KEY_SIZE_BYTES_MLDSA44_PUB)
		return false;

	memcpy(*key, (const uint8_t *)data + *offs, s);
	*offs += s;
	return true;
}

static TEE_Result op_attr_mldsa44_pub_from_obj(void *attr, void *src_attr)
{
	uint8_t **key = attr;
	uint8_t **src_key = src_attr;

	if (!*key || !*src_key)
		return TEE_ERROR_SECURITY;

	memcpy(*key, *src_key, KEY_SIZE_BYTES_MLDSA44_PUB);
	return TEE_SUCCESS;
}

static void op_attr_mldsa44_pub_clear(void *attr)
{
	uint8_t **key = attr;

	assert(*key);
	memzero_explicit(*key, KEY_SIZE_BYTES_MLDSA44_PUB);
}

static void op_attr_mldsa44_pub_free(void *attr)
{
	uint8_t **key = attr;

	op_attr_mldsa44_pub_clear(attr);
	free(*key);
}

/* --- ML-DSA-44 Private value (2560 bytes) --- */

static TEE_Result op_attr_mldsa44_priv_from_user(void *attr,
						 const void *buffer,
						 size_t size)
{
	uint8_t **key = attr;

	if (size != KEY_SIZE_BYTES_MLDSA44_PRIV || !*key)
		return TEE_ERROR_SECURITY;

	return copy_from_user(*key, buffer, size);
}

static TEE_Result op_attr_mldsa44_priv_to_user(void *attr,
					       struct ts_session *sess __unused,
					       void *buffer, uint64_t *size)
{
	TEE_Result res = TEE_ERROR_GENERIC;
	uint8_t **key = attr;
	uint64_t s = 0;
	uint64_t key_size = (uint64_t)KEY_SIZE_BYTES_MLDSA44_PRIV;

	res = copy_from_user(&s, size, sizeof(s));
	if (res != TEE_SUCCESS)
		return res;

	res = copy_to_user(size, &key_size, sizeof(key_size));
	if (res != TEE_SUCCESS)
		return res;

	if (s < key_size || !buffer)
		return TEE_ERROR_SHORT_BUFFER;

	return copy_to_user(buffer, *key, key_size);
}

static TEE_Result op_attr_mldsa44_priv_to_binary(void *attr, void *data,
						 size_t data_len, size_t *offs)
{
	TEE_Result res;
	uint8_t **key = attr;
	size_t next_offs = 0;
	uint64_t key_size = (uint64_t)KEY_SIZE_BYTES_MLDSA44_PRIV;

	res = op_u32_to_binary_helper(key_size, data, data_len, offs);
	if (res != TEE_SUCCESS)
		return res;

	if (ADD_OVERFLOW(*offs, key_size, &next_offs))
		return TEE_ERROR_OVERFLOW;

	if (data && next_offs <= data_len)
		memcpy((uint8_t *)data + *offs, *key, key_size);
	*offs = next_offs;

	return TEE_SUCCESS;
}

static bool op_attr_mldsa44_priv_from_binary(void *attr, const void *data,
					     size_t data_len, size_t *offs)
{
	uint8_t **key = attr;
	uint32_t s = 0;

	if (!op_u32_from_binary_helper(&s, data, data_len, offs))
		return false;
	if (*offs + s > data_len)
		return false;
	if (s > (uint32_t)KEY_SIZE_BYTES_MLDSA44_PRIV)
		return false;

	memcpy(*key, (const uint8_t *)data + *offs, s);
	*offs += s;
	return true;
}

static TEE_Result op_attr_mldsa44_priv_from_obj(void *attr, void *src_attr)
{
	uint8_t **key = attr;
	uint8_t **src_key = src_attr;

	if (!*key || !*src_key)
		return TEE_ERROR_SECURITY;

	memcpy(*key, *src_key, KEY_SIZE_BYTES_MLDSA44_PRIV);
	return TEE_SUCCESS;
}

static void op_attr_mldsa44_priv_clear(void *attr)
{
	uint8_t **key = attr;

	assert(*key);
	memzero_explicit(*key, KEY_SIZE_BYTES_MLDSA44_PRIV);
}

static void op_attr_mldsa44_priv_free(void *attr)
{
	uint8_t **key = attr;

	op_attr_mldsa44_priv_clear(attr);
	free(*key);
}
```

### Register in `attr_ops[]`, `tee_cryp_obj_props[]`, and Dispatchers

1. **In `attr_ops[]`:**

```c
	[ATTR_OPS_INDEX_MLDSA44_PUB] = {
		.from_user = op_attr_mldsa44_pub_from_user,
		.to_user = op_attr_mldsa44_pub_to_user,
		.to_binary = op_attr_mldsa44_pub_to_binary,
		.from_binary = op_attr_mldsa44_pub_from_binary,
		.from_obj = op_attr_mldsa44_pub_from_obj,
		.free = op_attr_mldsa44_pub_free,
		.clear = op_attr_mldsa44_pub_clear,
	},
	[ATTR_OPS_INDEX_MLDSA44_PRIV] = {
		.from_user = op_attr_mldsa44_priv_from_user,
		.to_user = op_attr_mldsa44_priv_to_user,
		.to_binary = op_attr_mldsa44_priv_to_binary,
		.from_binary = op_attr_mldsa44_priv_from_binary,
		.from_obj = op_attr_mldsa44_priv_from_obj,
		.free = op_attr_mldsa44_priv_free,
		.clear = op_attr_mldsa44_priv_clear,
	},
```

2. **Type-attrs array & `tee_cryp_obj_props[]`:**

```c
static const struct tee_cryp_obj_type_attrs
tee_cryp_obj_mldsa44_keypair_attrs[] = {
	{
		.attr_id = TEE_ATTR_MLDSA44_PRIVATE_VALUE,
		.flags = TEE_TYPE_ATTR_REQUIRED,
		.ops_index = ATTR_OPS_INDEX_MLDSA44_PRIV,
		RAW_DATA(struct mldsa44_keypair, priv)
	},
	{
		.attr_id = TEE_ATTR_MLDSA44_PUBLIC_VALUE,
		.flags = TEE_TYPE_ATTR_REQUIRED,
		.ops_index = ATTR_OPS_INDEX_MLDSA44_PUB,
		RAW_DATA(struct mldsa44_keypair, pub)
	},
};
```

```c
	PROP(TEE_TYPE_MLDSA44_KEYPAIR, 1, (KEY_SIZE_BYTES_MLDSA44_PUB * 8),
	     (KEY_SIZE_BYTES_MLDSA44_PUB * 8),
	     sizeof(struct mldsa44_keypair),
	     tee_cryp_obj_mldsa44_keypair_attrs),
```

3. **Keygen helper & two `switch` dispatch cases:**

```c
static TEE_Result
tee_svc_obj_generate_key_mldsa44(struct tee_obj *o,
				 const struct tee_cryp_obj_type_props
							*type_props,
				 uint32_t key_size,
				 const TEE_Attribute *params,
				 uint32_t param_count)
{
	TEE_Result res;
	struct mldsa44_keypair *key = NULL;

	res = tee_svc_cryp_obj_populate_type(o, type_props, params,
					     param_count);
	if (res != TEE_SUCCESS)
		return res;

	key = o->attr;

	res = crypto_acipher_gen_mldsa44_key(key, key_size);
	if (res != TEE_SUCCESS)
		return res;

	set_attribute(o, type_props, TEE_ATTR_MLDSA44_PRIVATE_VALUE);
	set_attribute(o, type_props, TEE_ATTR_MLDSA44_PUBLIC_VALUE);

	return TEE_SUCCESS;
}
```

In `tee_obj_set_type()`:

```c
case TEE_TYPE_MLDSA44_KEYPAIR:
	res = crypto_acipher_alloc_mldsa44_keypair(o->attr, max_key_size);
	break;
```

In `syscall_obj_generate_key()`:

```c
case TEE_TYPE_MLDSA44_KEYPAIR:
	res = tee_svc_obj_generate_key_mldsa44(o, type_props, key_size,
					       params, param_count);
	if (res != TEE_SUCCESS)
		goto out;
	break;
```

## Kernel Stack Budget (`MLD_CONFIG_REDUCE_RAM` vs `CFG_STACK_THREAD_EXTRA`)

OP-TEE's default per-thread kernel stack is **8 KB** (`STACK_THREAD_SIZE = 8192 + CFG_STACK_THREAD_EXTRA`). Because ML-DSA polynomials use `int32_t` coefficients (1 KB each), materializing the entire $4 \times 4$ matrix $\mathbf{A}$ plus vectors on the stack takes ~35 KB.

* **With `MLD_CONFIG_REDUCE_RAM` enabled (recommended for bring-up):** `mldsa-native` streams $\mathbf{A}$ one polynomial at a time, keeping ML-DSA-44 keygen well within `CFG_STACK_THREAD_EXTRA=12288` (20 KB total) or `24576` (32 KB total).
* **Without `MLD_CONFIG_REDUCE_RAM` (for peak throughput):** Comment out `#define MLD_CONFIG_REDUCE_RAM`, bump `CFG_STACK_THREAD_EXTRA` in `build/qemu_v8.mk` (e.g., to `49152` for 56 KB total), and verify exact frame sizes by temporarily adding `-fstack-usage` to `cflags-mldsa_native.c-y`.

## Test TA & CA (`optee_examples/mldsa_test/`)

Create a new example app under `optee_examples/mldsa_test/` with a fresh UUID (`uuidgen`):

```text
optee_examples/mldsa_test/
├── CMakeLists.txt
├── Makefile
├── host/
│   ├── Makefile
│   └── main.c
└── ta/
    ├── Makefile
    ├── sub.mk
    ├── user_ta_header_defines.h   (TA_STACK_SIZE = 4 * 1024)
    ├── mldsa_test_ta.c
    └── include/
        └── ta_mldsa_test.h
```

Inside `ta/mldsa_test_ta.c`, the command handler performs four standard GP API calls:

1. `TEE_AllocateTransientObject(TEE_TYPE_MLDSA44_KEYPAIR, 1312 * 8, &key)`
2. `TEE_GenerateKey(key, 1312 * 8, NULL, 0)`
3. `TEE_GetObjectBufferAttribute(key, TEE_ATTR_MLDSA44_PUBLIC_VALUE, ...)`
4. `TEE_GetObjectBufferAttribute(key, TEE_ATTR_MLDSA44_PRIVATE_VALUE, ...)`

Inside `host/main.c`, invoke the command in a 50-iteration loop timed with `clock_gettime(CLOCK_MONOTONIC, ...)`, save `ML-DSA-44_pk.bin` and `ML-DSA-44_sk.bin`, and print the hex dumps.

### Building & Installing into QEMU Rootfs

Because Buildroot caches `optee_examples_ext`, adding a brand-new folder under `optee_examples/` will be ignored by an incremental `make`. Force Buildroot to re-rsync and re-run CMake:

```bash
make -C out-br optee_examples_ext-dirclean
make -C build -j$(nproc)
```

Verify both the normal-world binary and the signed `.ta` landed in the target rootfs before booting QEMU:

```bash
ls -la out-br/target/usr/bin/optee_example_mldsa_test \
       out-br/target/lib/optee_armtz/<YOUR-UUID>.ta
```

Boot with `make -C build run-only` and run `optee_example_mldsa_test`.

## Real Gotchas & Troubleshooting

| Symptom | Root Cause | Fix |
| :--- | :--- | :--- |
| `#error Bad configuration: MLD_CONFIG_USE_NATIVE_BACKEND_ARITH is set, but MLD_CONFIG_ARITH_BACKEND_FILE is not.` | Writing a minimal `mldsa_native_config.h` replaces upstream's default backend-file definitions. | Explicitly define `MLD_CONFIG_ARITH_BACKEND_FILE "native/meta.h"` and `MLD_CONFIG_FIPS202_BACKEND_FILE "fips202/native/auto.h"`. |
| `implicit declaration of function 'UL'` | Nesting OP-TEE's `#define UL(v) v ## UL` inside itself (`UL(MLDSA44_PK_SIZE * 8)`). | Write `#define MLDSA44_KEY_SIZE_BITS (MLDSA44_PK_SIZE * 8)` without the outer `UL(...)`. |
| `implicit declaration of function 'mldsa44_keypair_internal'; did you mean 'mldsa_keypair_internal'?` | `mldsa_native.h` checks `MLD_CONFIG_MULTILEVEL_BUILD` (not just `WITH_SHARED`) to append `44` to public API names. | Add `#define MLD_CONFIG_MULTILEVEL_BUILD` to `mldsa_native_config.h` and clean `core/mldsa_native/*.o`. |
| `optee_example_mldsa_test: not found` in QEMU | Buildroot's `.stamp_rsynced` / `.stamp_configured` skipped re-running CMake's `file(GLOB dirs *)`. | Run `make -C out-br optee_examples_ext-dirclean && make -C build -j$(nproc)`. |

## 3-Level Cryptographic Verification

### Level 1 — FIPS 204 Structural Self-Consistency

In FIPS 204, the secret key `sk` embeds $\rho$ at bytes `0..31` (matching `pk[0..31]`) and $tr = \text{SHAKE256}(pk, 64)$ at bytes `64..127`. Verify on your host:

```bash
python3 -c '
import hashlib
pk = open("ML-DSA-44_pk.bin", "rb").read()
sk = open("ML-DSA-44_sk.bin", "rb").read()
assert len(pk) == 1312 and len(sk) == 2560
assert sk[:32] == pk[:32], "rho mismatch!"
assert sk[64:128] == hashlib.shake_256(pk).digest(64), "tr = H(pk, 64) mismatch!"
print("Level 1 PASS: sizes, rho, and tr match FIPS 204")
'
```

### Level 2 — Deterministic KAT Bit-for-Bit Match

1. Temporarily replace `crypto_rng_read(seed, sizeof(seed))` in `mldsa44_keygen.c` with a `memcpy` of a fixed 32-byte test seed $\xi$.
2. Rebuild, run `optee_example_mldsa_test`, and capture `tee_pk.bin` and `tee_sk.bin`.
3. Feed the exact same 32-byte seed into a host-native build of `mldsa-native` to generate `ref_pk.bin` and `ref_sk.bin`.
4. Confirm bit-for-bit equality with `cmp tee_pk.bin ref_pk.bin && cmp tee_sk.bin ref_sk.bin`.
5. **Immediately revert** `mldsa44_keygen.c` back to `crypto_rng_read()`.

### Level 3 — Sign/Verify Round-Trip

Take a randomly generated TEE `ML-DSA-44_sk.bin` and `ML-DSA-44_pk.bin` onto your host, sign an arbitrary message using host-native `mldsa-native` (or OpenSSL 3.5+), and verify the signature with `ML-DSA-44_pk.bin`.

## Complete File-Change Summary & Extending to ML-DSA-65 / 87

| File | Change |
| :--- | :--- |
| `core/mldsa_native/{mldsa_native.c,mldsa_native_asm.S,mldsa_native.h,src/}` | Vendored SCU bundle from `pq-code-package/mldsa-native` |
| `core/mldsa_native/mldsa_native_config.h` | Parameter set 44, native backends + backend files, multilevel flags, `MLD_CONFIG_REDUCE_RAM` |
| `core/mldsa_native/mldsa44_keygen.c` | `alloc` + `gen` wrappers (32 B seed, VFP enable/disable) |
| `core/mldsa_native/sub.mk` & `core/sub.mk` | Build registration + per-file warning relaxation |
| `lib/libutee/include/tee_api_defines.h` | `TEE_TYPE_MLDSA44_*` and `TEE_ATTR_MLDSA44_*` (`0x4E` family) |
| `core/include/crypto/crypto.h` | `struct mldsa44_keypair` and 2 function prototypes |
| `core/tee/tee_svc_cryp.c` | Indices 9/10, 14 attribute-ops functions, `attr_ops[]`, `PROP(...)`, keygen helper, 2 dispatch cases |
| `optee_examples/mldsa_test/` | Test TA/CA harness and benchmark |

**To add ML-DSA-65 or 87 later:** Because `MLD_CONFIG_MULTILEVEL_BUILD` and `MLD_CONFIG_MULTILEVEL_WITH_SHARED` are already enabled, you do not need to touch `mldsa44_keygen.c`. Simply add `mldsa_native_config_65.h` (`MLD_CONFIG_PARAMETER_SET 65`, `MLD_CONFIG_MULTILEVEL_NO_SHARED`), `mldsa_native_65.c` (`#define MLD_CONFIG_FILE "mldsa_native_config_65.h"` + `#include "mldsa_native.c"`), and `mldsa65_keygen.c` (with `#define MLD_CONFIG_FILE "mldsa_native_config_65.h"` at line 1, sized for 1952 B / 4032 B keys), then wire `0x4F` in `tee_api_defines.h` and `tee_svc_cryp.c`.