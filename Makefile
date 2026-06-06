all: pres.pdf

pres.pdf: README.md header.tex
	pandoc \
		-t beamer \
		--pdf-engine=xelatex \
		--slide-level=2 \
		-H header.tex \
		--highlight-style=breezedark \
		README.md -o pres.pdf

clean:
	rm -f pres.pdf

.PHONY: all clean
