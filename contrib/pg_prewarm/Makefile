REGRESS = opengauss_basic
# contrib/pg_prewarm/Makefile

MODULE_big = pg_prewarm
OBJS = pg_prewarm.o
EXTENSION = pg_prewarm
DATA = pg_prewarm--1.2.sql
PG_CPPFLAGS += -DPREWARM_OPENGAUSS
PG_CONFIG ?= pg_config

# Default to an SDK build outside a configured Make source tree.
ifeq ($(wildcard ../../src/Makefile.global),)
USE_PGXS = 1
endif

ifdef USE_PGXS
PGXS := $(shell $(PG_CONFIG) --pgxs)

# The CMake-installed PGXS fallback does not import the compiler flags.
# Read them from the target installation, replacing executable PIE with PIC.
ifeq ($(wildcard $(dir $(PGXS))../Makefile.global),)
override CXXFLAGS += $(filter-out -fPIE -fpie,$(shell $(PG_CONFIG) --cflags)) -fPIC
override CPPFLAGS += $(shell $(PG_CONFIG) --cppflags)
endif
include $(PGXS)

# Some SDKs omit internal headers; use only the matching source as a fallback.
OG_SOURCE ?= $(CODE_BASE)
ifneq ($(strip $(OG_SOURCE)),)
override CPPFLAGS += -I$(OG_SOURCE)/src/include
endif
else
subdir = contrib/pg_prewarm
top_builddir = ../..
include $(top_builddir)/src/Makefile.global
include $(top_srcdir)/contrib/contrib-global.mk
endif

override CPPFLAGS := $(filter-out -fPIE -fpie,$(CPPFLAGS))

# openGauss extensions use C++, including imported PostgreSQL .c sources.
pg_prewarm.o: pg_prewarm.c
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -x c++ -c $< -o $@

# Tests live outside the source repository; opt in with their directory.
ifdef OG_TEST_DIR
.PHONY: installcheck
installcheck:
	python3 $(OG_TEST_DIR)/opengauss_check.py
endif
