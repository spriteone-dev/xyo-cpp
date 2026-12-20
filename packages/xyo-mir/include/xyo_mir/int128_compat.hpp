#pragma once

// xyo_i128: 符号付き 128bit 整数のポータブル別名。
// gcc/clang（mingw 含む）では __int128、MSVC では未対応のため利用側で
// ガードすること。xyo のビルドは全ターゲットで gcc/clang 系なので現状は
// 常に __int128 に落ちる。
#if defined(__SIZEOF_INT128__)
using xyo_i128 = __int128;
#else
#  error "xyo_i128 requires a compiler with __int128 support"
#endif
