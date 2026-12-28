#ifndef TIT_READ_TRANSFORM_H
#define TIT_READ_TRANSFORM_H

#include "read_modular.h"

/* Reads a transform and changes the planes to what it leaves. */
titellus_status tit_transform_read(tit_guard *guard, tit_in *in, tit_modular *m, tit_transform *t);
void tit_transform_close(tit_guard *guard, tit_transform *t);

/* Undoes a transform. All planes that it needs must hold samples. */
titellus_status tit_transform_undo(tit_guard *guard, tit_modular *m, const tit_transform *t);

/* Undoes all transforms of a stream, the last one first. */
titellus_status tit_modular_undo(tit_guard *guard, tit_modular *m);

/* Whether each sample depends on those at its own place alone. */
bool tit_transform_is_local(const tit_transform *t);

#endif
