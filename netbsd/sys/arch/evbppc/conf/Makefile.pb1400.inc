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
