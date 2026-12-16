# Use kernel configuration when this directory is copied into openGauss/contrib.
ifneq ($(wildcard ../../src/Makefile.global),)
include Makefile.kernel
else
# contrib/uuid-ossp/Makefile

PG_CONFIG ?= pg_config
ifneq ($(shell $(PG_CONFIG) --version 2>/dev/null | sed -n '/openGauss/p'),)
include Makefile.opengauss
else
MODULE_big = uuid-ossp
OBJS = \
	$(WIN32RES) \
	uuid-ossp.o

EXTENSION = uuid-ossp
DATA = uuid-ossp--1.1.sql uuid-ossp--1.0--1.1.sql
PGFILEDESC = "uuid-ossp - UUID generation"

REGRESS = uuid_ossp

SHLIB_LINK += $(UUID_LIBS)

ifdef USE_PGXS
PG_CONFIG = pg_config
PGXS := $(shell $(PG_CONFIG) --pgxs)
include $(PGXS)
else
subdir = contrib/uuid-ossp
top_builddir = ../..
include $(top_builddir)/src/Makefile.global
include $(top_srcdir)/contrib/contrib-global.mk
endif
endif

endif # native openGauss source-tree build
