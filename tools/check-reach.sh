#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Sandbox Mode
#
# Part of libtabby, under the MIT license. The full text is in LICENSE.
#
# Links tests/reach/reach.c against the static library the way a game would and checks what
# the program ends up with:
#
# 1. Every archive member the linker pulled in comes from libtabby, the compiler's runtime
#    archive (libclang_rt, libgcc) or, in a static link, the C library's own archives (libc,
#    libm, libg, glibc's libc_nonshared, and devkitPro's libsysbase, newlib's system-call
#    layer there).
# 2. Every symbol the program imports is an ISO C library or libm function, or a name in the
#    implementation's reserved namespace (leading double underscore), such as the stack
#    protector, fortified memcpy or assert's handler. bzero and memset_pattern16 are allowed
#    too: on Apple platforms clang turns memset into the one, and a loop that fills an array
#    with the same int into the other. Both are in the C library there. A static link has
#    nothing left to import, so this only means something for a dynamic libc.
# 3. No decode, sfx, stream, music or song object except the -libc ones calls the
#    libc heap, so a program that passes its own allocators never reaches malloc through the
#    library.
#
# Then it runs the program, unless TABBY_REACH_NO_RUN is set (for cross builds).
#
#   check-reach.sh LIBTABBY.a OUTDIR [CFLAGS...]
#
# Extra arguments go to the compiler; pass -DTABBY_REACH_AX, -DTABBY_REACH_DECODE,
# -DTABBY_REACH_SFX and -DTABBY_REACH_STREAM for the components the library was built with. CC and NM come from the environment.

set -e

lib=$1
out=$2
shift 2

here=$(cd "$(dirname "$0")/.." && pwd)
CC=${CC:-cc}
NM=${NM:-nm}

mkdir -p "$out"
prog="$out/reach"
trace="$out/reach-link.txt"

# ld64 lists every archive member it loads with -t. GNU ld's -t names only the archives, so
# there the members come from the link map's "Archive member included" section.
if "$CC" -Wl,--version 2>&1 | grep -q -E 'GNU ld|GNU gold|LLD'; then
	"$CC" -std=c99 -I"$here/include" "$@" -o "$prog" "$here/tests/reach/reach.c" "$lib" -lm \
		-Wl,-Map="$out/reach.map" > "$trace" 2>&1 ||
		{ cat "$trace"; echo "FAIL reach: link failed"; exit 1; }
	sed -n '/^Archive member included/,/^[A-Z]/p' "$out/reach.map" | awk '/^[^ \t].*\.a\(/ {print $1}' \
		> "$out/reach-members.txt"
else
	"$CC" -std=c99 -I"$here/include" "$@" -o "$prog" "$here/tests/reach/reach.c" "$lib" -lm \
		-Wl,-t > "$trace" 2>&1 || { cat "$trace"; echo "FAIL reach: link failed"; exit 1; }
	grep '\.a(' "$trace" > "$out/reach-members.txt" || true
fi

fail=0
libname=$(basename "$lib")

ours=$(grep -c "$libname(" "$out/reach-members.txt" || true)
libc=$(grep -c -E '/lib(c|m|g|c_nonshared|sysbase)\.a\(' "$out/reach-members.txt" || true)
other=$(grep -v -e "$libname(" -e 'libclang_rt' -e 'libgcc' -e 'libcompiler_rt' "$out/reach-members.txt" |
	grep -v -E '/lib(c|m|g|c_nonshared|sysbase)\.a\(' || true)
if [ -n "$other" ]; then
	echo "FAIL reach: archive members from outside libtabby and the C library:"
	printf '  %s\n' $other
	fail=1
elif [ "$ours" -eq 0 ]; then
	echo "FAIL reach: no members of $libname in the link (couldn't read the linker's output?)"
	fail=1
else
	echo "ok   reach: archive members: $ours from $libname, $libc from the C library, none from elsewhere"
fi

