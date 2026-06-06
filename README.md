---
title: "Meshtastic is dead, long live meshtastic"
author: "Nemanja Nedeljkovic"
date: "BalCCon 2026"
fontsize: 10pt
lang: en-US
mainfont: "Hack Nerd Font"
sansfont: "Hack Nerd Font"
monofont: "Hack Nerd Font Mono"
aspectratio: 169
classoption:
  - aspectratio=169
header-includes:
  - \usepackage{fontspec}
---

# About me

 * nemanjan00

 * I like to take things apart

 * Sometimes put them back together

 * Reverse Engineering, RND and DevOps @ Constellation

 * I do not fucking curse

 * My employer does not care if my opinions reflect on him

# About this presentation

# Table of contents

\tableofcontents

\section{Meshtastic}

# Meshtastic

\section{Ingress}

# Ingress methods

\section{RF}

# LoRa

# Modulation parameters

# Frequency

# MQTT

\section{Low level data}

# Protobuf

# RF level packet

\begin{center}
{\color{draculaComment}\ttfamily\tiny FF FF FF FF\,\,6D E3 CE 51\,\,ED CA C8 AD\,\,63\,\,1F\,\,00\,\,6D\,\,24 56 6D 2A 6F 94 A1 D9 1D AD}
\end{center}

\vspace{0.2em}

\begin{center}
\resizebox{0.98\textwidth}{!}{\input{figures/rf-packet.tex}}
\end{center}

# MQTT level packet

\begin{center}
{\color{draculaComment}\ttfamily\tiny msh/EU\_868/2/e/MediumFast/!336ab919}
\end{center}

\vspace{0.2em}

\begin{center}
\resizebox{0.95\textwidth}{!}{\input{figures/mqtt-packet.tex}}
\end{center}
