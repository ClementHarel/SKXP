/*
** snra.h — SNRA encrypted game archive (ChaCha20), PhysicsFS archiver.
**
** This file is part of mkxp-z (Sénarium fork) and is distributed under the
** GNU General Public License, version 2 or later. See COPYING.
*/

#ifndef SNRA_H
#define SNRA_H

#include <physfs.h>

extern const PHYSFS_Archiver SNRA_Archiver;

/* File extension (without dot) of the archive next to the executable. */
#define SNRA_EXT "snra"

#endif /* SNRA_H */
