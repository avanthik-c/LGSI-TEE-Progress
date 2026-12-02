global-incdirs-y += .
srcs-y += mldsa_native.c
srcs-y += mldsa_native_asm.S
srcs-y += mldsa44_keygen.c

cflags-mldsa_native.c-y += -Wno-unused-parameter
cflags-mldsa_native.c-y += -Wno-sign-conversion
