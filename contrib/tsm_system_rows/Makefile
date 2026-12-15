# Use kernel configuration when this directory is copied into openGauss/contrib.
ifneq ($(wildcard ../../src/Makefile.global),)
include Makefile.kernel
else
PG_CONFIG ?= pg_config
ifneq ($(shell $(PG_CONFIG) --version 2>/dev/null | sed -n '/openGauss/p'),)
include Makefile.opengauss
else
# contrib/tsm_system_rows/Makefile

MODULE_big = tsm_system_rows
OBJS = \
	$(WIN32RES) \
	tsm_system_rows.o
PGFILEDESC = "tsm_system_rows - TABLESAMPLE method which accepts number of rows as a limit"

EXTENSION = tsm_system_rows
DATA = tsm_system_rows--1.0.sql

REGRESS = tsm_system_rows

ifdef USE_PGXS
PG_CONFIG = pg_config
PGXS := $(shell $(PG_CONFIG) --pgxs)
include $(PGXS)
else
subdir = contrib/tsm_system_rows
top_builddir = ../..
include $(top_builddir)/src/Makefile.global
include $(top_srcdir)/contrib/contrib-global.mk
endif

endif

endif # native openGauss source-tree build
