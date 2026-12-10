/*
********************************************************************************
* © Iaroslav Zaikin, 2026
*
* Name: nc_emergent_features.c
* Description: Non-compliant case for MISRA C:2025 Rule 1.4 (R049).
********************************************************************************
*/

/* R049 (1.4) — the bounds-checking interfaces of the Standard's optional annex.

   Two halves. The feature-test macro asks an implementation for them, and defining it to
   anything but zero is that request; the interfaces themselves are ordinary identifiers
   and are caught where they are used. Both are reported, because a project may reach the
   interfaces without the macro on an implementation that declares them anyway -- as
   Microsoft's does, in nc_emergent_features_annex_k.c. glibc declares none of them.

   Two other rules ride along on the definition and neither is a defect. R149 (20.15)
   forbids defining a reserved name, and the standard grants it *no* exception for this
   macro — so even the permitted 'define it to 0' form needs a deviation on 20.15. R055
   (2.5) is the toolchains': neither the UCRT headers nor glibc's test the macro, so nothing
   expands it. */

#define __STDC_WANT_LIB_EXT1__ 1            //@ R049 R149 R055

#include <string.h>
#include <stdio.h>
