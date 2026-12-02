# contrib/amcheck/Makefile

MODULE_big = amcheck
OBJS = verify_heapam.o verify_nbtree.o bloomfilter.o

EXTENSION = amcheck
DATA = amcheck--1.4.sql
PGFILEDESC = "amcheck - function for verifying relation integrity"

REGRESS = check check_btree check_heap check_corruption check_storage
REGRESS_OPTS = --dlpath=$(top_builddir)/src/test/regress -c 0 -d 1 --single_node

override CPPFLAGS := $(filter-out -fPIE, $(CPPFLAGS)) -fPIC

ifdef USE_PGXS
PG_CONFIG = pg_config
PGXS := $(shell $(PG_CONFIG) --pgxs)
include $(PGXS)
else
subdir = contrib/amcheck
top_builddir = ../..
include $(top_builddir)/src/Makefile.global
include $(top_srcdir)/contrib/contrib-global.mk
endif
