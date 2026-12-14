# Convenience wrapper around build.py (which does the real work).
# PYTHON=python on Windows, python3 on Linux/macOS.

PYTHON ?= python

.PHONY: all image run test test1 test-nonet verify shell clean

all:
	$(PYTHON) build.py

image:
	$(PYTHON) build.py image

run:
	$(PYTHON) build.py run

test:
	$(PYTHON) build.py test -smp 2

test1:
	$(PYTHON) build.py test -smp 1

test-nonet:
	$(PYTHON) build.py test -nonet

verify:
	$(PYTHON) build.py verify

shell:
	$(PYTHON) tools/test_shell.py

clean:
	$(PYTHON) build.py clean
