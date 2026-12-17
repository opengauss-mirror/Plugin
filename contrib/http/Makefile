# Use kernel configuration when this directory is copied into openGauss/contrib.
ifneq ($(wildcard ../../src/Makefile.global),)
include Makefile.kernel
else
include Makefile.opengauss

endif # native openGauss source-tree build
