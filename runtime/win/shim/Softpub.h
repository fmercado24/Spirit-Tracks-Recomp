// Streamline's sl_security.h includes <Softpub.h>; MinGW's header is lowercase and the
// cross-compiling filesystem is case-sensitive. include_next: on a case-insensitive one
// this very file would otherwise be found again.
#include_next <softpub.h>
