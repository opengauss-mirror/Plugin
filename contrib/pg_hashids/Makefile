# contrib/pg_hashids/Makefile
#
# Build inside an openGauss source tree (recommended):
#   cp -r contrib/pg_hashids $CODE_BASE/contrib/pg_hashids
#   cd $CODE_BASE/contrib/pg_hashids && make && make install
#
# Or build against an installed openGauss with PGXS (if pg_config exists):
#   make USE_PGXS=1 && make USE_PGXS=1 install

MODULE_big = pg_hashids
OBJS = pg_hashids.o hashids.o

EXTENSION = pg_hashids
DATA = pg_hashids--1.3.sql \
	pg_hashids--1.2.1--1.3.sql \
	pg_hashids--1.2--1.3.sql \
	pg_hashids--1.1--1.2.sql \
	pg_hashids--1.0--1.1.sql

REGRESS = pg_hashids

ifdef USE_PGXS
PG_CONFIG = pg_config
PGXS := $(shell $(PG_CONFIG) --pgxs)
include $(PGXS)
else
subdir = contrib/pg_hashids
top_builddir = ../..
include $(top_builddir)/src/Makefile.global
include $(top_srcdir)/contrib/contrib-global.mk
endif

# openGauss extensions are compiled as C++ (the kernel headers use
# extern "C" inside PG_MODULE_MAGIC / PG_FUNCTION_INFO_V1, so they can
# only be included from C++).  Component-wise rules are used instead of
# relying on the interpreter-specific built-in rules.
CXX ?= g++
override CXXFLAGS := $(filter-out -fPIE,$(CXXFLAGS)) -std=c++14
override CPPFLAGS := $(filter-out -fPIE,$(CPPFLAGS)) -fPIC

# ceil()/floor() come from libm.
SHLIB_LINK += -lm

pg_hashids.o: pg_hashids.cpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c -o $@ $<

hashids.o: hashids.cpp
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c -o $@ $<
