IMAGE := meshtastic-pres
PANDOC := docker run --rm -i -v $$(pwd):/data $(IMAGE)

all: pres.pdf

image: .image.stamp

.image.stamp: Dockerfile
	docker build -t $(IMAGE) .
	touch .image.stamp

pres.pdf: README.md header.tex .image.stamp
	$(PANDOC) \
		-t beamer \
		--pdf-engine=xelatex \
		-H header.tex \
		--highlight-style=breezedark \
		README.md -o pres.pdf

clean:
	rm -f pres.pdf

distclean: clean
	rm -f .image.stamp
	-docker rmi $(IMAGE)

.PHONY: all image clean distclean
