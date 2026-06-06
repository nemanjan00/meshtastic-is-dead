FROM texlive/texlive:latest

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      pandoc fontconfig curl unzip ca-certificates \
 && rm -rf /var/lib/apt/lists/*

# Hack Nerd Font so xelatex finds it by name
RUN mkdir -p /usr/share/fonts/HackNerdFont \
 && curl -fsSL -o /tmp/hack.zip \
      https://github.com/ryanoasis/nerd-fonts/releases/latest/download/Hack.zip \
 && unzip -q /tmp/hack.zip -d /usr/share/fonts/HackNerdFont \
 && rm /tmp/hack.zip \
 && fc-cache -f

WORKDIR /data
ENTRYPOINT ["pandoc"]
