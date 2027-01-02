#pragma once
// BearSSL's second stack, which a part with a small one needs: here every call is direct.
inline void stack_thunk_add_ref() {}
inline void stack_thunk_del_ref() {}
#define make_stack_thunk(function)
#define thunk_SigningVerifier_verify SigningVerifier_verify
#define thunk_bssl_call_reset bssl_call_reset
