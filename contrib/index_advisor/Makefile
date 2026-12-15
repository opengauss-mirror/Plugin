# Use kernel configuration when this directory is copied into openGauss/contrib.
ifneq ($(wildcard ../../src/Makefile.global),)
include Makefile.kernel
else
EXTENSION = index_advisor
DATA = $(wildcard index_advisor--*.sql)

TESTS = $(wildcard test/sql/*.sql)
REGRESS = $(patsubst test/sql/%.sql,%,$(TESTS))
REGRESS_OPTS = --use-existing --inputdir=test

PG_CONFIG = pg_config
PGXS := $(shell $(PG_CONFIG) --pgxs)
include $(PGXS)

endif # native openGauss source-tree build
