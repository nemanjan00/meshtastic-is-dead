// Binary-Ninja-style hex dump: header bytes colour-coded by field, payload
// bytes dimmed. Hovering a byte reveals which field owns it.

import { el } from "@nemanjan00/qrp";

export function hexView(bytes, fields) {
  const owner = new Array(bytes.length).fill(null);
  (fields || []).forEach((f, i) => {
    for (let o = f.off; o < f.off + f.len; o++) owner[o] = { f, i };
  });

  const cells = Array.from(bytes, (b, o) => {
    const own = owner[o];
    return el(
      "span",
      {
        class: own ? "hx hx-f" + (own.i % 6) : "hx hx-pay",
        title: own ? `${own.f.name} @${o}` : `payload[${o - 16}] @${o}`,
      },
      b.toString(16).toUpperCase().padStart(2, "0")
    );
  });

  return el("div", { class: "hexdump" }, cells);
}
