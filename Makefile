all: pres.pdf

poster: poster/poster.pdf

pres.pdf: README.md header.tex $(wildcard figures/*.tex)
	pandoc \
		-t beamer \
		--pdf-engine=xelatex \
		--slide-level=3 \
		-H header.tex \
		--highlight-style=breezedark \
		README.md -o pres.pdf

poster/poster.svg: poster/gen_poster.py
	python3 poster/gen_poster.py $@

poster/poster.pdf: poster/poster.svg poster/render.sh
	./poster/render.sh

poster-fonts:
	./poster/fonts.sh

clean:
	rm -f pres.pdf poster/poster.pdf poster/poster-preview.png poster/poster-outlined.svg

.PHONY: all clean poster poster-fonts
