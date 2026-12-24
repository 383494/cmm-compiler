MAKE	?= make
TYPST	?= typst
ZIP		?= zip
GIT		?= git

.PHONY: all test llvm-test mips-test zip

all:
	$(MAKE) -C Code

test:
	$(MAKE) -C Code test

llvm-test:
	$(MAKE) -C Code llvm-test

mips-test:
	$(MAKE) -C Code mips-test

zip:
	$(TYPST) compile docs/report.typ report.pdf
	rm -f output.zip
	$(GIT) ls-files -z --cached --others --exclude-standard -- Code README.md | \
		xargs -0 $(ZIP) output.zip
	$(ZIP) output.zip report.pdf
