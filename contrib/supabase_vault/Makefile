# Use kernel configuration when this directory is copied into openGauss/contrib.
ifneq ($(wildcard ../../src/Makefile.global),)
include Makefile.kernel
else
PG_CONFIG ?= pg_config
ifneq ($(shell $(PG_CONFIG) --version 2>/dev/null | sed -n '/openGauss/p'),)
include Makefile.opengauss
else
PG_CFLAGS = -std=c99 -Werror -Wno-declaration-after-statement
EXTENSION = supabase_vault
EXTVERSION = 0.3.1

DATA = $(wildcard sql/*--*.sql)

TESTS = $(wildcard test/sql/*.sql)
REGRESS = $(patsubst test/sql/%.sql,%,$(TESTS))
REGRESS_OPTS = --use-existing --inputdir=test

MODULE_big = $(EXTENSION)
OBJS = $(patsubst %.c,%.o,$(wildcard src/*.c))

all: $(EXTENSION).control

$(EXTENSION).control:
	sed "s/@VAULT_VERSION@/$(EXTVERSION)/g" $(EXTENSION).control.in > $(EXTENSION).control

PG_CONFIG = pg_config
SHLIB_LINK = -lsodium

PG_CPPFLAGS := $(CPPFLAGS) -DEXTVERSION=\"$(EXTVERSION)\"

PGXS := $(shell $(PG_CONFIG) --pgxs)
include $(PGXS)

endif

endif # native openGauss source-tree build
