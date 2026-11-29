# SPDX-License-Identifier: MIT
# NanoBoot host tools. Built automatically by the top-level Makefile; stand-alone:
#   make -C tools
# Needs a host C compiler, OpenSSL (libssl-dev) and libfdt (libfdt-dev).
HOSTCC ?= cc
HOSTCFLAGS ?= -O2 -Wall -Wextra

TOOLS := nbkey nbimage nbsign mkflash ymodem_send
LIBS_nbsign := -lfdt

all: $(addprefix bin/,$(TOOLS))

bin/%: %.c host.h ymodem.h
	@mkdir -p bin
	@echo "  HOSTCC  tools/$@"
	@$(HOSTCC) $(HOSTCFLAGS) -o $@ $< $(LIBS_$*) -lcrypto

clean:
	@for t in $(TOOLS); do unlink bin/$$t 2>/dev/null; done; true

.PHONY: all clean
