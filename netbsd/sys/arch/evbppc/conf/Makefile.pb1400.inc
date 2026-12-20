#	$NetBSD$

CFLAGS+=-mcpu=603e
AFLAGS+=-mcpu=603e

.ifndef TEXTADDR
BEGIN:
	echo "TEXTADDR not defined in kernel config!"
	exit 1
.endif

SYSTEM_FIRST_OBJ=	locore.o
SYSTEM_FIRST_SFILE=	${THISPPC}/${BOARDTYPE}/locore.S

# PB1400_MIXOPT=1 (makeoptions, default in PB1400): kernel built with -Os, only
# the system call and context switch path with -O2.  Measured on the real
# machine, 3 runs each: pipe ping-pong -O2 61.5-62.8 us, -Os 66.7-71.1 us, mixed
# 58.8-62.3 us; everything else equal; text 3.05 -> 2.29 MB, +708 KB free RAM.
# Adding callout/clock/lock/kauth files to the list gained nothing.
.if defined(PB1400_MIXOPT) && ${PB1400_MIXOPT} != "0"
COPTS=	-Os
PB1400_HOT_O2=	trap.c syscall.c kern_synch.c kern_sleepq.c kern_runq.c \
		sched_4bsd.c kern_condvar.c kern_turnstile.c kern_mutex.c \
		kern_rwlock.c kern_lwp.c kern_softint.c sys_pipe.c sys_generic.c \
		kern_descrip.c pmap.c pmap_subr.c intr.c pic_m2.c subr_copy.c
.for _f in ${PB1400_HOT_O2}
COPTS.${_f}+=	-O2
.endfor
.endif
