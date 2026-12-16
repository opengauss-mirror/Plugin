#ifndef PG_VISIBILITY_OPENGAUSS_H
#define PG_VISIBILITY_OPENGAUSS_H
#include "postgres.h"
#include "access/visibilitymap.h"
#include "storage/buf/bufmgr.h"
#include "storage/smgr/smgr.h"
#include "utils/rel.h"
#include "utils/rel_gs.h"
/* Native Astore has one VM bit per heap page. SQL all_frozen outputs are
 * NULL, and pg_check_frozen raises FEATURE_NOT_SUPPORTED. A zero mask below
 * preserves upstream bit decoding without inventing a native frozen flag. */
#define VISIBILITYMAP_ALL_VISIBLE 1
#define VISIBILITYMAP_ALL_FROZEN 0
#define visibilitymap_get_status(r, b, v) (visibilitymap_test(r, b, v) ? VISIBILITYMAP_ALL_VISIBLE : 0)
#define VM_ALL_VISIBLE(r, b, v) visibilitymap_test(r, b, v)
#endif
