#ifndef GAME_CLIENT_NULL_AUTH_INLINE_H
#define GAME_CLIENT_NULL_AUTH_INLINE_H

// Keep output authorization at its consumers rather than another shared stub.
// This affects only the small authorization/output helpers, not game physics.
#if defined(_MSC_VER)
#define NULL_AUTH_INLINE __forceinline
#elif defined(__GNUC__) || defined(__clang__)
#define NULL_AUTH_INLINE inline __attribute__((always_inline))
#else
#define NULL_AUTH_INLINE inline
#endif

#endif
