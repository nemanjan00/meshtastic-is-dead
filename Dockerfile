FROM pandoc/latex:latest

# Install Hack Nerd Font + fontconfig so xelatex can find it by name
RUN apk add --no-cache fontconfig curl unzip \
 && mkdir -p /usr/share/fonts/HackNerdFont \
 && curl -fsSL -o /tmp/hack.zip \
      https://github.com/ryanoasis/nerd-fonts/releases/latest/download/Hack.zip \
 && unzip -q /tmp/hack.zip -d /usr/share/fonts/HackNerdFont \
 && rm /tmp/hack.zip \
 && fc-cache -f

# Extra TeX bits xelatex+beamer want
RUN tlmgr update --self \
 && tlmgr install \
      beamer \
      translator \
      pgf \
      xcolor \
      fontspec \
      euenc \
      hyperref \
      url \
      listings \
      caption \
      ms \
      pgfopts \
      dracula

WORKDIR /data
ENTRYPOINT ["pandoc"]
