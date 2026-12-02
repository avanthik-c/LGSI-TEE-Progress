#ifndef MLD_CONFIG_H
#define MLD_CONFIG_H

#define MLD_CONFIG_PARAMETER_SET 44
#define MLD_CONFIG_USE_NATIVE_BACKEND_ARITH
#define MLD_CONFIG_USE_NATIVE_BACKEND_FIPS202
#define MLD_CONFIG_ARITH_BACKEND_FILE "native/meta.h"
#define MLD_CONFIG_FIPS202_BACKEND_FILE "fips202/native/auto.h"
#define MLD_CONFIG_NO_RANDOMIZED_API
#define MLD_CONFIG_NAMESPACE_PREFIX mldsa

/* Pre-enable multilevel naming (mldsa44_*) so 65/87 drop in cleanly later */
#define MLD_CONFIG_MULTILEVEL_WITH_SHARED

/* Cuts stack usage substantially; comment out later if you want max speed
 * and have bumped CFG_STACK_THREAD_EXTRA to accommodate the full matrix. */
#define MLD_CONFIG_MULTILEVEL_BUILD
#define MLD_CONFIG_MULTILEVEL_WITH_SHARED
#define MLD_CONFIG_REDUCE_RAM

#endif