c99_names='abort abs acos acosf acosh acoshf acoshl acosl asin asinf asinh asinhf asinhl asinl
atan atan2 atan2f atan2l atanf atanh atanhf atanhl atanl atexit atof atoi atol atoll bsearch
calloc cbrt cbrtf cbrtl ceil ceilf ceill copysign copysignf copysignl cos cosf cosh coshf coshl
cosl erf erfc erfcf erfcl erff erfl exit exp exp2 exp2f exp2l expf expl expm1 expm1f expm1l fabs
fabsf fabsl fclose fdim fdimf fdiml feof ferror fflush fgetc fgets floor floorf floorl fma fmaf
fmal fmax fmaxf fmaxl fmin fminf fminl fmod fmodf fmodl fopen fprintf fputc fputs fread free
frexp frexpf frexpl fseek ftell fwrite getc getenv hypot hypotf hypotl ilogb ilogbf ilogbl
labs ldexp ldexpf ldexpl ldiv lgamma lgammaf lgammal llabs llrint llrintf llrintl llround
llroundf llroundl log log10 log10f log10l log1p log1pf log1pl log2 log2f log2l logb logbf logbl
logf logl lrint lrintf lrintl lround lroundf lroundl malloc memchr memcmp memcpy memmove memset
modf modff modfl nan nanf nanl nearbyint nearbyintf nearbyintl nextafter nextafterf nextafterl
pow powf powl printf putc putchar puts qsort rand realloc remainder remainderf remainderl remquo
remquof remquol rint rintf rintl round roundf roundl scalbln scalblnf scalblnl scalbn scalbnf
scalbnl sin sinf sinh sinhf sinhl sinl snprintf sprintf sqrt sqrtf sqrtl srand strchr strcmp
strcpy strlen strncmp strncpy strrchr strstr strtod strtol strtoul tan tanf tanh tanhf tanhl tanl
tgamma tgammaf tgammal trunc truncf truncl vfprintf vsnprintf bzero memset_pattern16'

# nm -u lists imports, with a @GLIBC_x version on ELF. Targets that put an underscore in front
# of C names (Mach-O) show it on main too.
under=
if "$NM" "$prog" | awk '{print $NF}' | grep -q -x '_main'; then
	under=_
fi
bad=
for sym in $("$NM" -u "$prog" | awk '{print $NF}'); do
	s=${sym%%@*}
	[ -n "$under" ] && s=${s#_}
	case "$s" in
	__*) continue ;;
	esac
	case " $(echo $c99_names) " in
	*" $s "*) ;;
	*) bad="$bad $sym" ;;
	esac
done
if [ -n "$bad" ]; then
	echo "FAIL reach: imports that aren't libc or libm:$bad"
	fail=1
else
	echo "ok   reach: imports: $("$NM" -u "$prog" | wc -l | tr -d ' ') symbols, all libc or libm"
fi

# The heap check covers the decode, sfx, stream, music and song objects the build has. The song
# model's objects are song.o, song-libc.o and the ones named in the last alternatives.
heap=
# nm -A prints "archive:member: symbol" (some nm versions write "archive[member]").
for m in $("$NM" -A -u "$lib" 2>/dev/null | awk -v u="$under" '{
		sym = $NF; sub(/@.*/, "", sym); if (u) sub(/^_/, "", sym)
		if (sym != "malloc" && sym != "calloc" && sym != "realloc" && sym != "free") next
		n = split($1, part, /[:\[\]]/)
		print part[2]
	}' | grep -E 'decode|sfx|stream|music|song|^load-|^derive-|^edges\.|^reader\.|^samples\.|^text\.' |
	sort -u); do
	case "$m" in
	*-libc.*) ;;
	*) heap="$heap $m" ;;
	esac
done
if [ -n "$heap" ]; then
	echo "FAIL reach: objects that call the libc heap:$heap"
	fail=1
else
	echo "ok   reach: only the -libc objects call the libc heap"
fi

if [ -z "$TABBY_REACH_NO_RUN" ]; then
	if "$prog"; then
		echo "ok   reach: the program ran"
	else
		echo "FAIL reach: the program failed"
		fail=1
	fi
fi

exit $fail
